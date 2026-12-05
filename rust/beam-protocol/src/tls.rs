use std::{
    io::{Error, ErrorKind},
    path::Path,
    sync::{Arc, OnceLock},
};

use rustls::{
    CertificateError, ClientConfig, DigitallySignedStruct, DistinguishedName, ServerConfig,
    SignatureScheme,
    client::{
        Resumption,
        danger::{HandshakeSignatureValid, ServerCertVerified, ServerCertVerifier},
    },
    crypto::{WebPkiSupportedAlgorithms, ring, verify_tls12_signature, verify_tls13_signature},
    pki_types::{CertificateDer, PrivateKeyDer, ServerName, UnixTime, pem::PemObject},
    server::danger::{ClientCertVerified, ClientCertVerifier},
};

use crate::Result;

#[derive(Debug)]
struct PinnedCertificate {
    leaf: Leaf,
    algorithms: WebPkiSupportedAlgorithms,
}

#[derive(Debug)]
enum Leaf {
    Known(CertificateDer<'static>),
    DuringPairing(Arc<OnceLock<CertificateDer<'static>>>),
}

impl PinnedCertificate {
    fn load(path: &Path, algorithms: WebPkiSupportedAlgorithms) -> Result<Self> {
        Ok(Self {
            leaf: Leaf::Known(CertificateDer::from_pem_file(path)?),
            algorithms,
        })
    }

    fn check(&self, leaf: &CertificateDer<'_>) -> std::result::Result<(), rustls::Error> {
        // Pairing supplies a specific self-signed leaf, independent of the
        // current IP address or DNS name. TLS still verifies possession of its key.
        let pinned = match &self.leaf {
            Leaf::Known(pinned) => pinned,
            Leaf::DuringPairing(leaf_cache) => leaf_cache.get_or_init(|| leaf.clone().into_owned()),
        };
        if leaf != pinned {
            return Err(CertificateError::ApplicationVerificationFailure.into());
        }
        Ok(())
    }
}

impl ServerCertVerifier for PinnedCertificate {
    fn verify_server_cert(
        &self,
        leaf: &CertificateDer<'_>,
        _chain: &[CertificateDer<'_>],
        _name: &ServerName<'_>,
        _ocsp: &[u8],
        _now: UnixTime,
    ) -> std::result::Result<ServerCertVerified, rustls::Error> {
        self.check(leaf)?;
        Ok(ServerCertVerified::assertion())
    }

    fn verify_tls12_signature(
        &self,
        message: &[u8],
        cert: &CertificateDer<'_>,
        signature: &DigitallySignedStruct,
    ) -> std::result::Result<HandshakeSignatureValid, rustls::Error> {
        verify_tls12_signature(message, cert, signature, &self.algorithms)
    }

    fn verify_tls13_signature(
        &self,
        message: &[u8],
        cert: &CertificateDer<'_>,
        signature: &DigitallySignedStruct,
    ) -> std::result::Result<HandshakeSignatureValid, rustls::Error> {
        verify_tls13_signature(message, cert, signature, &self.algorithms)
    }

    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        self.algorithms.supported_schemes()
    }
}

impl ClientCertVerifier for PinnedCertificate {
    fn root_hint_subjects(&self) -> &[DistinguishedName] {
        &[]
    }

    fn verify_client_cert(
        &self,
        leaf: &CertificateDer<'_>,
        _chain: &[CertificateDer<'_>],
        _now: UnixTime,
    ) -> std::result::Result<ClientCertVerified, rustls::Error> {
        self.check(leaf)?;
        Ok(ClientCertVerified::assertion())
    }

    fn verify_tls12_signature(
        &self,
        message: &[u8],
        cert: &CertificateDer<'_>,
        signature: &DigitallySignedStruct,
    ) -> std::result::Result<HandshakeSignatureValid, rustls::Error> {
        verify_tls12_signature(message, cert, signature, &self.algorithms)
    }

    fn verify_tls13_signature(
        &self,
        message: &[u8],
        cert: &CertificateDer<'_>,
        signature: &DigitallySignedStruct,
    ) -> std::result::Result<HandshakeSignatureValid, rustls::Error> {
        verify_tls13_signature(message, cert, signature, &self.algorithms)
    }

    fn supported_verify_schemes(&self) -> Vec<SignatureScheme> {
        self.algorithms.supported_schemes()
    }
}

fn certificate_chain(path: &Path) -> Result<Vec<CertificateDer<'static>>> {
    let certs = CertificateDer::pem_file_iter(path)?.collect::<std::result::Result<Vec<_>, _>>()?;
    if certs.is_empty() {
        return Err(Error::new(ErrorKind::InvalidData, "certificate file is empty").into());
    }
    Ok(certs)
}

pub fn client_config(
    server_pin: &Path,
    client_certificate: &Path,
    client_key: &Path,
) -> Result<ClientConfig> {
    pinned_client_config(
        Leaf::Known(CertificateDer::from_pem_file(server_pin)?),
        certificate_chain(client_certificate)?,
        PrivateKeyDer::from_pem_file(client_key)?,
    )
}

pub fn client_config_from_pem(
    server_pin: &[u8],
    client_certificate: &[u8],
    client_key: &[u8],
) -> Result<ClientConfig> {
    pinned_client_config(
        Leaf::Known(CertificateDer::from_pem_slice(server_pin)?),
        CertificateDer::pem_slice_iter(client_certificate)
            .collect::<std::result::Result<Vec<_>, _>>()?,
        PrivateKeyDer::from_pem_slice(client_key)?,
    )
}

/// Temporarily pin the TLS leaf during password-authenticated enrollment.
/// The caller must authenticate this leaf in the pairing protocol before saving it.
pub fn pairing_client_config(
    client_certificate: &[u8],
    client_key: &[u8],
) -> Result<(ClientConfig, Arc<OnceLock<CertificateDer<'static>>>)> {
    let leaf = Arc::new(OnceLock::new());
    let config = pinned_client_config(
        Leaf::DuringPairing(leaf.clone()),
        CertificateDer::pem_slice_iter(client_certificate)
            .collect::<std::result::Result<Vec<_>, _>>()?,
        PrivateKeyDer::from_pem_slice(client_key)?,
    )?;
    Ok((config, leaf))
}

fn pinned_client_config(
    leaf: Leaf,
    certificates: Vec<CertificateDer<'static>>,
    key: PrivateKeyDer<'static>,
) -> Result<ClientConfig> {
    let provider = Arc::new(ring::default_provider());
    let pin = PinnedCertificate {
        leaf,
        algorithms: provider.signature_verification_algorithms,
    };
    let mut config = ClientConfig::builder_with_provider(provider)
        .with_safe_default_protocol_versions()?
        .dangerous()
        .with_custom_certificate_verifier(Arc::new(pin))
        .with_client_auth_cert(certificates, key)?;
    // Beam 2.4's OpenSSL server requires client certificates but does not set a
    // session ID context. Its TLS 1.3 resumption attempt can fail with InternalError.
    config.resumption = Resumption::disabled();
    Ok(config)
}

pub fn server_config(
    client_pin: &Path,
    server_certificate: &Path,
    server_key: &Path,
) -> Result<ServerConfig> {
    let provider = Arc::new(ring::default_provider());
    let pin = PinnedCertificate::load(client_pin, provider.signature_verification_algorithms)?;
    let config = ServerConfig::builder_with_provider(provider)
        .with_safe_default_protocol_versions()?
        .with_client_cert_verifier(Arc::new(pin))
        .with_single_cert(
            certificate_chain(server_certificate)?,
            PrivateKeyDer::from_pem_file(server_key)?,
        )?;
    Ok(config)
}
