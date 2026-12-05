use aes::{
    Aes128,
    cipher::{BlockCipherDecrypt, BlockCipherEncrypt, KeyInit},
};
use ring::{
    digest::{Context, Digest, SHA256},
    rand::{SecureRandom, SystemRandom},
};
use std::{ptr, slice};
use subtle::ConstantTimeEq;
use zeroize::Zeroizing;

const BLOCK: usize = 16;
const HASH: usize = 32;
const MAX_SIGNATURE: usize = 8192;

enum Exchange {
    AwaitChallenge(Aes128),
    AwaitResponse {
        cipher: Aes128,
        secret: Zeroizing<[u8; BLOCK]>,
        challenge: Zeroizing<[u8; BLOCK]>,
    },
    AwaitProof {
        challenge: Zeroizing<[u8; BLOCK]>,
        hash: Zeroizing<[u8; HASH]>,
    },
    Finished,
}

fn hash(parts: &[&[u8]]) -> Digest {
    let mut hash = Context::new(&SHA256);
    for part in parts {
        hash.update(part);
    }
    hash.finish()
}

impl Exchange {
    fn new(salt: &[u8; BLOCK], pin: &[u8]) -> Self {
        let digest = hash(&[salt, pin]);
        let mut key = Zeroizing::new([0; BLOCK]);
        key.copy_from_slice(&digest.as_ref()[..BLOCK]);
        Self::AwaitChallenge(Aes128::new((&*key).into()))
    }

    fn challenge(
        &mut self,
        encrypted: &[u8; BLOCK],
        certificate_signature: &[u8],
        secret: Zeroizing<[u8; BLOCK]>,
        challenge: Zeroizing<[u8; BLOCK]>,
    ) -> Option<[u8; HASH + BLOCK]> {
        let Self::AwaitChallenge(cipher) = std::mem::replace(self, Self::Finished) else {
            return None;
        };
        let mut client_challenge = Zeroizing::new(*encrypted);
        cipher.decrypt_block((&mut *client_challenge).into());
        let digest = hash(&[&*client_challenge, certificate_signature, &*secret]);
        let mut response = [0; HASH + BLOCK];
        response[..HASH].copy_from_slice(digest.as_ref());
        response[HASH..].copy_from_slice(&*challenge);
        for block in response.as_chunks_mut::<BLOCK>().0 {
            cipher.encrypt_block(block.into());
        }
        *self = Self::AwaitResponse {
            cipher,
            secret,
            challenge,
        };
        Some(response)
    }

    fn response(&mut self, encrypted: &[u8; HASH]) -> Option<Zeroizing<[u8; BLOCK]>> {
        let Self::AwaitResponse {
            cipher,
            secret,
            challenge,
        } = std::mem::replace(self, Self::Finished)
        else {
            return None;
        };
        let mut hash = Zeroizing::new(*encrypted);
        for block in hash.as_chunks_mut::<BLOCK>().0 {
            cipher.decrypt_block(block.into());
        }
        *self = Self::AwaitProof { challenge, hash };
        Some(secret)
    }

    fn verify(&mut self, secret: &[u8; BLOCK], certificate_signature: &[u8]) -> bool {
        let Self::AwaitProof {
            challenge,
            hash: proof,
        } = std::mem::replace(self, Self::Finished)
        else {
            return false;
        };
        let expected = hash(&[&*challenge, certificate_signature, secret]);
        bool::from(proof.as_slice().ct_eq(expected.as_ref()))
    }
}

