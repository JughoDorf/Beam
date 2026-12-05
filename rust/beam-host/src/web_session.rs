use ring::{
    digest::{Context, Digest, SHA256},
    rand::{SecureRandom, SystemRandom},
};
use std::{
    slice,
    sync::Mutex,
    time::{Duration, Instant},
};
use subtle::ConstantTimeEq;
use zeroize::Zeroizing;

const TOKEN_BYTES: usize = 32;
const COOKIE_BYTES: usize = 2 * TOKEN_BYTES;
const SESSION_LIFETIME: Duration = Duration::from_secs(15 * 24 * 60 * 60);

static ADMIN_SESSION: Mutex<Option<Session>> = Mutex::new(None);

struct Session {
    digest: Digest,
    created: Instant,
}

impl Session {
    fn new(token: &[u8], salt: &[u8], now: Instant) -> Self {
        Self {
            digest: salted_hash(token, salt),
            created: now,
        }
    }

    fn validates(&self, cookie: &[u8], salt: &[u8]) -> bool {
        session_token(cookie).is_some_and(|token| {
            bool::from(
                self.digest
                    .as_ref()
                    .ct_eq(salted_hash(token, salt).as_ref()),
            )
        })
    }
}

fn salted_hash(value: &[u8], salt: &[u8]) -> Digest {
    let mut hash = Context::new(&SHA256);
    hash.update(value);
    hash.update(salt);
    hash.finish()
}

fn encode_hex(
    bytes: impl Iterator<Item = u8>,
    alphabet: &[u8; 16],
    encoded: &mut [u8; COOKIE_BYTES],
) {
    for (byte, pair) in bytes.zip(encoded.chunks_exact_mut(2)) {
        pair[0] = alphabet[usize::from(byte >> 4)];
        pair[1] = alphabet[usize::from(byte & 15)];
    }
}

fn session_token(cookies: &[u8]) -> Option<&[u8]> {
    cookies
        .split(|&byte| byte == b';')
        .find_map(|entry| entry.trim_ascii().strip_prefix(b"auth="))
        .map(<[u8]>::trim_ascii_end)
        .filter(|token| token.len() == COOKIE_BYTES && token.iter().all(u8::is_ascii_hexdigit))
}

fn matches_password(password: &[u8], salt: &[u8], expected: &[u8]) -> bool {
    let mut actual = [0; COOKIE_BYTES];
    // Existing credentials use util::hex(), which reverses bytes and uses uppercase.
    encode_hex(
        salted_hash(password, salt).as_ref().iter().rev().copied(),
        b"0123456789ABCDEF",
        &mut actual,
    );
    bool::from(actual.as_slice().ct_eq(expected))
}

fn validate_and_expire(
    current: &mut Option<Session>,
    cookie: &[u8],
    salt: &[u8],
    now: Instant,
) -> bool {
    if current
        .as_ref()
        .is_some_and(|session| now - session.created > SESSION_LIFETIME)
    {
        *current = None;
    }
    current
        .as_ref()
        .is_some_and(|session| session.validates(cookie, salt))
}

/// The caller provides 64 writable bytes for the cookie and a readable salt.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_web_session_issue(
    salt: *const u8,
    salt_len: usize,
    token: &mut [u8; COOKIE_BYTES],
) -> bool {
    let salt = unsafe { slice::from_raw_parts(salt, salt_len) };
    let mut random = Zeroizing::new([0; TOKEN_BYTES]);
    if SystemRandom::new().fill(&mut *random).is_err() {
        return false;
    }
    encode_hex(random.iter().copied(), b"0123456789abcdef", token);
    let mut current = ADMIN_SESSION.lock().expect("Beam admin session");
    *current = Some(Session::new(token, salt, Instant::now()));
    true
}

/// Both pointer and length pairs describe readable byte buffers.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_web_session_matches(
    cookie: *const u8,
    cookie_len: usize,
    salt: *const u8,
    salt_len: usize,
) -> bool {
    let cookies = unsafe { slice::from_raw_parts(cookie, cookie_len) };
    let salt = unsafe { slice::from_raw_parts(salt, salt_len) };
    let mut current = ADMIN_SESSION.lock().expect("Beam admin session");
    validate_and_expire(&mut current, cookies, salt, Instant::now())
}

#[unsafe(no_mangle)]
extern "C" fn beam_web_session_clear() {
    *ADMIN_SESSION.lock().expect("Beam admin session") = None;
}

/// All pointer and length pairs describe readable byte buffers.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_web_password_matches(
    password: *const u8,
    pass_len: usize,
    salt: *const u8,
    salt_len: usize,
    expected: *const u8,
    expected_len: usize,
) -> bool {
    matches_password(
        unsafe { slice::from_raw_parts(password, pass_len) },
        unsafe { slice::from_raw_parts(salt, salt_len) },
        unsafe { slice::from_raw_parts(expected, expected_len) },
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn verifies_the_existing_salted_password_digest() {
        assert!(matches_password(
            b"hello ",
            b"world",
            b"E9CDEFE2ACF78890EE80537AE3EF84C4FAAB7DDAD7522EA5083E4D93B9274DB9",
        ));
        assert!(!matches_password(b"hello", b"world", &[0; 64]));
    }

    #[test]
    fn accepts_only_the_current_exact_cookie_and_expires_it() {
        let issued = Instant::now();
        let token = "0123".repeat(16);
        let cookie = format!("unrelated=1; auth={token}");
        let fake = format!("xauth={token}");
        let salt = b"salt";
        let mut session = Some(Session::new(token.as_bytes(), salt, issued));
        assert!(validate_and_expire(
            &mut session,
            cookie.as_bytes(),
            salt,
            issued
        ));
        assert!(!validate_and_expire(
            &mut session,
            fake.as_bytes(),
            salt,
            issued
        ));
        assert!(!validate_and_expire(
            &mut session,
            cookie.as_bytes(),
            b"new salt",
            issued
        ));
        session = Some(Session::new(&[b'f'; COOKIE_BYTES], salt, issued));
        assert!(!validate_and_expire(
            &mut session,
            cookie.as_bytes(),
            salt,
            issued
        ));
        assert!(!validate_and_expire(
            &mut session,
            &[0; COOKIE_BYTES],
            salt,
            issued + SESSION_LIFETIME + Duration::from_secs(1),
        ));
        assert!(session.is_none());
    }
}
