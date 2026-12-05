use std::{
    ffi::{CStr, c_char},
    io::{self, Read, Write},
    path::Path,
    ptr, slice,
    sync::Arc,
};

use rustls::{
    DigitallySignedStruct, DistinguishedName, ServerConfig, ServerConnection, SignatureScheme,
    client::danger::HandshakeSignatureValid,
    crypto::{WebPkiSupportedAlgorithms, ring, verify_tls12_signature, verify_tls13_signature},
    pki_types::{CertificateDer, PrivateKeyDer, UnixTime, pem::PemObject},
    server::{
        NoServerSessionStorage,
        danger::{ClientCertVerified, ClientCertVerifier},
    },
};

#[derive(Debug)]
struct GameStreamCertificate(WebPkiSupportedAlgorithms);

impl ClientCertVerifier for GameStreamCertificate {
    fn root_hint_subjects(&self) -> &[DistinguishedName] {
        &[]
    }

    fn verify_client_cert(
        &self,
        _leaf: &CertificateDer<'_>,
        _chain: &[CertificateDer<'_>],
        _now: UnixTime,
    ) -> Result<ClientCertVerified, rustls::Error> {
        // GameStream pairs self-signed device certificates. The TLS signature
        // proves possession of the key, then the request dispatcher checks
        // the exact certificate against its pairing store or assigns guest access.
        Ok(ClientCertVerified::assertion())
    }

    fn verify_tls12_signature(
        &self,
        message: &[u8],
        cert: &CertificateDer<'_>,
        signature: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, rustls::Error> {
        verify_tls12_signature(message, cert, signature, &self.0)
    }

    fn verify_tls13_signature(
        &self,
        message: &[u8],
        cert: &CertificateDer<'_>,
        signature: &DigitallySignedStruct,
    ) -> Result<HandshakeSignatureValid, rustls::Error> {
        verify_tls13_signature(message, cert, signature, &self.0)
    }

    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        self.0.supported_schemes()
    }
}

struct Config(Arc<ServerConfig>);

impl Config {
    fn from_files(
        cert: &Path,
        key: &Path,
        device_port: bool,
    ) -> Result<Self, Box<dyn std::error::Error>> {
        let certificates = CertificateDer::pem_file_iter(cert)?.collect::<Result<Vec<_>, _>>()?;
        let key = PrivateKeyDer::from_pem_file(key)?;
        let provider = ring::default_provider();
        let verifier = GameStreamCertificate(provider.signature_verification_algorithms);
        let builder = ServerConfig::builder_with_provider(Arc::new(provider))
            .with_safe_default_protocol_versions()?;
        let builder = if device_port {
            builder.with_client_cert_verifier(Arc::new(verifier))
        } else {
            builder.with_no_client_auth()
        };
        let mut config = builder.with_single_cert(certificates, key)?;
        if device_port {
            // Device clients can replace their certificate during enrollment.
            // A fresh handshake presents the selected device on each connection.
            config.session_storage = Arc::new(NoServerSessionStorage {});
            config.send_tls13_tickets = 0;
        }
        Ok(Self(Arc::new(config)))
    }
}

struct Connection {
    tls: ServerConnection,
    failed: bool,
}

/// Paths are UTF-8, NUL-terminated filesystem paths. The handle owns its TLS configuration.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_tls_config_open(
    certificate: *const c_char,
    key: *const c_char,
    device_port: bool,
) -> *mut Config {
    let opened = (|| {
        let certificate = unsafe { CStr::from_ptr(certificate) }.to_str()?;
        let key = unsafe { CStr::from_ptr(key) }.to_str()?;
        Config::from_files(Path::new(certificate), Path::new(key), device_port)
    })();
    match opened {
        Ok(config) => Box::into_raw(Box::new(config)),
        Err(error) => {
            eprintln!("Beam TLS: {error}");
            ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_tls_config_close(config: *mut Config) {
    drop(unsafe { Box::from_raw(config) });
}

#[unsafe(no_mangle)]
extern "C" fn beam_tls_connection_open(config: &Config) -> *mut Connection {
    let Ok(mut tls) = ServerConnection::new(config.0.clone()) else {
        return ptr::null_mut();
    };
    tls.set_buffer_limit(Some(32 * 1024));
    Box::into_raw(Box::new(Connection { tls, failed: false }))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_tls_connection_close(connection: *mut Connection) {
    drop(unsafe { Box::from_raw(connection) });
}

#[unsafe(no_mangle)]
extern "C" fn beam_tls_state(conn: &Connection) -> u8 {
    u8::from(conn.tls.wants_write())
        | (u8::from(conn.tls.is_handshaking()) << 1)
        | (u8::from(conn.failed) << 2)
}

/// Socket bytes remain valid for this synchronous call.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_tls_receive(conn: &mut Connection, input: *const u8, len: usize) {
    // read_tls may consume only a prefix. Keep the remainder until all bytes
    // have been processed, including fragmented or coalesced TLS records.
    let mut pending = unsafe { slice::from_raw_parts(input, len) };
    while !pending.is_empty() {
        match conn.tls.read_tls(&mut pending) {
            Ok(n) if n > 0 && conn.tls.process_new_packets().is_ok() => {}
            _ => {
                conn.failed = true;
                return;
            }
        }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_tls_drain(conn: &mut Connection, output: *mut u8, len: usize) -> i32 {
    let mut output = unsafe { slice::from_raw_parts_mut(output, len) };
    transfer(conn.tls.write_tls(&mut output))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_tls_read(conn: &mut Connection, output: *mut u8, len: usize) -> i32 {
    let output = unsafe { slice::from_raw_parts_mut(output, len) };
    transfer(conn.tls.reader().read(output))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_tls_write(conn: &mut Connection, input: *const u8, len: usize) -> i32 {
    let input = unsafe { slice::from_raw_parts(input, len) };
    transfer(conn.tls.writer().write(input))
}

fn transfer(result: io::Result<usize>) -> i32 {
    match result {
        Ok(size) => size.try_into().unwrap_or(-1),
        Err(error) if error.kind() == io::ErrorKind::WouldBlock => -2,
        Err(_) => -1,
    }
}

/// The borrowed pointer remains valid while the caller owns the connection and
/// does not advance the TLS state.
#[unsafe(no_mangle)]
extern "C" fn beam_tls_peer_certificate(conn: &Connection, len: &mut usize) -> *const u8 {
    let peer = conn.tls.peer_certificates().and_then(|chain| chain.first());
    *len = peer.map_or(0, |cert| cert.as_ref().len());
    peer.map_or(ptr::null(), |cert| cert.as_ref().as_ptr())
}

#[unsafe(no_mangle)]
extern "C" fn beam_tls_shutdown(conn: &mut Connection) {
    conn.tls.send_close_notify();
}
