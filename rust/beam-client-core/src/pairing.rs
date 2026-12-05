use std::{
    io::{Error, ErrorKind},
    num::NonZeroU32,
    sync::Arc,
    time::Duration,
};

use beam_protocol::{DEFAULT_HTTP_PORT, Result, pair, tls};
use hyper::http::uri::Authority;
use ring::{
    digest::{Context, Digest, SHA256},
    pbkdf2::{PBKDF2_HMAC_SHA256, derive},
    rand::{SecureRandom, SystemRandom},
};
use rustls::pki_types::{CertificateDer, pem::PemObject};
use subtle::ConstantTimeEq;
use tokio::time::timeout;
use tokio_rustls::TlsConnector;
use zeroize::Zeroizing;

use crate::{
    credentials::{Credentials, PairedHost},
    identity::{self as pairing, Identity},
    net::{connect_paired, endpoint, paired_server_info, probe, request_xml},
};

const REQUEST_TIMEOUT: Duration = Duration::from_secs(7);
pub const MAX_PASSWORD_BYTES: u64 = 4096;

pub async fn pair(
    address: &str,
    user: &str,
    password: &str,
    expected_host: Option<&str>,
    device: &str,
) -> Result<PairedHost> {
    if user.is_empty() || user.len() > 64 || user.bytes().any(|byte| byte < 0x20) {
        return Err(invalid("Укажите имя пользователя Beam").into());
    }
    if password.is_empty() || password.len() as u64 > MAX_PASSWORD_BYTES {
        return Err(invalid("Укажите пароль пользователя Beam").into());
    }
    pair_using(
        address,
        PairingCredential::Password { user, password },
        expected_host,
        device,
    )
    .await
}

pub fn new_pin() -> Result<Zeroizing<String>> {
    let random = random::<4>(&SystemRandom::new())?;
    Ok(Zeroizing::new(format!(
        "{:04}",
        u32::from_ne_bytes(*random) % 10_000
    )))
}

pub async fn pair_pin(
    address: &str,
    pin: &str,
    expected_host: Option<&str>,
    device: &str,
) -> Result<PairedHost> {
    if pin.len() != 4 || !pin.bytes().all(|byte| byte.is_ascii_digit()) {
        return Err(invalid("PIN Beam должен содержать четыре цифры").into());
    }
    pair_using(address, PairingCredential::Pin(pin), expected_host, device).await
}

enum PairingCredential<'a> {
    Password { user: &'a str, password: &'a str },
    Pin(&'a str),
}

