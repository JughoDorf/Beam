use std::{
    io::{Error, ErrorKind, Result},
    time::{SystemTime, UNIX_EPOCH},
};

use aes::{
    Aes128,
    cipher::{BlockCipherDecrypt, BlockCipherEncrypt, KeyInit},
};
use openssl::{
    asn1::Asn1Time,
    bn::BigNum,
    error::ErrorStack,
    hash::MessageDigest,
    pkey::{PKey, Private},
    rsa::Rsa,
    sign::{Signer, Verifier},
    x509::{X509, X509NameBuilder},
};
use zeroize::Zeroizing;

pub struct Identity {
    certificate: X509,
    key: PKey<Private>,
}

impl Identity {
    pub fn generate(serial: u64) -> Result<Self> {
        let now: i64 = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map_err(Error::other)?
            .as_secs()
            .try_into()
            .map_err(Error::other)?;
        let start = certificate_time(now - 60)?;
        let end = certificate_time(now.saturating_add(10 * 365 * 24 * 60 * 60))?;
        Self::new(serial, &start, &end).map_err(Error::other)
    }

    fn new(serial: u64, start: &Asn1Time, end: &Asn1Time) -> std::result::Result<Self, ErrorStack> {
        let key = PKey::from_rsa(Rsa::generate(2048)?)?;
        let mut name = X509NameBuilder::new()?;
        name.append_entry_by_text("CN", "Beam Client")?;
        let name = name.build();
        let serial = BigNum::from_slice(&serial.to_be_bytes())?.to_asn1_integer()?;
        let mut certificate = X509::builder()?;
        certificate.set_version(2)?;
        certificate.set_serial_number(&serial)?;
        certificate.set_subject_name(&name)?;
        certificate.set_issuer_name(&name)?;
        certificate.set_not_before(start)?;
        certificate.set_not_after(end)?;
        certificate.set_pubkey(&key)?;
        certificate.sign(&key, MessageDigest::sha256())?;
        Ok(Self {
            certificate: certificate.build(),
            key,
        })
    }

    pub fn pem(&self, private_key: bool) -> Result<Zeroizing<String>> {
        let mut pem = Zeroizing::new(if private_key {
            self.key.private_key_to_pem_pkcs8().map_err(Error::other)?
        } else {
            self.certificate.to_pem().map_err(Error::other)?
        });
        match String::from_utf8(std::mem::take(&mut *pem)) {
            Ok(text) => Ok(Zeroizing::new(text)),
            Err(error) => {
                let _pem = Zeroizing::new(error.into_bytes());
                Err(Error::new(ErrorKind::InvalidData, "Некорректный PEM"))
            }
        }
    }

    pub fn sign(&self, message: &[u8]) -> Result<Vec<u8>> {
        Signer::new(MessageDigest::sha256(), &self.key)
            .and_then(|mut signer| signer.sign_oneshot_to_vec(message))
            .map_err(Error::other)
    }
}

fn certificate_time(seconds: i64) -> Result<Asn1Time> {
    // ASN.1 calendar time avoids the 32-bit time_t limit on armeabi-v7a.
    let date = chrono::DateTime::from_timestamp(seconds, 0)
        .ok_or_else(|| Error::new(ErrorKind::InvalidInput, "Некорректное время сертификата"))?;
    Asn1Time::from_str_x509(&date.format("%Y%m%d%H%M%SZ").to_string()).map_err(Error::other)
}

pub fn certificate_signature(pem: &[u8]) -> Result<Vec<u8>> {
    let cert = X509::from_pem(pem).map_err(Error::other)?;
    let signature = cert.signature().as_slice();
    if signature.is_empty() || signature.len() > 1024 {
        return Err(Error::new(
            ErrorKind::InvalidData,
            "Некорректная подпись сертификата",
        ));
    }
    Ok(signature.to_vec())
}

pub fn verify(pem: &[u8], message: &[u8], signature: &[u8]) -> bool {
    fn verify_inner(
        pem: &[u8],
        message: &[u8],
        signature: &[u8],
    ) -> std::result::Result<bool, ErrorStack> {
        let key = X509::from_pem(pem)?.public_key()?;
        Ok(Verifier::new(MessageDigest::sha256(), &key)?.verify_oneshot(signature, message)?)
    }
    verify_inner(pem, message, signature).unwrap_or(false)
}

pub fn cipher(key: &[u8; 16], data: &mut [u8], encrypt: bool) -> Result<()> {
    let (blocks, rest) = data.as_chunks_mut::<16>();
    if blocks.is_empty() || !rest.is_empty() {
        return Err(Error::new(
            ErrorKind::InvalidData,
            "Ошибка шифрования при сопряжении",
        ));
    }
    let cipher = Aes128::new(key.into());
    for block in blocks {
        if encrypt {
            cipher.encrypt_block(block.into());
        } else {
            cipher.decrypt_block(block.into());
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn certificates_can_expire_past_2038_on_32_bit_targets() {
        let end = certificate_time(2_208_988_800).unwrap();
        let expected = Asn1Time::from_str_x509("20400101000000Z").unwrap();
        assert_eq!(end.compare(&expected).unwrap(), std::cmp::Ordering::Equal);
    }

    #[test]
    fn identity_round_trips_and_verifies_pairing_proof() {
        let identity = Identity::generate(u64::MAX).unwrap();
        let certificate = identity.pem(false).unwrap();
        let signature = identity.sign(b"beam pairing proof").unwrap();
        assert_eq!(
            certificate_signature(certificate.as_bytes()).unwrap().len(),
            256
        );
        assert!(verify(
            certificate.as_bytes(),
            b"beam pairing proof",
            &signature
        ));
        assert!(!verify(certificate.as_bytes(), b"wrong proof", &signature));
        assert!(
            identity
                .pem(true)
                .unwrap()
                .starts_with("-----BEGIN PRIVATE KEY-----")
        );
    }

    #[test]
    fn pairing_cipher_keeps_aes_wire_format() {
        let mut block = [0; 16];
        cipher(&[0; 16], &mut block, true).unwrap();
        assert_eq!(
            block,
            [
                0x66, 0xe9, 0x4b, 0xd4, 0xef, 0x8a, 0x2c, 0x3b, 0x88, 0x4c, 0xfa, 0x59, 0xca, 0x34,
                0x2b, 0x2e
            ]
        );
        cipher(&[0; 16], &mut block, false).unwrap();
        assert_eq!(block, [0; 16]);
        assert!(cipher(&[0; 16], &mut [0; 15], false).is_err());
    }
}
