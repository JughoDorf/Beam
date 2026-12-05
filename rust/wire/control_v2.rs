use ring::aead::{Aad, LessSafeKey, Nonce};

pub const HEADER: usize = 8;
pub const TAG: usize = 16;
pub const INNER_HEADER: usize = 4;
pub const PREFIX: usize = HEADER + TAG;

fn nonce(sequence: u32, sender: u8) -> Nonce {
    let mut bytes = [0; 12];
    bytes[..4].copy_from_slice(&sequence.to_le_bytes());
    bytes[10..].copy_from_slice(&[sender, b'C']);
    Nonce::assume_unique_for_key(bytes)
}

// The caller places the plaintext after the reserved prefix.
pub fn seal(key: &LessSafeKey, sequence: u32, sender: u8, packet: &mut [u8]) -> Option<()> {
    let (prefix, plaintext) = packet.split_at_mut_checked(PREFIX)?;
    if plaintext.len() < INNER_HEADER {
        return None;
    }
    let length = u16::try_from(plaintext.len().checked_add(4 + TAG)?).ok()?;
    prefix[..2].copy_from_slice(&1_u16.to_le_bytes());
    prefix[2..4].copy_from_slice(&length.to_le_bytes());
    prefix[4..8].copy_from_slice(&sequence.to_le_bytes());
    let tag = key
        .seal_in_place_separate_tag(nonce(sequence, sender), Aad::empty(), plaintext)
        .ok()?;
    prefix[HEADER..].copy_from_slice(tag.as_ref());
    Some(())
}

// ENet dispatch consumes the two-byte outer header before reaching this parser.
pub fn open_after_type(
    key: &LessSafeKey,
    sender: u8,
    packet: &[u8],
    output: &mut [u8],
) -> Option<usize> {
    let (&[low, high, a, b, c, d], encrypted) = packet.split_first_chunk::<6>()?;
    let length = usize::from(u16::from_le_bytes([low, high]));
    if length != 4 + encrypted.len() || encrypted.len() < TAG + INNER_HEADER {
        return None;
    }
    let (tag, ciphertext) = encrypted.split_at(TAG);
    let buffer = output.get_mut(..encrypted.len())?;
    buffer[..ciphertext.len()].copy_from_slice(ciphertext);
    buffer[ciphertext.len()..].copy_from_slice(tag);
    key.open_in_place(
        nonce(u32::from_le_bytes([a, b, c, d]), sender),
        Aad::empty(),
        buffer,
    )
    .ok()
    .map(|bytes| bytes.len())
}