async fn pair_using(
    address: &str,
    credential: PairingCredential<'_>,
    expected_host: Option<&str>,
    device: &str,
) -> Result<PairedHost> {
    let http = endpoint(address, DEFAULT_HTTP_PORT)?;
    let discovery = probe(address).await?;
    if expected_host.is_some_and(|id| id != discovery.uniqueid) {
        return Err(Error::other("Адрес больше не соответствует найденному компьютеру").into());
    }
    if discovery.beam_server != Some(1) || discovery.discovery_only == Some(1) {
        return Err(invalid("Адрес не объявляет поддержку входа Beam").into());
    }
    let port = discovery
        .https_port
        .filter(|port| *port != 0)
        .ok_or_else(bad_reply)?;
    let http_port = http.port_u16().ok_or_else(bad_reply)?;
    if http_port.checked_sub(5) != Some(port) {
        return Err(invalid("Сопряжение требует основного порта Beam Server").into());
    }
    let https: Authority = format!("{}:{port}", http.host()).parse()?;
    let rng = SystemRandom::new();
    let client_id = Zeroizing::new(hex(&random::<8>(&rng)?[..]));
    let serial = u64::from_be_bytes(*random::<8>(&rng)?) | 1;
    let identity = Identity::generate(serial)?;
    let client_cert = identity.pem(false)?;
    let client_key = identity.pem(true)?;
    let (config, tls_leaf) =
        tls::pairing_client_config(client_cert.as_bytes(), client_key.as_bytes())?;
    let connector = TlsConnector::from(Arc::new(config));
    let base = format!(
        "/pair?uniqueid={}&devicename={}&updateState=1",
        &*client_id,
        escape(device)
    );
    let salt = random::<16>(&rng)?;
    let (account, wait) = match &credential {
        PairingCredential::Password { user, .. } => {
            (format!("&beamuser={}", escape(user)), REQUEST_TIMEOUT)
        }
        PairingCredential::Pin(_) => (String::new(), Duration::from_secs(90)),
    };
    let first = step_timeout(
        &https,
        &connector,
        &base,
        &format!(
            "&phrase=getservercert&salt={}&clientcert={}{}",
            hex(&salt[..]),
            hex(client_cert.as_bytes()),
            account
        ),
        wait,
    )
    .await?;
    let server_cert = decode_hex(first.plaincert.as_deref(), 8192)?;
    let server_leaf = CertificateDer::from_pem_slice(&server_cert)?;
    if tls_leaf.get() != Some(&server_leaf) {
        return Err(Error::new(
            ErrorKind::PermissionDenied,
            "Сертификат Beam отличается от сертификата TLS",
        )
        .into());
    }
    let aes_hash = match credential {
        PairingCredential::Password { password, .. } => {
            let user_salt = decode_hex(first.beamsalt.as_deref(), 64)?;
            let iterations = first
                .beamiterations
                .filter(|count| *count <= 2_000_000)
                .and_then(NonZeroU32::new)
                .ok_or_else(bad_reply)?;
            let mut key = Zeroizing::new([0; 32]);
            derive(
                PBKDF2_HMAC_SHA256,
                iterations,
                &user_salt,
                password.as_bytes(),
                &mut *key,
            );
            let password_key = Zeroizing::new(hex(&key[..]));
            hash_parts(&[&salt[..], password_key.as_bytes()])
        }
        PairingCredential::Pin(pin) => hash_parts(&[&salt[..], pin.as_bytes()]),
    };
    let mut aes_key = Zeroizing::new([0; 16]);
    aes_key.copy_from_slice(&aes_hash.as_ref()[..16]);

    let challenge = random::<16>(&rng)?;
    let mut encrypted = challenge.clone();
    pairing::cipher(&aes_key, &mut encrypted[..], true)?;
    let challenge_reply = step(
        &https,
        &connector,
        &base,
        &format!("&clientchallenge={}", hex(&encrypted[..])),
    )
    .await?;
    let mut response = Zeroizing::new(decode_hex(
        challenge_reply.challengeresponse.as_deref(),
        48,
    )?);
    if response.len() != 48 {
        return Err(bad_reply().into());
    }
    pairing::cipher(&aes_key, &mut response, false)?;

    let secret = random::<16>(&rng)?;
    let client_cert_signature = pairing::certificate_signature(client_cert.as_bytes())?;
    let response_hash = hash_parts(&[&response[32..], &client_cert_signature, &secret[..]]);
    let mut encrypted_hash = Zeroizing::new(response_hash.as_ref().to_vec());
    pairing::cipher(&aes_key, &mut encrypted_hash, true)?;
    let proof = step(
        &https,
        &connector,
        &base,
        &format!("&serverchallengeresp={}", hex(&encrypted_hash)),
    )
    .await?;
    let server_proof = Zeroizing::new(decode_hex(proof.pairingsecret.as_deref(), 1040)?);
    if server_proof.len() <= 16
        || !pairing::verify(&server_cert, &server_proof[..16], &server_proof[16..])
    {
        return Err(Error::new(
            ErrorKind::PermissionDenied,
            "Сервер не подтвердил владение сертификатом",
        )
        .into());
    }
    let certificate_signature = pairing::certificate_signature(&server_cert)?;
    let expected = hash_parts(&[&challenge[..], &certificate_signature, &server_proof[..16]]);
    if !bool::from(expected.as_ref().ct_eq(&response[..32])) {
        return Err(Error::new(
            ErrorKind::PermissionDenied,
            "Сервер отклонил пароль или PIN Beam",
        )
        .into());
    }
    let mut client_proof = Zeroizing::new(secret.to_vec());
    client_proof.extend(identity.sign(&secret[..])?);
    let client_request = Zeroizing::new(format!("&clientpairingsecret={}", hex(&client_proof)));
    step(&https, &connector, &base, &client_request).await?;
    step(&https, &connector, &base, "&phrase=pairchallenge").await?;
    let (info, _, _) = timeout(
        REQUEST_TIMEOUT,
        paired_server_info(&https, &connector, &client_id),
    )
    .await??;
    if info.beam_server != Some(1)
        || info.discovery_only == Some(1)
        || info.uniqueid != discovery.uniqueid
    {
        return Err(bad_reply().into());
    }

    Ok(PairedHost {
        id: info.uniqueid,
        name: info.hostname,
        address: http.to_string(),
        routes: vec![(http.host().trim_matches(['[', ']']).to_owned(), http_port)],
        credentials: Credentials {
            server_pin: Zeroizing::new(String::from_utf8(server_cert)?),
            client_id,
            client_cert,
            client_key,
        },
    })
}

