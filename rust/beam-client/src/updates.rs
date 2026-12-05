use std::{
    fs::{self, File, OpenOptions},
    io::{self, Error, ErrorKind, Read, Write},
    os::windows::{ffi::OsStrExt, fs::OpenOptionsExt},
    path::{Path, PathBuf},
    ptr::null,
    time::{Duration, Instant, SystemTime},
};

use hyper::http::Uri;
use ring::{
    digest::{Context, SHA256},
    rand::{SecureRandom, SystemRandom},
};
use serde::Deserialize;
use windows_registry::{CURRENT_USER, Key, LOCAL_MACHINE};
use windows_sys::{
    Win32::{
        System::Com::{
            COINIT_APARTMENTTHREADED, COINIT_DISABLE_OLE1DDE, CoInitializeEx, CoUninitialize,
        },
        UI::{
            Shell::{SEE_MASK_FLAG_NO_UI, SEE_MASK_NOASYNC, SHELLEXECUTEINFOW, ShellExecuteExW},
            WindowsAndMessaging::SW_SHOWNORMAL,
        },
    },
    core::w,
};

use crate::winhttp::Response;

const FEED_HOST: &str = "jughodorf.github.io";
const FEED_PATH: &str = "/beam-site/downloads.json";
const RELEASE_BASE: &str = "https://github.com/JughoDorf/beam-site/releases/download";
const MAX_FEED: usize = 512 * 1024;
const MAX_INSTALLER: u64 = 256 * 1024 * 1024;
const UNINSTALL: &str = r"Software\Microsoft\Windows\CurrentVersion\Uninstall";

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
struct Version([u32; 3]);

impl Version {
    fn parse(text: &str) -> Option<Self> {
        let mut parts = text.split('.');
        let mut number = [0; 3];
        for field in &mut number {
            let part = parts.next()?;
            if part.is_empty()
                || part.len() > 6
                || (part.len() > 1 && part.starts_with('0'))
                || !part.bytes().all(|byte| byte.is_ascii_digit())
            {
                return None;
            }
            *field = part.parse().ok()?;
        }
        parts.next().is_none().then_some(Self(number))
    }
}

#[derive(Deserialize)]
struct Feed {
    files: Vec<serde_json::Value>,
    #[serde(default)]
    stable: Channel,
}

#[derive(Default, Deserialize)]
#[serde(default)]
struct Channel {
    tag: String,
    client_tag: Option<String>,
    client_version: String,
    server_version: String,
}

#[derive(Deserialize)]
struct Asset {
    name: String,
    tag: String,
    url: String,
    bytes: u64,
    sha256: String,
}

pub struct Release {
    pub version: String,
    pub combined: bool,
    asset: Asset,
}

fn installed_version(root: &Key, product: &str, executable: &str) -> io::Result<Option<Version>> {
    let key = match root
        .options()
        .read()
        .wow64_64()
        .open(&format!(r"{UNINSTALL}\{product}"))
    {
        Ok(key) => key,
        Err(error) if matches!(error.code().0 as u32, 0x80070002 | 0x80070003) => return Ok(None),
        Err(error) => return Err(Error::other(error)),
    };
    let location = PathBuf::from(key.get_string("InstallLocation").map_err(Error::other)?);
    if !location.is_absolute() || !location.join(executable).is_file() {
        return Ok(None);
    }
    let version = key.get_string("DisplayVersion").map_err(Error::other)?;
    Version::parse(&version)
        .map(Some)
        .ok_or_else(|| Error::other("Не удалось определить версию установленного Beam"))
}

fn installed_server() -> io::Result<Option<Version>> {
    installed_version(&LOCAL_MACHINE, "BeamServer", "beam-server.exe")
}

fn installed_client() -> io::Result<Option<Version>> {
    let system = installed_version(&LOCAL_MACHINE, "BeamClient", "Beam.exe")?;
    let user = installed_version(&CURRENT_USER, "BeamClient", "Beam.exe")?;
    Ok(system.max(user))
}