// The caller owns the buffers and serializes access to the exchange handle.
// Each pointer must cover the exact length given, or the fixed array size in
// the signature. Rust never retains a pointer to caller memory.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pairing_create(
    salt: *const [u8; BLOCK],
    pin: *const u8,
    length: usize,
) -> *mut Exchange {
    if salt.is_null() || pin.is_null() || length > MAX_SIGNATURE {
        return ptr::null_mut();
    }
    Box::into_raw(Box::new(Exchange::new(unsafe { &*salt }, unsafe {
        slice::from_raw_parts(pin, length)
    })))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pairing_free(exchange: *mut Exchange) {
    if !exchange.is_null() {
        drop(unsafe { Box::from_raw(exchange) });
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pairing_challenge(
    exchange: Option<&mut Exchange>,
    encrypted: *const [u8; BLOCK],
    signature: *const u8,
    length: usize,
    output: *mut [u8; HASH + BLOCK],
) -> bool {
    let Some(exchange) = exchange else {
        return false;
    };
    if encrypted.is_null()
        || output.is_null()
        || signature.is_null()
        || !(1..=MAX_SIGNATURE).contains(&length)
    {
        return false;
    }
    let rng = SystemRandom::new();
    let mut secret = Zeroizing::new([0; BLOCK]);
    let mut challenge = Zeroizing::new([0; BLOCK]);
    if rng
        .fill(&mut *secret)
        .and_then(|_| rng.fill(&mut *challenge))
        .is_err()
    {
        return false;
    }
    let certificate_signature = unsafe { slice::from_raw_parts(signature, length) };
    let Some(response) = exchange.challenge(
        unsafe { &*encrypted },
        certificate_signature,
        secret,
        challenge,
    ) else {
        return false;
    };
    unsafe { output.write(response) };
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pairing_response(
    exchange: Option<&mut Exchange>,
    encrypted: *const [u8; HASH],
    output: *mut [u8; BLOCK],
) -> bool {
    let Some(exchange) = exchange else {
        return false;
    };
    if encrypted.is_null() || output.is_null() {
        return false;
    }
    let Some(secret) = exchange.response(unsafe { &*encrypted }) else {
        return false;
    };
    unsafe { ptr::copy_nonoverlapping(secret.as_ptr(), output.cast(), BLOCK) };
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_pairing_verify(
    exchange: Option<&mut Exchange>,
    secret: *const [u8; BLOCK],
    signature: *const u8,
    length: usize,
) -> bool {
    let Some(exchange) = exchange else {
        return false;
    };
    if secret.is_null() || signature.is_null() || !(1..=MAX_SIGNATURE).contains(&length) {
        return false;
    }
    exchange.verify(unsafe { &*secret }, unsafe {
        slice::from_raw_parts(signature, length)
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn completes_the_pairing_transcript_and_consumes_the_proof() {
        let salt = [1; BLOCK];
        let pin = b"1234";
        let mut server = Exchange::new(&salt, pin);
        let key = hash(&[&salt, pin]);
        let client = Aes128::new(key.as_ref()[..BLOCK].try_into().unwrap());
        let mut client_challenge = [3; BLOCK];
        client.encrypt_block((&mut client_challenge).into());
        let mut response = server
            .challenge(
                &client_challenge,
                b"server cert",
                Zeroizing::new([5; BLOCK]),
                Zeroizing::new([6; BLOCK]),
            )
            .unwrap();
        for block in response.as_chunks_mut::<BLOCK>().0 {
            client.decrypt_block(block.into());
        }
        assert_eq!(
            &response[..HASH],
            hash(&[&[3; BLOCK], b"server cert", &[5; BLOCK]]).as_ref()
        );
        assert_eq!(&response[HASH..], &[6; BLOCK]);
        let mut proof: [u8; HASH] = hash(&[&[6; BLOCK], b"client cert", &[8; BLOCK]])
            .as_ref()
            .try_into()
            .unwrap();
        for block in proof.as_chunks_mut::<BLOCK>().0 {
            client.encrypt_block(block.into());
        }
        assert_eq!(*server.response(&proof).unwrap(), [5; BLOCK]);
        assert!(server.verify(&[8; BLOCK], b"client cert"));
        assert!(!server.verify(&[8; BLOCK], b"client cert"));
    }

    #[test]
    fn rejects_a_response_before_the_challenge_and_an_incorrect_proof() {
        let mut server = Exchange::new(&[0; BLOCK], b"1234");
        assert!(server.response(&[0; HASH]).is_none());
        assert!(
            server
                .challenge(
                    &[0; BLOCK],
                    b"cert",
                    Zeroizing::new([0; BLOCK]),
                    Zeroizing::new([0; BLOCK])
                )
                .is_none()
        );
        let mut server = Exchange::AwaitProof {
            challenge: Zeroizing::new([0; BLOCK]),
            hash: Zeroizing::new([0; HASH]),
        };
        assert!(!server.verify(&[0; BLOCK], b"client cert"));
    }
}