async fn step(
    https: &Authority,
    connector: &TlsConnector,
    base: &str,
    fields: &str,
) -> Result<pair::Reply> {
    step_timeout(https, connector, base, fields, REQUEST_TIMEOUT).await
}

async fn step_timeout(
    https: &Authority,
    connector: &TlsConnector,
    base: &str,
    fields: &str,
    wait: Duration,
) -> Result<pair::Reply> {
    let path = Zeroizing::new(format!("{base}{fields}"));
    timeout(wait, async {
        let (stream, _) = connect_paired(https, connector).await?;
        let xml = request_xml(stream, https, &path, pair::MAX_PAIR_BYTES).await?;
        pair::Reply::from_xml(str::from_utf8(&xml)?)
    })
    .await?
}

fn random<const SIZE: usize>(rng: &SystemRandom) -> Result<Zeroizing<[u8; SIZE]>> {
    let mut result = Zeroizing::new([0; SIZE]);
    rng.fill(&mut *result)
        .map_err(|_| Error::other("Не удалось получить случайные данные"))?;
    Ok(result)
}

fn hash_parts(parts: &[&[u8]]) -> Digest {
    let mut digest = Context::new(&SHA256);
    for part in parts {
        digest.update(part);
    }
    digest.finish()
}

fn decode_hex(value: Option<&str>, limit: usize) -> Result<Vec<u8>> {
    let value = value
        .filter(|value| !value.is_empty() && value.len() <= limit * 2 && value.len() % 2 == 0)
        .filter(|value| value.bytes().all(|byte| byte.is_ascii_hexdigit()))
        .ok_or_else(bad_reply)?;
    (0..value.len())
        .step_by(2)
        .map(|index| u8::from_str_radix(&value[index..index + 2], 16).map_err(Into::into))
        .collect()
}

pub fn hex(bytes: &[u8]) -> String {
    const DIGITS: &[u8; 16] = b"0123456789abcdef";
    let mut text = String::with_capacity(bytes.len() * 2);
    for &byte in bytes {
        text.push(DIGITS[(byte >> 4) as usize].into());
        text.push(DIGITS[(byte & 15) as usize].into());
    }
    text
}

fn escape(value: &str) -> String {
    use std::fmt::Write;
    let mut escaped = String::with_capacity(value.len());
    for byte in value.bytes() {
        if byte.is_ascii_alphanumeric() || b"-._~".contains(&byte) {
            escaped.push(byte.into());
        } else {
            write!(escaped, "%{byte:02X}").expect("write to String");
        }
    }
    escaped
}

fn bad_reply() -> Error {
    Error::new(ErrorKind::InvalidData, "Некорректный ответ сопряжения Beam")
}
fn invalid(message: &str) -> Error {
    Error::new(ErrorKind::InvalidInput, message)
}
