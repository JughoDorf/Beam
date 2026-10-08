// Copy to easytier/examples/beam_udp_buffer.rs in the patched Windows source.
// cargo +1.95.0 run --release -p easytier --example beam_udp_buffer
use easytier::tunnel::common::{bind, BindDev};
use std::{net::UdpSocket, time::Duration};

#[tokio::main(flavor = "current_thread")]
async fn main() {
    let receiver = bind::<tokio::net::UdpSocket>()
        .addr("127.0.0.1:0".parse().unwrap()).dev(BindDev::Disabled).call().unwrap();
    let buffer = socket2::SockRef::from(&receiver).recv_buffer_size().unwrap();
    assert!(buffer >= 512 * 1024, "The actual EasyTier UDP bind must enlarge SO_RCVBUF");
    let destination = receiver.local_addr().unwrap();
    // Deliberately pause the reader while a complete burst arrives. This tests
    // kernel buffering, not the video renderer, bandwidth, or WAN quality.
    std::thread::spawn(move || {
        let sender = UdpSocket::bind("127.0.0.1:0").unwrap();
        for index in 0u16..256 {
            let mut packet = [0u8; 1200];
            packet[..2].copy_from_slice(&index.to_le_bytes());
            assert_eq!(sender.send_to(&packet, destination).unwrap(), packet.len());
        }
    }).join().unwrap();
    let mut packet = [0u8; 1400];
    for index in 0u16..256 {
        let received = tokio::time::timeout(Duration::from_secs(2), receiver.recv_from(&mut packet))
            .await.expect("burst packet lost").unwrap();
        assert_eq!(received.0, 1200);
        assert_eq!(u16::from_le_bytes([packet[0], packet[1]]), index);
    }
    println!("PASS: actual EasyTier UDP bind, SO_RCVBUF={buffer}, 256/256 packets received");
}