fn select(
    feed: Feed,
    current: Version,
    prerelease: bool,
    server: Option<Version>,
) -> Option<Release> {
    let combined = server.is_some();
    let prefix = if combined {
        "BeamSetup-"
    } else {
        "BeamClientSetup-"
    };
    feed.files
        .into_iter()
        .filter_map(|asset| {
            let asset: Asset = serde_json::from_value(asset).ok()?;
            let version = asset
                .name
                .strip_prefix(prefix)?
                .strip_suffix(".exe")?
                .to_owned();
            let target = Version::parse(&version)?;
            let newer_client = target > current || (prerelease && target == current);
            if target < current
                || server.is_some_and(|server| target < server)
                || !(newer_client || server.is_some_and(|server| target > server))
                || feed.stable.client_version != version
                || (!combined
                    && asset.tag
                        != feed
                            .stable
                            .client_tag
                            .as_deref()
                            .unwrap_or(&feed.stable.tag))
                || (combined
                    && (feed.stable.server_version != version || feed.stable.tag != asset.tag))
            {
                return None;
            }
            let mut tag = asset.tag.bytes();
            if asset.tag.len() > 96
                || !tag.next().is_some_and(|byte| byte.is_ascii_alphanumeric())
                || !tag
                    .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'.' | b'_' | b'-'))
                || asset.sha256.len() != 64
                || !asset
                    .sha256
                    .bytes()
                    .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
                || !(1..=MAX_INSTALLER).contains(&asset.bytes)
                || asset.url != format!("{RELEASE_BASE}/{}/{}", asset.tag, asset.name)
            {
                return None;
            }
            Some((
                target,
                Release {
                    version,
                    combined,
                    asset,
                },
            ))
        })
        .max_by_key(|(version, _)| *version)
        .map(|(_, release)| release)
}

pub fn check() -> io::Result<Option<Release>> {
    let version = env!("CARGO_PKG_VERSION");
    let (base, prerelease) = version
        .split_once('-')
        .map_or((version, false), |(base, _)| (base, true));
    let current =
        Version::parse(base).ok_or_else(|| Error::other("Не удалось определить версию Beam"))?;
    let installed = installed_client()?;
    let prerelease = prerelease && installed.is_none_or(|version| version < current);
    let current = installed.map_or(current, |version| version.max(current));
    let server = installed_server()?;
    let deadline = Instant::now() + Duration::from_secs(15);
    let mut response = Response::get(FEED_HOST, FEED_PATH, 3000)?;
    if response.status != 200 {
        return Err(Error::other("Манифест обновлений Beam недоступен"));
    }
    let mut body = Vec::new();
    let mut buffer = [0; 8192];
    loop {
        if Instant::now() >= deadline {
            return Err(Error::new(
                ErrorKind::TimedOut,
                "Манифест обновлений не загрузился вовремя",
            ));
        }
        let count = response.read(&mut buffer)?;
        if count == 0 {
            break;
        }
        if body.len() + count > MAX_FEED {
            return Err(Error::other("Манифест обновлений слишком большой"));
        }
        body.extend_from_slice(&buffer[..count]);
    }
    let feed: Feed = serde_json::from_slice(&body)?;
    Ok(select(feed, current, prerelease, server))
}

pub fn check_due() -> bool {
    crate::launcher::client_directory()
        .ok()
        .and_then(|directory| fs::metadata(directory.join("Updates").join("last-check")).ok())
        .and_then(|file| file.modified().ok())
        .and_then(|time| SystemTime::now().duration_since(time).ok())
        .is_none_or(|elapsed| elapsed >= Duration::from_secs(24 * 3600))
}

pub fn mark_checked() {
    if let Ok(directory) = crate::launcher::client_directory() {
        let directory = directory.join("Updates");
        if fs::create_dir_all(&directory).is_ok() {
            let _ = fs::write(directory.join("last-check"), b"Beam\n");
        }
    }
}

fn asset_url(url: &str) -> Option<Uri> {
    let uri: Uri = url.parse().ok()?;
    let authority = uri.authority()?;
    if uri.scheme_str() == Some("https")
        && matches!(
            authority.as_str(),
            "github.com"
                | "github.com:443"
                | "release-assets.githubusercontent.com"
                | "release-assets.githubusercontent.com:443"
                | "objects.githubusercontent.com"
                | "objects.githubusercontent.com:443"
        )
        && uri.path_and_query().is_some()
    {
        Some(uri)
    } else {
        None
    }
}

