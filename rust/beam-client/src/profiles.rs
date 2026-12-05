use std::{
    collections::{BTreeMap, HashMap},
    fs::File,
    io::{Error, ErrorKind, Read},
    path::Path,
};

use beam_protocol::{DEFAULT_HTTP_PORT, Result, valid_client_id};
use zeroize::Zeroizing;

const MAX_PROFILE_BYTES: u64 = 32 * 1024 * 1024;
const MAX_HOSTS: u32 = 4096;
const ROUTE_KEYS: [(&str, &str); 4] = [
    ("localaddress", "localport"),
    ("remoteaddress", "remoteport"),
    ("ipv6address", "ipv6port"),
    ("manualaddress", "manualport"),
];

#[derive(Clone)]
pub struct Profile {
    pub id: String,
    pub name: String,
    pub routes: Vec<(String, u16)>,
    pub server_pin: Option<Zeroizing<String>>,
    pub beam_id: Option<String>,
    #[cfg(windows)]
    pub beam_invitation: Option<crate::invitation::Invitation>,
}

pub struct SavedConnection {
    pub host: Profile,
    pub client_id: Zeroizing<String>,
    pub client_cert: Zeroizing<String>,
    pub client_key: Zeroizing<String>,
}

pub(crate) trait Settings {
    fn value(&self, key: &str) -> Result<Option<Zeroizing<String>>>;
}

pub fn list(ini: Option<&Path>) -> Result<Vec<Profile>> {
    with_settings(ini, read_hosts)
}

pub fn load(ini: Option<&Path>, selector: &str) -> Result<SavedConnection> {
    with_settings(ini, |settings| {
        let mut hosts = read_hosts(settings)?;
        let index = match hosts.iter().position(|host| host.id == selector) {
            Some(index) => index,
            None => {
                let mut matches = hosts
                    .iter()
                    .enumerate()
                    .filter(|(_, host)| host.name == selector);
                let (index, _) = matches
                    .next()
                    .ok_or_else(|| Error::new(ErrorKind::NotFound, "Сохранённый хост не найден"))?;
                if matches.next().is_some() {
                    return Err(Error::new(
                        ErrorKind::InvalidInput,
                        "Несколько хостов с этим именем. Укажите ID из profiles",
                    )
                    .into());
                }
                index
            }
        };
        let host = hosts.swap_remove(index);
        if host.server_pin.is_none() {
            return Err(Error::new(
                ErrorKind::PermissionDenied,
                "У хоста нет сохранённого сертификата. Сначала выполните сопряжение",
            )
            .into());
        }
        let client_id = settings
            .value("uniqueid")?
            .filter(|id| valid_client_id(id))
            .ok_or_else(|| {
                Error::new(
                    ErrorKind::InvalidData,
                    "В профиле отсутствует действительный ID устройства",
                )
            })?;
        let client_cert = settings
            .value("certificate")?
            .and_then(pem)
            .ok_or_else(|| {
                Error::new(
                    ErrorKind::InvalidData,
                    "В профиле отсутствует сертификат устройства",
                )
            })?;
        let client_key = settings.value("key")?.and_then(pem).ok_or_else(|| {
            Error::new(
                ErrorKind::InvalidData,
                "В профиле отсутствует закрытый ключ устройства",
            )
        })?;
        Ok(SavedConnection {
            host,
            client_id,
            client_cert,
            client_key,
        })
    })
}

pub(crate) fn with_settings<T>(
    ini: Option<&Path>,
    read: impl FnOnce(&dyn Settings) -> Result<T>,
) -> Result<T> {
    if let Some(path) = ini {
        let mut content = Zeroizing::new(String::new());
        File::open(path)?
            .take(MAX_PROFILE_BYTES + 1)
            .read_to_string(&mut content)?;
        if content.len() as u64 > MAX_PROFILE_BYTES {
            return Err(
                Error::new(ErrorKind::InvalidData, "Файл профиля Beam слишком большой").into(),
            );
        }
        return read(&IniSettings::new(&content));
    }
    #[cfg(windows)]
    {
        let key = windows_registry::CURRENT_USER
            .options()
            .read()
            .open(r"Software\Beam\Beam")?;
        read(&RegistrySettings(key))
    }
    #[cfg(not(windows))]
    Err(Error::new(ErrorKind::Unsupported, "Укажите файл Beam.ini через --ini").into())
}

#[cfg(all(windows, feature = "viewer"))]
pub(crate) fn portable_ini() -> Option<std::path::PathBuf> {
    std::env::current_exe()
        .ok()
        .map(|exe| exe.with_file_name("Beam").join("Beam.ini"))
        .filter(|path| path.is_file())
}

