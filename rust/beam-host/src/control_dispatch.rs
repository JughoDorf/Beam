use std::{ffi::c_void, slice};
use zeroize::Zeroizing;

use crate::{
    control_cipher::ControlCipher,
    control_v2::{INNER_HEADER, TAG},
};

const ENCRYPTED: u16 = 1;
const INPUT_DATA: u16 = 0x0206;
const MAX_PACKET: usize = u16::MAX as usize + 4;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u8)]
enum Action {
    Ping,
    Start,
    RequestIdr,
    Invalidate,
    LossStats,
    Input,
    LegacyInput,
    LegacyEnvelope,
    ServerCommand,
    Clipboard,
    FileNonce,
    Unknown,
    Malformed,
    ModeMismatch,
    AuthenticationFailed,
    NestedEnvelope,
}

#[derive(Debug)]
struct Message<'a> {
    action: Action,
    wire_type: u16,
    arguments: [i64; 3],
    data: &'a [u8],
}

impl<'a> Message<'a> {
    fn new(action: Action, wire_type: u16) -> Self {
        Self {
            action,
            wire_type,
            arguments: [0; 3],
            data: &[],
        }
    }

    fn data(mut self, data: &'a [u8]) -> Self {
        self.data = data;
        self
    }

    fn args(mut self, arguments: [i64; 3]) -> Self {
        self.arguments = arguments;
        self
    }
}

#[derive(Default)]
struct Decoder {
    plaintext: Zeroizing<Vec<u8>>,
}

fn read_envelope(body: &[u8]) -> Option<(u32, &[u8])> {
    let (&[low, high, a, b, c, d], ciphertext) = body.split_first_chunk::<6>()?;
    let declared = usize::from(u16::from_le_bytes([low, high]));
    if declared != 4 + ciphertext.len() || ciphertext.len() < TAG + INNER_HEADER {
        return None;
    }
    Some((u32::from_le_bytes([a, b, c, d]), ciphertext))
}

fn input_complete(data: &[u8]) -> bool {
    data.split_first_chunk::<4>().is_some_and(|(length, body)| {
        body.len() >= 4 && u32::from_be_bytes(*length) as usize == body.len()
    })
}

fn classify(wire_type: u16, body: &[u8], authenticated: bool) -> Option<Message<'_>> {
    let message = |action| Message::new(action, wire_type);
    Some(match wire_type {
        0x0200 => message(Action::Ping),
        0x0305 | 0x0307 => message(Action::Start),
        0x0302 => message(Action::RequestIdr),
        0x0301 => {
            let (first, rest) = body.split_first_chunk::<8>()?;
            let (last, _) = rest.split_first_chunk::<8>()?;
            message(Action::Invalidate).args([
                i64::from_le_bytes(*first),
                i64::from_le_bytes(*last),
                0,
            ])
        }
        0x0201 => {
            let (&[count, interval, _, last], _) =
                body.as_chunks::<4>().0.split_first_chunk::<4>()?;
            message(Action::LossStats)
                .args([count, interval, last].map(|v| i64::from(i32::from_le_bytes(v))))
        }
        INPUT_DATA if authenticated => {
            if !input_complete(body) {
                return None;
            }
            message(Action::Input).data(body)
        }
        INPUT_DATA => {
            let (length, ciphertext) = body.split_first_chunk::<4>()?;
            if u32::from_be_bytes(*length) as usize != ciphertext.len() || ciphertext.len() < TAG {
                return None;
            }
            message(Action::LegacyInput).data(ciphertext)
        }
        0x3000 => message(Action::ServerCommand).args([i64::from(*body.first()?), 0, 0]),
        0x3001 => message(Action::Clipboard).data(body),
        0x3002 => message(Action::FileNonce).data(body),
        _ => message(Action::Unknown).data(body),
    })
}

fn inner(packet: &[u8]) -> Message<'_> {
    let Some((&[low, high, size_low, size_high], body)) = packet.split_first_chunk::<4>() else {
        return Message::new(Action::Malformed, ENCRYPTED);
    };
    let wire_type = u16::from_le_bytes([low, high]);
    if wire_type == ENCRYPTED {
        return Message::new(Action::NestedEnvelope, wire_type);
    }
    if usize::from(u16::from_le_bytes([size_low, size_high])) != body.len() {
        return Message::new(Action::Malformed, wire_type);
    }
    classify(wire_type, body, true).unwrap_or_else(|| Message::new(Action::Malformed, wire_type))
}

impl Decoder {
    fn packet<'a>(
        &'a mut self,
        cipher: Option<&ControlCipher>,
        requires_encryption: bool,
        packet: &'a [u8],
    ) -> Message<'a> {
        let Some((header, body)) = packet.split_first_chunk::<2>() else {
            return Message::new(Action::Malformed, 0);
        };
        let wire_type = u16::from_le_bytes(*header);
        let error = |action| Message::new(action, wire_type);
        if wire_type != ENCRYPTED {
            if requires_encryption {
                return error(Action::ModeMismatch);
            }
            return classify(wire_type, body, false).unwrap_or_else(|| error(Action::Malformed));
        }
        let Some((sequence, ciphertext)) = read_envelope(body) else {
            return error(Action::Malformed);
        };
        let Some(cipher) = cipher else {
            return error(Action::LegacyEnvelope)
                .args([i64::from(sequence), 0, 0])
                .data(ciphertext);
        };
        if self.plaintext.len() < ciphertext.len() {
            self.plaintext.resize(ciphertext.len(), 0);
        }
        let Some(used) = cipher.open(body, &mut self.plaintext) else {
            return error(Action::AuthenticationFailed);
        };
        inner(&self.plaintext[..used])
    }
}