fn download_response(mut url: String) -> io::Result<Response> {
    for step in 0..=4 {
        let uri =
            asset_url(&url).ok_or_else(|| Error::other("Недопустимый адрес загрузки Beam"))?;
        let host = uri.host().expect("validated host");
        let response = Response::get(
            host,
            uri.path_and_query().expect("validated path").as_str(),
            10_000,
        )?;
        match response.status {
            200 => return Ok(response),
            301 | 302 | 303 | 307 | 308 if step < 4 => {
                let location = response.location()?;
                url = if location.starts_with('/') && !location.starts_with("//") {
                    format!("https://{host}{location}")
                } else {
                    location
                };
            }
            _ => return Err(Error::other("GitHub не выдал установщик Beam")),
        }
    }
    Err(Error::other("Превышен предел перенаправлений"))
}

fn copy_verified(
    mut reader: impl Read,
    mut target: impl Write,
    asset: &Asset,
    deadline: Instant,
) -> io::Result<()> {
    let mut buffer = [0; 64 * 1024];
    let mut hash = Context::new(&SHA256);
    let mut bytes = 0_u64;
    loop {
        if Instant::now() >= deadline {
            return Err(Error::new(
                ErrorKind::TimedOut,
                "Установщик не загрузился вовремя",
            ));
        }
        let count = reader.read(&mut buffer)?;
        if count == 0 {
            break;
        }
        bytes += count as u64;
        if bytes > asset.bytes {
            return Err(Error::other("Размер установщика не совпадает с манифестом"));
        }
        hash.update(&buffer[..count]);
        target.write_all(&buffer[..count])?;
    }
    let digest = hash.finish();
    let hex = b"0123456789abcdef";
    let matches = asset.sha256.len() == 64
        && digest
            .as_ref()
            .iter()
            .zip(asset.sha256.as_bytes().chunks_exact(2))
            .all(|(byte, text)| text == [hex[(byte >> 4) as usize], hex[(byte & 15) as usize]]);
    if bytes != asset.bytes || !matches {
        return Err(Error::other(
            "Установщик Beam не прошёл проверку размера и SHA-256",
        ));
    }
    Ok(())
}

pub struct Installer {
    path: PathBuf,
    asset: Asset,
}

pub fn download(release: Release) -> io::Result<Installer> {
    let directory = crate::launcher::client_directory()
        .map_err(|error| Error::other(error.to_string()))?
        .join("Updates");
    fs::create_dir_all(&directory)?;
    let mut nonce = [0; 16];
    SystemRandom::new()
        .fill(&mut nonce)
        .map_err(|_| Error::other("Не удалось создать папку обновления"))?;
    let folder = directory.join(format!("{:032x}", u128::from_le_bytes(nonce)));
    fs::create_dir(&folder)?;
    let partial = folder.join("download.part");
    let path = folder.join(&release.asset.name);
    let result = (|| {
        let deadline = Instant::now() + Duration::from_secs(600);
        let response = download_response(release.asset.url.clone())?;
        let mut file = File::create_new(&partial)?;
        copy_verified(response, &mut file, &release.asset, deadline)?;
        file.sync_all()?;
        drop(file);
        fs::rename(&partial, &path)
    })();
    if let Err(error) = result {
        let _ = fs::remove_file(partial);
        let _ = fs::remove_dir(folder);
        return Err(error);
    }
    Ok(Installer {
        path,
        asset: release.asset,
    })
}

impl Installer {
    pub fn combined(&self) -> bool {
        self.asset.name.starts_with("BeamSetup-")
    }

