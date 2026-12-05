use std::{
    io,
    net::{Ipv4Addr, UdpSocket},
};

pub fn parse_mac(s: &str) -> Option<[u8; 6]> {
    let mut bytes = s.split(':');
    let mut mac = [0; 6];
    for byte in &mut mac {
        let component = bytes.next().filter(|component| component.len() == 2)?;
        *byte = u8::from_str_radix(component, 16).ok()?;
    }
    (bytes.next().is_none() && mac != [0; 6] && mac[0] & 1 == 0).then_some(mac)
}

pub fn wake(mac: [u8; 6]) -> io::Result<()> {
    let mut packet = [0xff; 102];
    for copy in packet[6..].chunks_exact_mut(6) {
        copy.copy_from_slice(&mac);
    }
    let socket = UdpSocket::bind((Ipv4Addr::UNSPECIFIED, 0))?;
    socket.set_broadcast(true)?;
    socket.send_to(&packet, (Ipv4Addr::BROADCAST, 9))?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::parse_mac;

    #[test]
    fn wake_address_rejects_discovery_placeholders_and_multicast() {
        assert_eq!(
            parse_mac("02:11:22:33:44:55"),
            Some([2, 17, 34, 51, 68, 85])
        );
        for address in [
            "00:00:00:00:00:00",
            "01:11:22:33:44:55",
            "02:1:22:33:44:55",
            "02:11:22:33:44:55:66",
        ] {
            assert!(parse_mac(address).is_none());
        }
    }
}