#[repr(C)]
struct Report {
    action: Action,
    wire_type: u16,
    arguments: [i64; 3],
    data: *const u8,
    length: usize,
}

type Emit = unsafe extern "C" fn(*mut c_void, &Report);

fn report(message: Message<'_>, context: *mut c_void, emit: Emit) {
    let result = Report {
        action: message.action,
        wire_type: message.wire_type,
        arguments: message.arguments,
        data: message.data.as_ptr(),
        length: message.data.len(),
    };
    // The borrowed data is only valid for this synchronous callback.
    unsafe { emit(context, &result) };
}

#[unsafe(no_mangle)]
extern "C" fn beam_control_dispatch_create() -> *mut Decoder {
    Box::into_raw(Box::new(Decoder::default()))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_dispatch_free(decoder: *mut Decoder) {
    drop(unsafe { Box::from_raw(decoder) });
}

/// Each call belongs to one control worker. The callback consumes or copies
/// the report before returning and does not call back into this decoder.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_dispatch_packet(
    decoder: &mut Decoder,
    cipher: *const ControlCipher,
    requires_encryption: bool,
    data: *const u8,
    length: usize,
    context: *mut c_void,
    emit: Emit,
) {
    if data.is_null() || length > MAX_PACKET {
        report(Message::new(Action::Malformed, 0), context, emit);
        return;
    }
    let data = unsafe { slice::from_raw_parts(data, length) };
    report(
        decoder.packet(unsafe { cipher.as_ref() }, requires_encryption, data),
        context,
        emit,
    );
}

/// Receives data authenticated by the older native AES-GCM implementation.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_dispatch_legacy_inner(
    data: *const u8,
    length: usize,
    context: *mut c_void,
    emit: Emit,
) {
    if data.is_null() || length > MAX_PACKET {
        report(Message::new(Action::Malformed, ENCRYPTED), context, emit);
        return;
    }
    report(
        inner(unsafe { slice::from_raw_parts(data, length) }),
        context,
        emit,
    );
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_control_input_complete(data: *const u8, length: usize) -> bool {
    !data.is_null()
        && length <= MAX_PACKET
        && input_complete(unsafe { slice::from_raw_parts(data, length) })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::control_v2::{self, PREFIX};
    use ring::aead::{AES_128_GCM, LessSafeKey, UnboundKey};

    #[test]
    fn reads_reference_ranges_as_little_endian_and_keeps_modes_distinct() {
        let mut decoder = Decoder::default();
        let mut packet = vec![1, 3];
        packet.extend_from_slice(&128_i64.to_le_bytes());
        packet.extend_from_slice(&145_i64.to_le_bytes());
        let decoded = decoder.packet(None, false, &packet);
        assert_eq!(decoded.action, Action::Invalidate);
        assert_eq!(decoded.arguments, [128, 145, 0]);
        assert_eq!(
            decoder.packet(None, true, &packet).action,
            Action::ModeMismatch
        );
        assert_eq!(
            decoder.packet(None, false, &packet[..10]).action,
            Action::Malformed
        );
    }

    #[test]
    fn authenticates_v2_and_decodes_idr_without_using_legacy_cipher() {
        let key = [0x36; 16];
        let receive = ControlCipher::new(&key).unwrap();
        let send = LessSafeKey::new(UnboundKey::new(&AES_128_GCM, &key).unwrap());
        let mut packet = [0; PREFIX + 6];
        packet[PREFIX..].copy_from_slice(&[2, 3, 2, 0, 0, 0]);
        control_v2::seal(&send, 7, b'C', &mut packet).unwrap();
        let mut decoder = Decoder::default();
        assert_eq!(
            decoder.packet(Some(&receive), true, &packet).action,
            Action::RequestIdr
        );
        assert_eq!(
            decoder.packet(None, true, &packet).action,
            Action::LegacyEnvelope
        );
        assert_eq!(
            decoder
                .packet(Some(&receive), true, &packet[..PREFIX])
                .action,
            Action::Malformed
        );
        packet[PREFIX] ^= 1;
        assert_eq!(
            decoder.packet(Some(&receive), true, &packet).action,
            Action::AuthenticationFailed
        );
    }

    #[test]
    fn distinguishes_authenticated_input_and_legacy_ciphertext() {
        let input = [0, 0, 0, 4, 3, 0, 0, 0];
        let mut message = vec![6, 2, 8, 0];
        message.extend_from_slice(&input);
        let decoded = inner(&message);
        assert_eq!(decoded.action, Action::Input);
        assert_eq!(decoded.data, input);
        assert_eq!(inner(&message[..8]).action, Action::Malformed);
        assert_eq!(inner(&[1, 0, 0, 0]).action, Action::NestedEnvelope);

        let encrypted = [4; TAG];
        let mut legacy = vec![6, 2, 0, 0, 0, TAG as u8];
        legacy.extend_from_slice(&encrypted);
        let mut decoder = Decoder::default();
        let decoded = decoder.packet(None, false, &legacy);
        assert_eq!(decoded.action, Action::LegacyInput);
        assert_eq!(decoded.data, encrypted);
    }
}
