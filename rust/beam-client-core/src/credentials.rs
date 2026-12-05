use serde::{Deserialize, Serialize};
use zeroize::Zeroizing;

#[derive(Clone, Deserialize, Serialize)]
pub struct Credentials {
    pub server_pin: Zeroizing<String>,
    pub client_id: Zeroizing<String>,
    pub client_cert: Zeroizing<String>,
    pub client_key: Zeroizing<String>,
}

pub struct CredentialRef<'a> {
    pub server_pin: &'a str,
    pub client_id: &'a str,
    pub client_cert: &'a str,
    pub client_key: &'a str,
}

impl Credentials {
    pub fn as_ref(&self) -> CredentialRef<'_> {
        CredentialRef {
            server_pin: &self.server_pin,
            client_id: &self.client_id,
            client_cert: &self.client_cert,
            client_key: &self.client_key,
        }
    }
}

#[derive(Clone, Deserialize, Serialize)]
pub struct PairedHost {
    pub id: String,
    pub name: String,
    pub address: String,
    pub routes: Vec<(String, u16)>,
    pub credentials: Credentials,
}
