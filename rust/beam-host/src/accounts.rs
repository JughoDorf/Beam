use std::{
    fs::File,
    io::{BufReader, Error, ErrorKind},
    num::NonZeroU32,
    path::PathBuf,
    ptr, slice,
    sync::Mutex,
};

use ring::{
    digest::{Context, SHA256},
    pbkdf2::{PBKDF2_HMAC_SHA256, derive},
    rand::{SecureRandom, SystemRandom},
};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use zeroize::Zeroizing;

use crate::{login_attempts, state_file::persist};

const ITERATIONS: i32 = 200_000;
const MIN_PASSWORD: usize = 4;
type Result<T> = std::result::Result<T, Error>;

#[derive(Clone, Deserialize, Serialize)]
#[serde(default)]
struct User {
    name: String,
    salt: String,
    iterations: i32,
    key: String,
    control: bool,
    gamepad: Option<bool>,
    drawing: Option<bool>,
    displays: Vec<String>,
    enabled: bool,
    silent: bool,
    #[serde(skip_serializing_if = "String::is_empty")]
    pairing_revision: String,
}

impl Default for User {
    fn default() -> Self {
        Self {
            name: String::new(),
            salt: String::new(),
            iterations: ITERATIONS,
            key: String::new(),
            control: true,
            gamepad: None,
            drawing: None,
            displays: Vec::new(),
            enabled: true,
            silent: false,
            pairing_revision: String::new(),
        }
    }
}

impl User {
    fn apply_legacy_defaults(&mut self) {
        self.gamepad.get_or_insert(self.control);
        self.drawing.get_or_insert(self.name == "admin");
    }

    fn accepts_pairing(&self, revision: &[u8]) -> bool {
        self.enabled && self.pairing_revision.as_bytes() == revision
    }
}

#[derive(Clone, Copy, Deserialize, Serialize)]
#[serde(default)]
struct Notifications {
    beam: bool,
    moonlight: bool,
    connected: bool,
    disconnected: bool,
}

impl Default for Notifications {
    fn default() -> Self {
        Self {
            beam: true,
            moonlight: true,
            connected: true,
            disconnected: true,
        }
    }
}

#[derive(Clone, Deserialize, Serialize)]
#[serde(default)]
struct Data {
    version: u32,
    secret: String,
    #[serde(deserialize_with = "load_notifications")]
    notify: Notifications,
    moonlight: bool,
    users: Vec<User>,
}

fn load_notifications<'de, D: serde::Deserializer<'de>>(
    input: D,
) -> std::result::Result<Notifications, D::Error> {
    let value = Value::deserialize(input)?;
    if value.is_object() {
        serde_json::from_value(value).map_err(serde::de::Error::custom)
    } else {
        Ok(Notifications::default())
    }
}

impl Default for Data {
    fn default() -> Self {
        Self {
            version: 1,
            secret: String::new(),
            notify: Notifications::default(),
            moonlight: true,
            users: Vec::new(),
        }
    }
}

struct Store {
    path: PathBuf,
    data: Data,
}

static STORE: Mutex<Option<Store>> = Mutex::new(None);

