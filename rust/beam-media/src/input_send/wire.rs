use crate::socket::{OwnedSocket};
use aes::Aes128Enc;
use cbc::cipher::{BlockModeEncrypt, InnerIvInit, KeyInit, block_padding::Pkcs7};
use openssl::{cipher::Cipher, cipher_ctx::CipherCtx};
use std::{
    time::{Duration, Instant},
};
use crate::socket::{
    AF_INET, AF_INET6, SOCKADDR_IN, SOCKADDR_IN6, SOCKADDR_STORAGE, WSAEINVAL,
};
use zeroize::Zeroizing;

use super::{FIXED_PACKET_SIZE, INVALID, Packet};
use crate::{Connection, rtsp_tcp, transport};

const LEGACY_PORT: u16 = 35043;
const LEGACY_TIMEOUT: Duration = Duration::from_secs(10);
const BLOCK_SIZE: usize = 16;
const LENGTH_PREFIX: usize = 4;
const ENCRYPTED_BUFFER: usize = LENGTH_PREFIX + FIXED_PACKET_SIZE + 2 * BLOCK_SIZE;

unsafe extern "C" {
    static mut RemoteAddr: SOCKADDR_STORAGE;
    static mut AddrLen: i32;
    fn sendInputPacketOnControlStream(
        data: *mut u8,
        length: i32,
        channel: u8,
        flags: u32,
        more: bool,
    ) -> i32;
    fn flushInputOnControlStream();
}

enum LegacyCipher {
    Cbc(Aes128Enc),
    Gcm(CipherCtx),
}

struct Legacy {
    cipher: LegacyCipher,
    iv: Zeroizing<[u8; BLOCK_SIZE]>,
    socket: Option<OwnedSocket>,
}

impl Legacy {
    fn new(major: i32, key: &[u8; BLOCK_SIZE], iv: [u8; BLOCK_SIZE]) -> Result<Self, i32> {
        let cipher = if major >= 7 {
            let mut context = CipherCtx::new().map_err(|_| INVALID)?;
            context
                .encrypt_init(Some(Cipher::aes_128_gcm()), None, None)
                .map_err(|_| INVALID)?;
            // Older generations of GameStream use a 16-byte GCM IV.
            context.set_iv_length(BLOCK_SIZE).map_err(|_| INVALID)?;
            context
                .encrypt_init(None, Some(key), Some(&iv))
                .map_err(|_| INVALID)?;
            LegacyCipher::Gcm(context)
        } else {
            LegacyCipher::Cbc(Aes128Enc::new(key.into()))
        };
        let socket = if major < 5 {
            Some(open_legacy_socket()?)
        } else {
            None
        };
        Ok(Self {
            cipher,
            iv: Zeroizing::new(iv),
            socket,
        })
    }

    fn encrypt<'a>(
        &mut self,
        plain: &[u8],
        output: &'a mut [u8; ENCRYPTED_BUFFER],
    ) -> Result<&'a mut [u8], i32> {
        let (prefix, payload) = output.split_at_mut(LENGTH_PREFIX);
        let count = match &mut self.cipher {
            LegacyCipher::Cbc(cipher) => {
                payload[..plain.len()].copy_from_slice(plain);
                let content = cbc::Encryptor::inner_iv_init(&*cipher, (&*self.iv).into())
                    .encrypt_padded::<Pkcs7>(payload, plain.len())
                    .map_err(|_| INVALID)?;
                // CBC chaining continues across the individually padded messages.
                self.iv
                    .copy_from_slice(&content[content.len() - BLOCK_SIZE..]);
                content.len()
            }
            LegacyCipher::Gcm(context) => {
                let (tag, ciphertext) = payload.split_at_mut(BLOCK_SIZE);
                context
                    .encrypt_init(None, None, Some(&*self.iv))
                    .map_err(|_| INVALID)?;
                let written = context
                    .cipher_update(plain, Some(ciphertext))
                    .map_err(|_| INVALID)?;
                let final_bytes = context
                    .cipher_final(&mut ciphertext[written..])
                    .map_err(|_| INVALID)?;
                context.tag(tag).map_err(|_| INVALID)?;
                let len = written + final_bytes;
                if len >= BLOCK_SIZE {
                    self.iv.copy_from_slice(&ciphertext[len - BLOCK_SIZE..len]);
                }
                BLOCK_SIZE + len
            }
        };
        prefix.copy_from_slice(&(count as u32).to_be_bytes());
        Ok(&mut output[..LENGTH_PREFIX + count])
    }
}

fn open_legacy_socket() -> Result<OwnedSocket, i32> {
    // The transport owns and initializes these native addresses before input
    // starts. Copy the peer so this port change cannot affect another stream.
    let (mut address, length) = unsafe { (RemoteAddr, AddrLen) };
    match (address.ss_family, length as usize) {
        (AF_INET, size) if size == size_of::<SOCKADDR_IN>() => unsafe {
            (*(&raw mut address).cast::<SOCKADDR_IN>()).sin_port = LEGACY_PORT.to_be();
        },
        (AF_INET6, size) if size == size_of::<SOCKADDR_IN6>() => unsafe {
            (*(&raw mut address).cast::<SOCKADDR_IN6>()).sin6_port = LEGACY_PORT.to_be();
        },
        _ => return Err(WSAEINVAL),
    }
    rtsp_tcp::connect_once(
        &address,
        length,
        Instant::now() + LEGACY_TIMEOUT,
        transport::beam_connection_interrupted,
    )
}

