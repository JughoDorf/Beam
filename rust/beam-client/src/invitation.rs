use std::{
    io::{self, Error, ErrorKind},
    net::{Ipv4Addr, Ipv6Addr, SocketAddrV4},
};

use base64::{
    Engine,
    engine::general_purpose::{URL_SAFE, URL_SAFE_NO_PAD},
};
use serde::Deserialize;
use zeroize::Zeroizing;

pub const MAX_LENGTH: usize = 4096;
pub const SCHEME: &str = "beam-easytier:";
const PREFIX: &str = "beam-easytier:v1:";

#[derive(Clone)]
pub struct Invitation {
    pub encoded: Zeroizing<String>,
    pub network: String,
    pub secret: Zeroizing<String>,
    pub address: SocketAddrV4,
    pub peers: String,
    pub direct_only: bool,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Fields {
    version: u8,
    network: String,
    secret: Zeroizing<String>,
    subnet: String,
    peers: String,
    port: u16,
    direct_only: bool,
}

fn invalid() -> Error {
    Error::new(
        ErrorKind::InvalidInput,
        "Приглашение Beam Connect недействительно. Скопируйте его из раздела «Интернет» на сервере.",
    )
}

impl Invitation {
    pub fn parse(text: &str) -> io::Result<Self> {
        let text = text.trim();
        let payload = text
            .strip_prefix(PREFIX)
            .filter(|payload| !payload.is_empty() && text.len() <= MAX_LENGTH)
            .ok_or_else(invalid)?;
        let engine = if payload.ends_with('=') {
            &URL_SAFE
        } else {
            &URL_SAFE_NO_PAD
        };
        let decoded = Zeroizing::new(engine.decode(payload).map_err(|_| invalid())?);
        let fields: Fields = serde_json::from_slice(&decoded).map_err(|_| invalid())?;
        let network = fields.network.strip_prefix("beam-");
        if fields.version != 1
            || !network.is_some_and(|name| hex(name, 32))
            || !hex(&fields.secret, 64)
            || !(1024..=65514).contains(&fields.port)
        {
            return Err(invalid());
        }
        let mut subnet = fields.subnet.split('.');
        let (Some("10"), Some(b), Some(c), Some("0"), None) = (
            subnet.next(),
            subnet.next(),
            subnet.next(),
            subnet.next(),
            subnet.next(),
        ) else {
            return Err(invalid());
        };
        let b = decimal(b, 3)
            .and_then(|part| u8::try_from(part).ok())
            .ok_or_else(invalid)?;
        let c = decimal(c, 3)
            .and_then(|part| u8::try_from(part).ok())
            .ok_or_else(invalid)?;
        if fields.peers.len() > 2048 {
            return Err(invalid());
        }
        let peers: Vec<_> = fields.peers.split_ascii_whitespace().collect();
        if peers.is_empty() || peers.len() > 8 || peers.iter().any(|peer| !valid_peer(peer)) {
            return Err(invalid());
        }
        Ok(Self {
            encoded: Zeroizing::new(text.to_owned()),
            network: fields.network,
            secret: fields.secret,
            address: SocketAddrV4::new(Ipv4Addr::new(10, b, c, 1), fields.port),
            peers: peers.join(" "),
            direct_only: fields.direct_only,
        })
    }
}

fn hex(value: &str, length: usize) -> bool {
    value.len() == length
        && value
            .bytes()
            .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
}

fn decimal(value: &str, max_digits: usize) -> Option<u16> {
    if value.is_empty()
        || value.len() > max_digits
        || !value.bytes().all(|byte| byte.is_ascii_digit())
    {
        return None;
    }
    value.parse().ok()
}

fn valid_peer(peer: &str) -> bool {
    let Some((scheme, address)) = peer.split_once("://") else {
        return false;
    };
    let Some((host, port)) = address.rsplit_once(':') else {
        return false;
    };
    if !matches!(scheme, "udp" | "tcp") || !decimal(port, 5).is_some_and(|port| port > 0) {
        return false;
    }
    if let Some(ip) = host
        .strip_prefix('[')
        .and_then(|host| host.strip_suffix(']'))
    {
        return ip.parse::<Ipv6Addr>().is_ok();
    }
    host.len() <= 253
        && host
            .as_bytes()
            .first()
            .is_some_and(u8::is_ascii_alphanumeric)
        && host
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'.' | b'-'))
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use serde_json::{Value, json};

    fn fixture() -> Value {
        json!({"version": 1, "network": format!("beam-{}", "a".repeat(32)), "secret": "b".repeat(64),
               "subnet": "10.200.122.0", "port": 52000, "peers": "udp://example.org:11010  tcp://[2001:db8::1]:11010", "direct_only": true})
    }

    pub fn fixture_link() -> String {
        format!("{PREFIX}{}", URL_SAFE_NO_PAD.encode(fixture().to_string()))
    }

    #[test]
    fn reads_both_web_and_padded_v1_invitations() {
        for engine in [&URL_SAFE_NO_PAD, &URL_SAFE] {
            let link = format!("{PREFIX}{}", engine.encode(fixture().to_string()));
            let invitation = Invitation::parse(&link).unwrap();
            assert_eq!(invitation.address.to_string(), "10.200.122.1:52000");
            assert_eq!(
                invitation.peers,
                "udp://example.org:11010 tcp://[2001:db8::1]:11010"
            );
            assert!(invitation.direct_only);
        }
    }

    #[test]
    fn rejects_invalid_links_before_writing_any_helper_settings() {
        for (field, value) in [
            ("network", json!("beam-invalid\nrpc=11010")),
            ("secret", json!("wrong")),
            ("peers", json!("")),
            ("peers", json!("udp://user@example.org:11010")),
            ("peers", json!("https://example.org:443")),
            ("peers", json!("udp://[::::]:11010")),
            ("peers", json!("tcp://example.org:0")),
            ("subnet", json!("10.256.1.0")),
            ("subnet", json!("192.168.1.0")),
            ("port", json!(65515)),
            ("direct_only", json!(1)),
            ("version", json!(2)),
            ("extra", json!(true)),
        ] {
            let mut fields = fixture();
            fields[field] = value;
            let link = format!("{PREFIX}{}", URL_SAFE_NO_PAD.encode(fields.to_string()));
            assert!(Invitation::parse(&link).is_err(), "{field}");
        }
        assert!(Invitation::parse(&format!("{PREFIX}{}", "a".repeat(MAX_LENGTH))).is_err());
    }
}