fn read_hosts(settings: &dyn Settings) -> Result<Vec<Profile>> {
    let backup_count = number(settings, r"hostsbackup\size")?;
    let (group, count) = if backup_count != 0 {
        ("hostsbackup", backup_count)
    } else {
        ("hosts", number(settings, r"hosts\size")?)
    };
    if count > MAX_HOSTS {
        return Err(Error::new(
            ErrorKind::InvalidData,
            "Некорректный размер списка хостов Beam",
        )
        .into());
    }

    let mut hosts = BTreeMap::new();
    for index in 1..=count {
        let path = format!(r"{group}\{index}");
        let read = |field| settings.value(&format!(r"{path}\{field}"));
        let Some(id) = read("uuid")?.filter(|id| !id.is_empty()) else {
            continue;
        };
        let name = read("hostname")?.map_or_else(|| id.to_string(), |name| name.to_string());
        let mut routes = Vec::with_capacity(ROUTE_KEYS.len());
        for (address_key, port_key) in ROUTE_KEYS {
            let Some(address) = read(address_key)?.filter(|value| !value.is_empty()) else {
                continue;
            };
            let port = match read(port_key)? {
                Some(value) => match value.parse::<u16>() {
                    Ok(port) if port != 0 => port,
                    _ => continue,
                },
                None => DEFAULT_HTTP_PORT,
            };
            let route = (address.to_string(), port);
            if !routes.contains(&route) {
                routes.push(route);
            }
        }
        let id = id.to_string();
        #[cfg(all(windows, feature = "viewer"))]
        let beam_id = routes.iter().find_map(|(address, port)| {
            let address = address.parse::<std::net::Ipv4Addr>().ok()?;
            let stored = settings.value(&format!(r"beamIds\{address}")).ok()??;
            let candidate = crate::beam_connect::BeamId::parse(&stored)?;
            (candidate.address() == std::net::SocketAddrV4::new(address, *port))
                .then(|| candidate.display())
        });
        #[cfg(not(all(windows, feature = "viewer")))]
        let beam_id = None;
        hosts.insert(
            id.clone(),
            Profile {
                id,
                name,
                routes,
                server_pin: read("srvcert")?.and_then(pem),
                beam_id,
                #[cfg(windows)]
                beam_invitation: None,
            },
        );
    }
    Ok(hosts.into_values().collect())
}

fn number(settings: &dyn Settings, key: &str) -> Result<u32> {
    Ok(settings
        .value(key)?
        .map_or(Ok(0), |value| value.parse::<u32>())?)
}

fn pem(value: Zeroizing<String>) -> Option<Zeroizing<String>> {
    let inner = value.strip_prefix("@ByteArray(")?.strip_suffix(')')?;
    inner
        .starts_with("-----BEGIN ")
        .then(|| Zeroizing::new(inner.to_owned()))
}

#[cfg(windows)]
struct RegistrySettings(windows_registry::Key);

#[cfg(windows)]
impl Settings for RegistrySettings {
    fn value(&self, path: &str) -> Result<Option<Zeroizing<String>>> {
        use windows_registry::Type;
        let result = if let Some((subkey, name)) = path.rsplit_once('\\') {
            self.0
                .options()
                .read()
                .open(subkey)
                .and_then(|key| key.get_value(name))
        } else {
            self.0.get_value(path)
        };
        let value = match result {
            Ok(value) => value,
            // HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND / ERROR_PATH_NOT_FOUND)
            Err(error) if matches!(error.code().0 as u32, 0x80070002 | 0x80070003) => {
                return Ok(None);
            }
            Err(error) => return Err(error.into()),
        };
        let text = match value.ty() {
            Type::U32 => u32::try_from(value)?.to_string(),
            Type::U64 => u64::try_from(value)?.to_string(),
            Type::String | Type::ExpandString => String::try_from(value)?,
            _ => {
                return Err(Error::new(
                    ErrorKind::InvalidData,
                    format!("Unsupported registry value type at {path}"),
                )
                .into());
            }
        };
        Ok(Some(Zeroizing::new(text)))
    }
}

struct IniSettings<'a> {
    sections: HashMap<&'a str, HashMap<&'a str, &'a str>>,
}

impl<'a> IniSettings<'a> {
    fn new(input: &'a str) -> Self {
        let mut sections = HashMap::<_, HashMap<_, _>>::new();
        let mut section = "";
        for line in input.trim_start_matches('\u{feff}').lines().map(str::trim) {
            if line.is_empty() || line.starts_with(';') {
                continue;
            }
            if let Some(name) = line
                .strip_prefix('[')
                .and_then(|part| part.strip_suffix(']'))
            {
                section = name;
            } else if let Some((key, value)) = line.split_once('=') {
                sections
                    .entry(section)
                    .or_default()
                    .insert(key.trim(), value.trim());
            }
        }
        Self { sections }
    }
}