    pub fn launch(&self) -> io::Result<()> {
        let server = installed_server()?;
        let target = self
            .asset
            .name
            .strip_suffix(".exe")
            .and_then(|name| name.rsplit_once('-'))
            .and_then(|(_, version)| Version::parse(version))
            .ok_or_else(|| Error::other("Некорректная версия установщика"))?;
        if server.is_some() != self.combined()
            || server.is_some_and(|version| version > target)
            || installed_client()?.is_some_and(|version| version > target)
        {
            return Err(Error::other(
                "Состав установки Beam изменился. Проверьте обновления повторно.",
            ));
        }
        launch_verified(&self.path, &self.asset)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::{Value, json};

    const PAYLOAD: &[u8] = b"abc";
    const HASH: &str = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

    fn asset(prefix: &str, version: &str) -> Value {
        let name = format!("{prefix}-{version}.exe");
        json!({"name": name, "url": format!("{RELEASE_BASE}/v{version}/{name}"),
               "tag": format!("v{version}"), "sha256": HASH, "bytes": PAYLOAD.len()})
    }

    fn feed(files: Vec<Value>, version: &str) -> Feed {
        serde_json::from_value(json!({"files": files, "stable": {
            "tag": format!("v{version}"), "client_version": version, "server_version": version
        }}))
        .unwrap()
    }

    #[test]
    fn selects_bundle_only_when_both_installed_versions_can_upgrade() {
        let current = Version::parse("2.5.0").unwrap();
        let old = Version::parse("2.4.0").unwrap();
        let new = Version::parse("2.6.0").unwrap();
        let make_feed = || {
            feed(
                vec![
                    asset("BeamClientSetup", "2.5.0"),
                    asset("BeamSetup", "2.5.0"),
                ],
                "2.5.0",
            )
        };
        assert!(
            select(make_feed(), current, true, Some(old))
                .unwrap()
                .combined
        );
        assert!(select(make_feed(), current, true, Some(new)).is_none());
        assert!(select(make_feed(), current, false, Some(current)).is_none());
        assert!(!select(make_feed(), current, true, None).unwrap().combined);
        let mixed = feed(vec![asset("BeamSetup", "2.6.0")], "2.5.0");
        assert!(select(mixed, current, false, Some(old)).is_none());
        let older = feed(vec![asset("BeamSetup", "2.4.0")], "2.4.0");
        assert!(select(older, current, true, Some(old)).is_none());
        let different_channel = feed(vec![asset("BeamClientSetup", "2.6.0")], "2.5.0");
        assert!(select(different_channel, current, true, None).is_none());
    }

    #[test]
    fn only_accepts_exact_release_urls_and_bounded_assets() {
        let current = Version::parse("2.5.0").unwrap();
        for (key, value) in [
            ("url", json!("https://example.com/test.exe")),
            ("sha256", json!("bad")),
            ("tag", json!("../release")),
            ("bytes", json!(MAX_INSTALLER + 1)),
        ] {
            let mut file = asset("BeamClientSetup", "2.6.0");
            file[key] = value;
            assert!(select(feed(vec![file], "2.6.0"), current, false, None).is_none());
        }
        assert!(
            asset_url("https://release-assets.githubusercontent.com/file?token=value").is_some()
        );
        for url in [
            "http://github.com/file",
            "https://github.com:80/file",
            "https://github.com.evil.example/file",
            "https://evil.example@github.com/file",
            "//github.com/file",
        ] {
            assert!(asset_url(url).is_none(), "{url}");
        }
    }

    #[test]
    fn validates_complete_download_and_rejects_truncation_or_tampering() {
        let asset: Asset = serde_json::from_value(asset("BeamSetup", "2.6.0")).unwrap();
        let deadline = Instant::now() + Duration::from_secs(5);
        let mut output = Vec::new();
        copy_verified(PAYLOAD, &mut output, &asset, deadline).unwrap();
        assert_eq!(output, PAYLOAD);
        for input in [&b"ab"[..], &b"abd"[..], &b"abcd"[..]] {
            assert!(copy_verified(input, io::sink(), &asset, deadline).is_err());
        }
    }
}

fn launch_verified(path: &Path, asset: &Asset) -> io::Result<()> {
    // Hold the checked file open without write/delete sharing until Windows opens the installer.
    let mut file = OpenOptions::new().read(true).share_mode(1).open(path)?;
    copy_verified(
        &mut file,
        io::sink(),
        asset,
        Instant::now() + Duration::from_secs(30),
    )?;
    let path: Vec<_> = path.as_os_str().encode_wide().chain([0]).collect();
    let result = unsafe {
        CoInitializeEx(
            null(),
            (COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE) as u32,
        )
    };
    if result < 0 {
        return Err(Error::other(
            "Не удалось подготовить запуск установщика Beam",
        ));
    }
    let mut shell = SHELLEXECUTEINFOW {
        cbSize: size_of::<SHELLEXECUTEINFOW>() as u32,
        fMask: SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI,
        lpVerb: w!("open"),
        lpFile: path.as_ptr(),
        nShow: SW_SHOWNORMAL,
        ..Default::default()
    };
    let result = if unsafe { ShellExecuteExW(&mut shell) } == 0 {
        Err(Error::other(format!(
            "Windows не запустила установщик Beam. {}",
            Error::last_os_error()
        )))
    } else {
        Ok(())
    };
    unsafe { CoUninitialize() };
    result
}