pub(super) fn allows_drawing(name: &str) -> bool {
    if name.is_empty() {
        return false;
    }
    let store = STORE.lock().expect("Beam account storage");
    store
        .as_ref()
        .and_then(|store| store.data.users.iter().find(|user| user.name == name))
        .is_some_and(|user| user.enabled && user.drawing.unwrap_or(false))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_account_accepts_pairing(
    name: *const u8,
    len: usize,
    revision: *const u8,
    revision_len: usize,
) -> bool {
    if name.is_null() || !(1..=64).contains(&len) || revision_len > 32 {
        return false;
    }
    let Ok(name) = std::str::from_utf8(unsafe { std::slice::from_raw_parts(name, len) }) else {
        return false;
    };
    let revision = if revision_len == 0 {
        &[]
    } else if revision.is_null() {
        return false;
    } else {
        unsafe { slice::from_raw_parts(revision, revision_len) }
    };
    let store = STORE.lock().expect("Beam account storage");
    store.as_ref().is_some_and(|store| {
        store
            .data
            .users
            .iter()
            .any(|user| user.name == name && user.accepts_pairing(revision))
    })
}

impl Store {
    fn open(path: PathBuf) -> Result<Self> {
        let mut data: Data = match File::open(&path) {
            Ok(file) => serde_json::from_reader(BufReader::new(file)).map_err(|_| {
                Error::new(
                    ErrorKind::InvalidData,
                    "Повреждён файл учётных записей Beam",
                )
            })?,
            Err(error) if error.kind() == ErrorKind::NotFound => Data::default(),
            Err(error) => return Err(error),
        };
        if data.version != 1 {
            return Err(Error::new(
                ErrorKind::InvalidData,
                "Неподдерживаемая версия файла учётных записей Beam",
            ));
        }
        data.users
            .retain(|user| valid_name(&user.name) && !user.salt.is_empty() && !user.key.is_empty());
        for user in &mut data.users {
            user.apply_legacy_defaults();
        }
        if data.secret.is_empty() {
            data.secret = random_hex::<32>()?;
            persist(&path, &data)?;
        }
        Ok(Self { path, data })
    }

    fn commit(&mut self, next: Data) -> Result<()> {
        persist(&self.path, &next)
            .map_err(|_| Error::other("Не удалось сохранить файл пользователей"))?;
        self.data = next;
        Ok(())
    }

    fn save(
        &mut self,
        mut user: User,
        old_name: &str,
        password: Option<(String, String)>,
    ) -> Result<()> {
        let mut next = self.data.clone();
        let index = if old_name.is_empty() {
            None
        } else {
            Some(
                next.users
                    .iter()
                    .position(|account| account.name == old_name)
                    .ok_or_else(|| Error::other("Пользователь не найден"))?,
            )
        };
        if user.name != old_name && next.users.iter().any(|account| account.name == user.name) {
            return Err(Error::other("Пользователь с таким именем уже есть"));
        }
        user.apply_legacy_defaults();
        let existing = index.map(|index| &next.users[index]);
        user.pairing_revision = if password.is_some()
            || !user.enabled
            || existing.is_some_and(|prior| prior.enabled != user.enabled)
        {
            random_hex::<16>()?
        } else {
            existing
                .map(|prior| prior.pairing_revision.clone())
                .unwrap_or_default()
        };
        if let Some((salt, key)) = password {
            user.salt = salt;
            user.key = key;
            user.iterations = ITERATIONS;
        } else if let Some(existing) = existing {
            user.salt.clone_from(&existing.salt);
            user.key.clone_from(&existing.key);
            user.iterations = existing.iterations;
        } else {
            return Err(Error::other("Задайте пароль"));
        }
        if let Some(index) = index {
            next.users[index] = user;
        } else {
            next.users.push(user);
        }
        self.commit(next)
    }
}

fn valid_name(name: &str) -> bool {
    (1..=64).contains(&name.len()) && name.bytes().all(|byte| byte >= 0x20)
}

fn hex(bytes: &[u8]) -> String {
    const DIGITS: &[u8; 16] = b"0123456789abcdef";
    let mut text = String::with_capacity(bytes.len() * 2);
    for &byte in bytes {
        text.push(DIGITS[(byte >> 4) as usize].into());
        text.push(DIGITS[(byte & 15) as usize].into());
    }
    text
}

pub(crate) fn random_hex<const SIZE: usize>() -> Result<String> {
    let mut bytes = Zeroizing::new([0_u8; SIZE]);
    SystemRandom::new()
        .fill(&mut *bytes)
        .map_err(|_| Error::other("Не удалось получить случайные данные"))?;
    Ok(hex(&bytes[..]))
}

fn derive_key(password: &[u8], salt: &str, iterations: i32) -> Option<String> {
    let count = NonZeroU32::new(u32::try_from(iterations).ok()?)?;
    if salt.is_empty() || salt.len() % 2 != 0 || !salt.bytes().all(|byte| byte.is_ascii_hexdigit())
    {
        return None;
    }
    let salt: Vec<u8> = (0..salt.len())
        .step_by(2)
        .map(|index| u8::from_str_radix(&salt[index..index + 2], 16).expect("validated hex"))
        .collect();
    let mut key = Zeroizing::new([0; 32]);
    derive(PBKDF2_HMAC_SHA256, count, &salt, password, &mut *key);
    Some(hex(&key[..]))
}

#[derive(Deserialize)]
#[serde(tag = "op", rename_all = "snake_case")]
enum Command {
    Load { path: PathBuf },
    Find { name: String },
    List,
    Save { user: User, old_name: String },
    Remove { name: String },
    Derive { salt: String, iterations: i32 },
    Decoy { name: String },
    Attempt { name: String, address: String },
    Succeeded { name: String, address: String },
    Notifications,
    SetNotifications { settings: Notifications },
    Moonlight,
    SetMoonlight { enabled: bool },
}

fn run(command: Command, password: &[u8]) -> Result<Value> {
    match command {
        Command::Load { path } => {
            let mut shared = STORE.lock().expect("Beam account storage");
            *shared = None;
            let store = Store::open(path)?;
            let count = store.data.users.len();
            *shared = Some(store);
            Ok(json!(count))
        }
        Command::Attempt { name, address } => Ok(json!(login_attempts::start(name, address))),
        Command::Succeeded { name, address } => {
            login_attempts::succeeded(&name, &address);
            Ok(Value::Null)
        }
        Command::Derive { salt, iterations } => Ok(json!(derive_key(password, &salt, iterations))),
        Command::Save { user, old_name } => {
            if !valid_name(&user.name) {
                return Err(Error::other(
                    "Имя пользователя должно быть от 1 до 64 символов",
                ));
            }
            let password = if password.is_empty() {
                None
            } else {
                if password.len() < MIN_PASSWORD {
                    return Err(Error::other("Пароль должен быть не короче 4 символов"));
                }
                let salt = random_hex::<16>()?;
                let key = derive_key(password, &salt, ITERATIONS)
                    .ok_or_else(|| Error::other("Не удалось вычислить ключ пароля"))?;
                Some((salt, key))
            };
            with_store(|store| {
                store.save(user, &old_name, password)?;
                Ok(Value::Null)
            })
        }
        command => with_store(|store| match command {
            Command::Find { name } => Ok(json!(
                store.data.users.iter().find(|user| user.name == name)
            )),
            Command::List => Ok(json!(store.data.users)),
            Command::Remove { name } => {
                let mut next = store.data.clone();
                next.users.retain(|user| user.name != name);
                let removed = next.users.len() != store.data.users.len();
                if removed {
                    store.commit(next)?;
                }
                Ok(json!(removed))
            }
            Command::Decoy { name } => {
                let mut hash = Context::new(&SHA256);
                hash.update(store.data.secret.as_bytes());
                hash.update(&[0]);
                hash.update(name.as_bytes());
                Ok(json!(hex(&hash.finish().as_ref()[..16])))
            }
            Command::Notifications => Ok(json!(store.data.notify)),
            Command::Moonlight => Ok(json!(store.data.moonlight)),
            Command::SetNotifications { settings } => {
                let mut next = store.data.clone();
                next.notify = settings;
                store.commit(next)?;
                Ok(Value::Null)
            }
            Command::SetMoonlight { enabled } => {
                let mut next = store.data.clone();
                next.moonlight = enabled;
                store.commit(next)?;
                Ok(Value::Null)
            }
            _ => unreachable!("command handled before locking the store"),
        }),
    }
}

fn with_store(operation: impl FnOnce(&mut Store) -> Result<Value>) -> Result<Value> {
    let mut guard = STORE.lock().expect("Beam account storage");
    let store = guard
        .as_mut()
        .ok_or_else(|| Error::other("Файл учётных записей Beam недоступен"))?;
    operation(store)
}

#[repr(C)]
pub struct Reply {
    data: *mut u8,
    len: usize,
}

// The C++ caller passes borrowed UTF-8 JSON and the password as a separate byte span.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_accounts_call(
    request: *const u8,
    len: usize,
    password: *const u8,
    password_len: usize,
) -> Reply {
    if request.is_null()
        || len == 0
        || len > isize::MAX as usize
        || password_len > isize::MAX as usize
        || (password.is_null() && password_len != 0)
    {
        return Reply {
            data: ptr::null_mut(),
            len: 0,
        };
    }
    let request = unsafe { slice::from_raw_parts(request, len) };
    let password = if password_len == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(password, password_len) }
    };
    let result = serde_json::from_slice(request)
        .map_err(|_| Error::other("Некорректный запрос хранилища учётных записей"))
        .and_then(|command| run(command, password));
    let reply = match result {
        Ok(value) => json!({"value": value}),
        Err(error) => json!({"error": error.to_string()}),
    };
    let bytes = reply.to_string().into_bytes().into_boxed_slice();
    let len = bytes.len();
    Reply {
        data: Box::into_raw(bytes).cast(),
        len,
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_accounts_free(reply: Reply) {
    if !reply.data.is_null() {
        let bytes = unsafe { Box::from_raw(ptr::slice_from_raw_parts_mut(reply.data, reply.len)) };
        let _bytes = Zeroizing::new(bytes);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    #[test]
    fn retains_legacy_grants_and_derives_the_existing_wire_key() {
        let mut admin: User = serde_json::from_str(r#"{"name":"admin","control":true}"#).unwrap();
        let mut viewer: User =
            serde_json::from_str(r#"{"name":"viewer","control":false}"#).unwrap();
        admin.apply_legacy_defaults();
        viewer.apply_legacy_defaults();
        assert_eq!((admin.gamepad, admin.drawing), (Some(true), Some(true)));
        assert_eq!((viewer.gamepad, viewer.drawing), (Some(false), Some(false)));
        assert_eq!(
            derive_key(b"password", "73616c74", 1).as_deref(),
            Some("120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b")
        );
    }

    #[test]
    fn account_updates_invalidate_only_when_devices_must_sign_in_again() -> Result<()> {
        let directory = std::env::temp_dir().join(format!("beam-revision-{}", random_hex::<8>()?));
        fs::create_dir(&directory)?;
        let path = directory.join("beam_users.json");
        let result = (|| {
            let account = User {
                name: "viewer".into(),
                salt: "legacy-salt".into(),
                key: "legacy-key".into(),
                ..User::default()
            };
            let mut store = Store {
                path: path.clone(),
                data: Data {
                    users: vec![account.clone()],
                    ..Data::default()
                },
            };
            assert!(store.data.users[0].accepts_pairing(b""));
            store.save(account.clone(), "viewer", None)?;
            assert!(store.data.users[0].accepts_pairing(b""));
            store.save(
                account.clone(),
                "viewer",
                Some(("new-salt".into(), "new-key".into())),
            )?;
            let revision = store.data.users[0].pairing_revision.clone();
            assert_ne!(revision, "");
            assert!(store.data.users[0].accepts_pairing(revision.as_bytes()));
            let reopened = Store::open(path.clone())?;
            assert!(!reopened.data.users[0].accepts_pairing(b""));
            assert!(reopened.data.users[0].accepts_pairing(revision.as_bytes()));
            store.save(
                User {
                    enabled: false,
                    ..account.clone()
                },
                "viewer",
                None,
            )?;
            store.save(account, "viewer", None)?;
            assert!(!store.data.users[0].accepts_pairing(revision.as_bytes()));
            assert_eq!(store.data.users[0].salt, "new-salt");
            Ok(())
        })();
        let _ = fs::remove_file(path);
        let _ = fs::remove_dir(directory);
        result
    }

    #[test]
    fn a_failed_replace_keeps_the_previous_in_memory_value() {
        let directory =
            std::env::temp_dir().join(format!("beam-accounts-{}", random_hex::<8>().unwrap()));
        let destination = directory.join("beam_users.json");
        fs::create_dir_all(&destination).unwrap();
        let mut store = Store {
            path: destination.clone(),
            data: Data::default(),
        };
        let mut modified = store.data.clone();
        modified.moonlight = false;
        let result = store.commit(modified);
        let entries = fs::read_dir(&directory).unwrap().count();
        fs::remove_dir(destination).unwrap();
        fs::remove_dir(directory).unwrap();
        assert!(result.is_err());
        assert!(store.data.moonlight);
        assert_eq!(entries, 1);
    }
}