impl Settings for IniSettings<'_> {
    fn value(&self, path: &str) -> Result<Option<Zeroizing<String>>> {
        let (section, key) = path.split_once('\\').unwrap_or(("General", path));
        self.sections
            .get(section)
            .and_then(|keys| keys.get(key))
            .map(|raw| decode_ini_value(raw))
            .transpose()
    }
}

// Decode scalar values emitted by Qt 6. Certificates are ASCII PEM wrapped
// as @ByteArray, while host names are normally written as UTF-8 strings.
fn decode_ini_value(raw: &str) -> Result<Zeroizing<String>> {
    let mut chars = raw.chars().peekable();
    let mut value = Zeroizing::new(String::with_capacity(raw.len()));
    let mut quoted = false;
    let invalid = || Error::new(ErrorKind::InvalidData, "Invalid Qt profile value");
    while let Some(ch) = chars.next() {
        match ch {
            '"' => quoted = !quoted,
            ';' if !quoted => break,
            ',' if !quoted => return Err(invalid().into()),
            '\\' => {
                let escape = chars.next().ok_or_else(invalid)?;
                let ch = match escape {
                    'a' => '\x07',
                    'b' => '\x08',
                    'f' => '\x0c',
                    'n' => '\n',
                    'r' => '\r',
                    't' => '\t',
                    'v' => '\x0b',
                    '"' | '\\' => escape,
                    'x' | '0'..='7' => {
                        let radix = if escape == 'x' { 16 } else { 8 };
                        let mut number = if escape == 'x' {
                            chars
                                .next()
                                .and_then(|digit| digit.to_digit(16))
                                .ok_or_else(invalid)?
                        } else {
                            escape.to_digit(8).expect("octal digit")
                        };
                        while let Some(digit) = chars.peek().and_then(|digit| digit.to_digit(radix))
                        {
                            chars.next();
                            number = number
                                .checked_mul(radix)
                                .and_then(|number| number.checked_add(digit))
                                .ok_or_else(invalid)?;
                        }
                        char::from_u32(number).ok_or_else(invalid)?
                    }
                    _ => return Err(invalid().into()),
                };
                value.push(ch);
            }
            _ => value.push(ch),
        }
    }
    if quoted {
        return Err(invalid().into());
    }
    if value.starts_with("@@") {
        value.remove(0);
    }
    Ok(value)
}

#[cfg(all(test, windows))]
mod tests {
    use super::*;
    use windows_registry::CURRENT_USER;

    #[cfg(feature = "viewer")]
    #[test]
    fn imports_qt_beam_id_only_for_the_matching_address_and_port() -> Result<()> {
        let content = r"[hosts]
size=2
1\uuid=matching
1\manualaddress=10.200.122.1
1\manualport=52000
2\uuid=other-port
2\manualaddress=10.200.122.1
2\manualport=49000
[beamIds]
10.200.122.1=482 913 557:52000";
        let hosts = read_hosts(&IniSettings::new(content))?;
        assert_eq!(hosts[0].beam_id.as_deref(), Some("482 913 557:52000"));
        assert!(hosts[1].beam_id.is_none());
        Ok(())
    }

    #[test]
    fn reads_qt_native_array_size_and_ports() -> Result<()> {
        let path = format!(r"Software\BeamRustProfileTest-{}", std::process::id());
        let result = (|| -> Result<()> {
            let key = CURRENT_USER
                .options()
                .read()
                .write()
                .create()
                .volatile()
                .open(&path)?;
            {
                let hosts = key
                    .options()
                    .read()
                    .write()
                    .create()
                    .volatile()
                    .open("hosts")?;
                hosts.set_u64("size", 1)?;
                let host = hosts
                    .options()
                    .read()
                    .write()
                    .create()
                    .volatile()
                    .open("1")?;
                host.set_string("uuid", "test-host")?;
                host.set_string("localaddress", "127.0.0.1")?;
                host.set_u32("localport", 49000)?;
            }
            let hosts = read_hosts(&RegistrySettings(key))?;
            assert_eq!(hosts.len(), 1);
            assert_eq!(hosts[0].id, "test-host");
            assert_eq!(hosts[0].routes, vec![("127.0.0.1".to_owned(), 49000)]);
            Ok(())
        })();
        let cleanup = CURRENT_USER.remove_tree(&path);
        result?;
        cleanup?;
        Ok(())
    }
}
