use ring::digest::{Context, SHA256};

pub const DIGITS: usize = 9;

#[repr(C)]
pub struct Identity {
    pub network: [u8; 37],
    pub secret: [u8; 64],
    pub subnet: [u8; 4],
}

pub fn canonical(bytes: &[u8]) -> Option<[u8; DIGITS]> {
    let digits: [u8; DIGITS] = bytes.try_into().ok()?;
    (digits[0] != b'0' && digits.iter().all(u8::is_ascii_digit)).then_some(digits)
}

pub fn derive(digits: &[u8; DIGITS]) -> Identity {
    let hash = |prefix| {
        let mut hash = Context::new(&SHA256);
        hash.update(prefix);
        hash.update(digits);
        hash.finish()
    };
    let name = hash(b"beam-id-network-v1:".as_slice());
    let key = hash(b"beam-id-secret-v1:".as_slice());
    let name = name.as_ref();
    let mut identity = Identity {
        network: [0; 37],
        secret: [0; 64],
        subnet: [10, 160 + name[16] % 80, name[17], 0],
    };
    identity.network[..5].copy_from_slice(b"beam-");
    encode_hex(&name[..16], &mut identity.network[5..]);
    encode_hex(key.as_ref(), &mut identity.secret);
    identity
}

fn encode_hex(bytes: &[u8], output: &mut [u8]) {
    const HEX: &[u8; 16] = b"0123456789abcdef";
    for (byte, pair) in bytes.iter().zip(output.chunks_exact_mut(2)) {
        pair[0] = HEX[usize::from(byte >> 4)];
        pair[1] = HEX[usize::from(byte & 15)];
    }
}
