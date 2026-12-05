use std::{
    collections::HashSet,
    io::{Error, Read, Result},
    time::{Duration, Instant},
};

const LIMIT: usize = 65536;
const LEGACY_NODES: [&str; 6] = [
    "tcp://easytier.weiai.org.cn:11010",
    "tcp://225284.xyz:11010",
    "tcp://us01.225284.xyz:11010",
    "udp://us01.225284.xyz:11010",
    "tcp://easytier-us.slarker.me:11010",
    "tcp://dreamlife.indevs.in:11010",
];

pub(super) fn nodes() -> String {
    let online = download().ok();
    candidates(online.as_deref().unwrap_or_default())
}

fn node(uri: &str) -> Option<(&str, String, u16)> {
    let (protocol, address) = uri.split_once("://")?;
    let (host, port) = address.rsplit_once(':')?;
    if !matches!(protocol, "tcp" | "udp")
        || host.len() > 253
        || !host.contains('.')
        || host
            .bytes()
            .all(|byte| byte.is_ascii_digit() || byte == b'.')
        || !host.split('.').all(|label| {
            !label.is_empty()
                && label.len() <= 63
                && label.as_bytes()[0].is_ascii_alphanumeric()
                && label.as_bytes()[label.len() - 1].is_ascii_alphanumeric()
                && label
                    .bytes()
                    .all(|byte| byte.is_ascii_alphanumeric() || byte == b'-')
        })
        || port.is_empty()
        || port.len() > 5
        || !port.bytes().all(|byte| byte.is_ascii_digit())
    {
        return None;
    }
    let host = host.to_ascii_lowercase();
    let port: u16 = port.parse().ok()?;
    (port != 0 && !host.ends_with(".local")).then_some((protocol, host, port))
}

fn candidates(catalog: &str) -> String {
    let mut hosts: HashSet<_> = LEGACY_NODES
        .iter()
        .filter_map(|uri| node(uri).map(|(_, host, _)| host))
        .collect();
    let mut selected = Vec::new();
    let mut entries = catalog.split_ascii_whitespace();
    for uri in entries.by_ref().take(256) {
        let Some((protocol, host, port)) = node(uri) else {
            return LEGACY_NODES.join(" ");
        };
        if selected.len() < 2 && hosts.insert(host.clone()) {
            selected.push(format!("{protocol}://{host}:{port}"));
        }
    }
    if entries.next().is_some() {
        return LEGACY_NODES.join(" ");
    }
    selected.extend(LEGACY_NODES.map(str::to_owned));
    selected.join(" ")
}

fn download() -> Result<String> {
    let deadline = Instant::now() + Duration::from_secs(8);
    let mut response = crate::winhttp::Response::get(
        "jughodorf.github.io",
        "/beam-site/easytier-nodes.txt",
        2000,
    )?;
    if response.status != 200 {
        return Err(Error::other("Beam Connect: каталог узлов недоступен"));
    }
    let mut body = Vec::new();
    let mut buffer = [0; 4096];
    loop {
        if Instant::now() >= deadline {
            return Err(Error::other(
                "Beam Connect: истекло время загрузки каталога",
            ));
        }
        let count = response.read(&mut buffer)?;
        if count == 0 {
            break;
        }
        if body.len() + count > LIMIT {
            return Err(Error::other("Beam Connect: каталог узлов слишком большой"));
        }
        body.extend_from_slice(&buffer[..count]);
    }
    String::from_utf8(body).map_err(Error::other)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn retains_existing_anchors_and_selects_two_distinct_catalog_hosts() {
        let result = candidates(
            "tcp://new.Example:11010 udp://new.example:11010 tcp://another.example:1 tcp://third.example:2",
        );
        assert!(result.starts_with("tcp://new.example:11010 tcp://another.example:1 "));
        assert!(result.ends_with(&LEGACY_NODES.join(" ")));
        for invalid in [
            "tcp://127.0.0.1:1",
            "tcp://test.local:12",
            "udp://test.example:+22",
            "udp://test.example:0",
            "tcp://test.example:22\nsecret=bad",
        ] {
            assert_eq!(candidates(invalid), LEGACY_NODES.join(" "));
        }
    }
}