pub(super) struct Sender {
    legacy: Option<Legacy>,
    desktop: bool,
    gamepad: bool,
}

impl Sender {
    pub(super) fn new(version: (i32, i32, i32), request: &Connection) -> Result<Self, i32> {
        let legacy = if version >= (7, 1, 431) {
            // The control stream already encrypts this generation of input.
            None
        } else {
            // Connection holds borrowed pointers to the two 16-byte launch values.
            let (key, iv) = unsafe {
                (
                    &*request.key.cast::<[u8; BLOCK_SIZE]>(),
                    *request.iv.cast::<[u8; BLOCK_SIZE]>(),
                )
            };
            Some(Legacy::new(version.0, key, iv)?)
        };
        Ok(Self {
            legacy,
            desktop: request.desktop_control != 0,
            gamepad: request.gamepad != 0,
        })
    }

    pub(super) fn desktop(&self) -> bool {
        self.desktop
    }

    pub(super) fn send(&mut self, packet: &mut Packet, more: bool) -> bool {
        let allowed = packet.haptics()
            || if packet.gamepad() {
                self.gamepad
            } else {
                self.desktop
            };
        if !allowed {
            if !more {
                // An input batch can end with an event disabled for this role.
                unsafe { flushInputOnControlStream() };
            }
            return true;
        }
        if (self.legacy.is_none()
            || self
                .legacy
                .as_ref()
                .is_some_and(|legacy| legacy.socket.is_none()))
            && !super::wait_for_control_window()
        {
            return false;
        }
        if let Err(error) = self.write(packet, more) {
            transport::beam_transport_terminated(error);
            return false;
        }
        true
    }

    fn write(&mut self, packet: &mut Packet, more: bool) -> Result<(), i32> {
        let plain = &mut packet.bytes[..usize::from(packet.len)];
        let mut encrypted = [0; ENCRYPTED_BUFFER];
        let content = if let Some(legacy) = &mut self.legacy {
            let content = legacy.encrypt(plain, &mut encrypted)?;
            if let Some(socket) = &legacy.socket {
                return rtsp_tcp::write_message(
                    socket,
                    content,
                    LEGACY_TIMEOUT,
                    transport::beam_connection_interrupted,
                );
            }
            content
        } else {
            plain
        };
        let result = unsafe {
            sendInputPacketOnControlStream(
                content.as_mut_ptr(),
                content.len() as i32,
                packet.channel,
                packet.flags,
                more,
            )
        };
        if result < 0 { Err(result) } else { Ok(()) }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use openssl::symm::{Cipher, encrypt, encrypt_aead};

    #[test]
    fn cbc_pads_each_message_and_chains_ciphertext() {
        let key = [0x39; BLOCK_SIZE];
        let iv = [0x57; BLOCK_SIZE];
        let mut legacy = Legacy::new(5, &key, iv).unwrap();
        let mut previous = iv;
        for content in [b"legacy button".as_slice(), b"legacy release"] {
            let expected = encrypt(Cipher::aes_128_cbc(), &key, Some(&previous), content).unwrap();
            previous.copy_from_slice(&expected[expected.len() - BLOCK_SIZE..]);
            let mut output = [0; ENCRYPTED_BUFFER];
            let actual = legacy.encrypt(content, &mut output).unwrap();
            assert_eq!(&actual[..4], &(expected.len() as u32).to_be_bytes());
            assert_eq!(&actual[4..], &expected);
        }
    }

    #[test]
    fn legacy_gcm_preserves_tag_order_and_uses_the_protocol_iv() {
        let key = [0x14; BLOCK_SIZE];
        let iv = [0x31; BLOCK_SIZE];
        let mut legacy = Legacy::new(7, &key, iv).unwrap();
        let mut previous = iv;
        for plain in [b"short".as_slice(), b"controller state with axes", b"next"] {
            let mut tag = [0; BLOCK_SIZE];
            let expected = encrypt_aead(
                Cipher::aes_128_gcm(),
                &key,
                Some(&previous),
                &[],
                plain,
                &mut tag,
            )
            .unwrap();
            if expected.len() >= BLOCK_SIZE {
                previous.copy_from_slice(&expected[expected.len() - BLOCK_SIZE..]);
            }
            let mut output = [0; ENCRYPTED_BUFFER];
            let actual = legacy.encrypt(plain, &mut output).unwrap();
            assert_eq!(
                &actual[..4],
                &((expected.len() + BLOCK_SIZE) as u32).to_be_bytes()
            );
            assert_eq!(&actual[4..20], &tag);
            assert_eq!(&actual[20..], &expected);
        }
    }

    #[test]
    fn controller_permission_checks_do_not_confuse_scroll_or_rumble_setup() {
        use super::super::{CONTROLLER, HAPTICS, RELIABLE};
        let scroll = Packet::with_header(10, 14, 3, RELIABLE);
        let controller = Packet::with_header(CONTROLLER, 34, 16, RELIABLE);
        let haptics = Packet::with_header(HAPTICS, 10, 0, RELIABLE);
        assert!(!scroll.gamepad() && !scroll.haptics());
        assert!(controller.gamepad() && !controller.haptics());
        assert!(!haptics.gamepad() && haptics.haptics());
    }
}
