use std::{
    collections::{BTreeMap, BTreeSet},
    io::Error,
    net::{IpAddr, Ipv4Addr, SocketAddr, SocketAddrV6},
    time::Duration,
};

use beam_protocol::{DEFAULT_HTTP_PORT, DEFAULT_HTTPS_PORT, Result, ServerInfo};
use mdns_sd::{ScopedIp, ServiceDaemon, ServiceEvent};
use tokio::{
    task::JoinSet,
    time::{Instant, timeout_at},
};

const SERVICE: &str = "_nvstream._tcp.local.";
const BROWSE_TIME: Duration = Duration::from_millis(1800);
const PROBE_TIME: Duration = Duration::from_secs(3);
const MAX_ADDRESSES: usize = 64;
const PARALLEL_PROBES: usize = 12;
const HTTPS_OFFSET: u16 = DEFAULT_HTTP_PORT - DEFAULT_HTTPS_PORT;

pub struct Host {
    pub id: String,
    pub name: String,
    pub address: SocketAddr,
}

pub async fn find() -> Result<Vec<Host>> {
    find_reporting(|_| {}).await
}

pub async fn find_reporting(mut found: impl FnMut(Host)) -> Result<Vec<Host>> {
    let addresses = tokio::task::spawn_blocking(browse).await??;
    let deadline = Instant::now() + PROBE_TIME;
    let mut addresses = addresses.into_iter();
    let mut probes = JoinSet::new();
    let mut hosts = BTreeMap::<String, Host>::new();

    loop {
        for address in addresses.by_ref().take(PARALLEL_PROBES - probes.len()) {
            probes.spawn(async move {
                let response = timeout_at(deadline, crate::net::probe(&address.to_string())).await;
                let Ok(Ok(info)) = response else { return None };
                confirmed(address, info)
            });
        }
        let Some(result) = probes.join_next().await else {
            break;
        };
        if let Some(host) = result?
            && hosts
                .get(&host.id)
                .is_none_or(|current| host.address < current.address)
        {
            found(Host {
                id: host.id.clone(),
                name: host.name.clone(),
                address: host.address,
            });
            hosts.insert(host.id.clone(), host);
        }
    }

    let mut hosts: Vec<_> = hosts.into_values().collect();
    hosts.sort_by_cached_key(|host| (host.name.to_lowercase(), host.address));
    Ok(hosts)
}

fn browse() -> Result<BTreeSet<SocketAddr>> {
    let daemon = ServiceDaemon::new()?;
    let result = (|| {
        let events = daemon.browse(SERVICE)?;
        let deadline = std::time::Instant::now() + BROWSE_TIME;
        let mut addresses = BTreeSet::new();
        while let Some(remaining) = deadline.checked_duration_since(std::time::Instant::now()) {
            let Ok(event) = events.recv_timeout(remaining) else {
                break;
            };
            if let ServiceEvent::ServiceResolved(info) = event {
                for ip in info.get_addresses() {
                    if let Some(address) = endpoint(ip, info.get_port()) {
                        addresses.insert(address);
                        if addresses.len() == MAX_ADDRESSES {
                            return Ok(addresses);
                        }
                    }
                }
            }
        }
        Ok(addresses)
    })();
    let _ = daemon.shutdown();
    result.map_err(|error: mdns_sd::Error| Error::other(error.to_string()).into())
}

fn endpoint(ip: &ScopedIp, port: u16) -> Option<SocketAddr> {
    let address = ip.to_ip_addr();
    if port <= HTTPS_OFFSET
        || address.is_unspecified()
        || address.is_multicast()
        || ip.is_loopback()
        || address == IpAddr::V4(Ipv4Addr::BROADCAST)
    {
        return None;
    }
    if let ScopedIp::V6(ip) = ip
        && ip.addr().is_unicast_link_local()
    {
        let scope = ip.scope_id().index;
        return (scope != 0).then(|| SocketAddrV6::new(*ip.addr(), port, 0, scope).into());
    }
    Some(SocketAddr::new(address, port))
}

fn confirmed(address: SocketAddr, info: ServerInfo) -> Option<Host> {
    (info.beam_server == Some(1)
        && info.discovery_only != Some(1)
        && info.https_port == address.port().checked_sub(HTTPS_OFFSET))
    .then_some(Host {
        id: info.uniqueid,
        name: info.hostname,
        address,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn requires_a_beam_streaming_endpoint_on_the_announced_port() {
        let address = "192.168.2.17:49300".parse().unwrap();
        for (fields, expected) in [
            (
                "<BeamServer>1</BeamServer><HttpsPort>49295</HttpsPort>",
                true,
            ),
            ("<HttpsPort>49295</HttpsPort>", false),
            (
                "<BeamServer>1</BeamServer><HttpsPort>47984</HttpsPort>",
                false,
            ),
            (
                "<BeamServer>1</BeamServer><HttpsPort>49295</HttpsPort><BeamDiscoveryOnly>1</BeamDiscoveryOnly>",
                false,
            ),
        ] {
            let xml = format!(
                "<root status_code=\"200\"><hostname>Beam PC</hostname><uniqueid>host-1</uniqueid>{fields}</root>"
            );
            assert_eq!(
                confirmed(address, ServerInfo::from_xml(&xml).unwrap()).is_some(),
                expected
            );
        }
    }
}
