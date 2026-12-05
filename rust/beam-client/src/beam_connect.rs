mod catalog;
#[path = "../../wire/beam_id.rs"]
mod wire_id;

use std::{
    ffi::OsStr,
    fmt::Write as _,
    fs::{self, File},
    io::{self, Error, ErrorKind, Read},
    net::{Ipv4Addr, SocketAddrV4, TcpListener},
    os::windows::{
        ffi::OsStrExt,
        io::{AsRawHandle, FromRawHandle, OwnedHandle},
    },
    path::{Path, PathBuf},
    ptr::{null, null_mut},
    sync::atomic::{AtomicU64, Ordering},
    time::{Duration, Instant},
};

use beam_protocol::{DEFAULT_HTTP_PORT, Result};
use ring::digest::{Context, SHA256};
use serde::Deserialize;
use subtle::ConstantTimeEq;
use windows_sys::{
    Win32::{
        Foundation::{LocalFree, WAIT_OBJECT_0, WAIT_TIMEOUT},
        Security::{
            Authorization::{
                ConvertSidToStringSidW, ConvertStringSecurityDescriptorToSecurityDescriptorW,
                GetNamedSecurityInfoW, SDDL_REVISION_1, SE_FILE_OBJECT,
            },
            DACL_SECURITY_INFORMATION, OWNER_SECURITY_INFORMATION,
            PROTECTED_DACL_SECURITY_INFORMATION, SetFileSecurityW,
        },
        System::{
            Com::{
                COINIT_APARTMENTTHREADED, COINIT_DISABLE_OLE1DDE, CoInitializeEx, CoTaskMemFree,
                CoUninitialize,
            },
            Threading::WaitForSingleObject,
        },
        UI::{
            Shell::{
                FOLDERID_ProgramFilesX64, SEE_MASK_FLAG_NO_UI, SEE_MASK_NOASYNC,
                SEE_MASK_NOCLOSEPROCESS, SHELLEXECUTEINFOW, SHGetKnownFolderPath, ShellExecuteExW,
            },
            WindowsAndMessaging::SW_HIDE,
        },
    },
    core::w,
};
use zeroize::Zeroizing;

use crate::invitation::Invitation;

const MAX_CONNECT_WAIT: Duration = Duration::from_secs(85);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BeamId {
    digits: [u8; 9],
    port: u16,
}

impl BeamId {
    pub fn parse(text: &str) -> Option<Self> {
        let text = text.trim();
        let (name, port) = match text.split_once(':') {
            None => (text, DEFAULT_HTTP_PORT),
            Some((name, port)) => {
                if port.is_empty() || port.len() > 5 || !port.bytes().all(|ch| ch.is_ascii_digit())
                {
                    return None;
                }
                (name, port.parse().ok()?)
            }
        };
        if !(1024..=65514).contains(&port) {
            return None;
        }
        let mut digits = [0; 9];
        let mut text = name.bytes().peekable();
        for (index, digit) in digits.iter_mut().enumerate() {
            if matches!(index, 3 | 6) && matches!(text.peek(), Some(b' ' | b'-')) {
                text.next();
            }
            *digit = text.next().filter(u8::is_ascii_digit)?;
        }
        if text.next().is_some() {
            return None;
        }
        Some(Self {
            digits: wire_id::canonical(&digits)?,
            port,
        })
    }

    fn digits(&self) -> &str {
        str::from_utf8(&self.digits).expect("Beam ID digits")
    }

    pub fn display(self) -> String {
        let digits = self.digits();
        let mut name = format!("{} {} {}", &digits[..3], &digits[3..6], &digits[6..]);
        if self.port != DEFAULT_HTTP_PORT {
            let _ = write!(name, ":{}", self.port);
        }
        name
    }

    pub fn address(self) -> SocketAddrV4 {
        self.identity().address
    }

    fn identity(self) -> Identity {
        let wire_id::Identity {
            network,
            secret,
            mut subnet,
        } = wire_id::derive(&self.digits);
        subnet[3] = 1;
        Identity {
            network: str::from_utf8(&network)
                .expect("Beam network name")
                .to_owned(),
            secret: Zeroizing::new(
                str::from_utf8(&secret)
                    .expect("Beam network key")
                    .to_owned(),
            ),
            address: SocketAddrV4::new(Ipv4Addr::from(subnet), self.port),
        }
    }
}

struct Identity {
    network: String,
    secret: Zeroizing<String>,
    address: SocketAddrV4,
}

#[derive(Clone)]
pub enum Target {
    Id(BeamId),
    Invitation(Invitation),
}

impl Target {
    fn address(&self) -> SocketAddrV4 {
        match self {
            Self::Id(id) => id.address(),
            Self::Invitation(invitation) => invitation.address,
        }
    }

    fn same_network(&self, other: &Self) -> bool {
        match (self, other) {
            (Self::Id(left), Self::Id(right)) => left == right,
            (Self::Invitation(left), Self::Invitation(right)) => {
                left.network == right.network
                    && left.address == right.address
                    && left.peers == right.peers
                    && left.direct_only == right.direct_only
                    && bool::from(left.secret.as_bytes().ct_eq(right.secret.as_bytes()))
            }
            _ => false,
        }
    }

    fn profile(&self, rpc: u16, id_nodes: impl FnOnce() -> String) -> Zeroizing<String> {
        match self {
            Self::Id(id) => {
                let identity = id.identity();
                let mut profile = client_profile(
                    &identity.network,
                    &identity.secret,
                    identity.address,
                    &id_nodes(),
                    rpc,
                    false,
                );
                let _ = writeln!(*profile, "id={}", id.digits());
                profile
            }
            Self::Invitation(invitation) => client_profile(
                &invitation.network,
                &invitation.secret,
                invitation.address,
                &invitation.peers,
                rpc,
                invitation.direct_only,
            ),
        }
    }
}

fn client_profile(
    network: &str,
    secret: &str,
    address: SocketAddrV4,
    nodes: &str,
    rpc: u16,
    direct_only: bool,
) -> Zeroizing<String> {
    let [a, b, c, _] = address.ip().octets();
    Zeroizing::new(format!(
        "network={network}\nsecret={secret}\nsubnet={a}.{b}.{c}.0\npeers={nodes}\nport={}\nlisten=0\nrpc={rpc}\nserver=0\ndirect_only={}\n",
        address.port(),
        u8::from(direct_only),
    ))
}

fn hex(bytes: &[u8]) -> String {
    let mut text = String::with_capacity(bytes.len() * 2);
    for byte in bytes {
        let _ = write!(text, "{byte:02x}");
    }
    text
}

const MODULE_FILES: [(&str, &str); 5] = [
    (
        "beam-easytier-host.exe",
        "8788ed5d479f5c47783814f28210c2d879000a9dc7c09aade8baf8ea4268aa84",
    ),
    (
        "easytier-core.exe",
        "636c1626632213b375d2c32fa9372ca9f56e8b4ede3137908eda8073418bb63b",
    ),
    (
        "easytier-cli.exe",
        "ae90f1e9e225ca49f20157689bb876c08c87b3fc3667e6f73d121eadec9c56da",
    ),
    (
        "wintun.dll",
        "e5da8447dc2c320edc0fc52fa01885c103de8c118481f683643cacc3220dafce",
    ),
    (
        "WinDivert64.sys",
        "8da085332782708d8767bcace5327a6ec7283c17cfb85e40b03cd2323a90ddc2",
    ),
];

fn module_directory() -> io::Result<PathBuf> {
    let mut pointer = null_mut();
    let result =
        unsafe { SHGetKnownFolderPath(&FOLDERID_ProgramFilesX64, 0, null_mut(), &mut pointer) };
    if result < 0 || pointer.is_null() {
        return Err(Error::other("Beam Connect: не найдена папка Program Files"));
    }
    let path = unsafe { wide_path(pointer) };
    unsafe { CoTaskMemFree(pointer.cast()) };
    let root = path.join("Beam");
    [
        root.join("Connect"),
        root.join("Client/easytier"),
        root.join("Server/easytier"),
    ]
    .into_iter()
    .find(|path| path.join("beam-easytier-host.exe").is_file())
    .ok_or_else(|| {
        Error::new(
            ErrorKind::NotFound,
            "Установите компонент «Подключение по ID» в Beam 2.4.0",
        )
    })
}

fn verify_module(module: &Path) -> io::Result<()> {
    for (file, expected) in MODULE_FILES {
        let mut input = File::open(module.join(file))?.take(32 * 1024 * 1024 + 1);
        let mut hash = Context::new(&SHA256);
        let mut buffer = [0; 32768];
        loop {
            let count = input.read(&mut buffer)?;
            if count == 0 {
                break;
            }
            hash.update(&buffer[..count]);
        }
        if input.limit() == 0 || hex(hash.finish().as_ref()) != expected {
            return Err(Error::other(
                "Beam Connect: установите проверенный модуль 0.1.6",
            ));
        }
    }
    Ok(())
}

struct Local(*mut core::ffi::c_void);

impl Drop for Local {
    fn drop(&mut self) {
        unsafe { LocalFree(self.0) };
    }
}

fn wide(text: &OsStr) -> Vec<u16> {
    text.encode_wide().chain([0]).collect()
}

unsafe fn wide_path(pointer: *const u16) -> PathBuf {
    use std::os::windows::ffi::OsStringExt;
    let length = (0..)
        .find(|&index| unsafe { *pointer.add(index) == 0 })
        .unwrap();
    let text = unsafe { std::slice::from_raw_parts(pointer, length) };
    PathBuf::from(std::ffi::OsString::from_wide(text))
}

fn protect(path: &Path) -> io::Result<()> {
    let path = wide(path.as_os_str());
    let mut owner = null_mut();
    let mut descriptor = Local(null_mut());
    let result = unsafe {
        GetNamedSecurityInfoW(
            path.as_ptr(),
            SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION,
            &mut owner,
            null_mut(),
            null_mut(),
            null_mut(),
            &mut descriptor.0,
        )
    };
    if result != 0 {
        return Err(Error::from_raw_os_error(result as i32));
    }
    let mut sid = null_mut();
    if unsafe { ConvertSidToStringSidW(owner, &mut sid) } == 0 {
        return Err(Error::last_os_error());
    }
    let _sid = Local(sid.cast());
    let owner = unsafe { wide_path(sid) };
    let acl = format!(
        "D:P(A;OICI;FA;;;{})(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)",
        owner.display()
    );
    let acl = wide(OsStr::new(&acl));
    let mut restricted = Local(null_mut());
    if unsafe {
        ConvertStringSecurityDescriptorToSecurityDescriptorW(
            acl.as_ptr(),
            SDDL_REVISION_1,
            &mut restricted.0,
            null_mut(),
        )
    } == 0
        || unsafe {
            SetFileSecurityW(
                path.as_ptr(),
                DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                restricted.0,
            )
        } == 0
    {
        return Err(Error::last_os_error());
    }
    Ok(())
}

fn launch(executable: &Path, profile: &Path) -> io::Result<OwnedHandle> {
    struct Apartment;
    impl Drop for Apartment {
        fn drop(&mut self) {
            unsafe { CoUninitialize() };
        }
    }
    let result = unsafe {
        CoInitializeEx(
            null(),
            (COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE) as u32,
        )
    };
    if result < 0 {
        return Err(Error::other("Не удалось подготовить запуск Beam Connect"));
    }
    let _com = Apartment;
    let file = wide(executable.as_os_str());
    // A valid Windows file path cannot contain a quotation mark. This file
    // name ends in "profile", so no trailing backslash escapes the quote.
    let mut arguments: Vec<u16> = [b'"' as u16]
        .into_iter()
        .chain(profile.as_os_str().encode_wide())
        .collect();
    arguments.extend(
        format!("\" {}", std::process::id())
            .encode_utf16()
            .chain([0]),
    );
    let mut shell = SHELLEXECUTEINFOW {
        cbSize: size_of::<SHELLEXECUTEINFOW>() as u32,
        fMask: SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI,
        lpVerb: w!("runas"),
        lpFile: file.as_ptr(),
        lpParameters: arguments.as_ptr(),
        nShow: SW_HIDE,
        ..Default::default()
    };
    if unsafe { ShellExecuteExW(&mut shell) } == 0 || shell.hProcess.is_null() {
        return Err(Error::other(format!(
            "Не удалось запустить Beam Connect. {}",
            Error::last_os_error()
        )));
    }
    Ok(unsafe { OwnedHandle::from_raw_handle(shell.hProcess) })
}

pub struct Tunnel {
    target: Target,
    directory: PathBuf,
    helper: OwnedHandle,
}

impl Tunnel {
    pub fn connects(&self, target: &Target) -> bool {
        self.target.same_network(target) && self.running()
    }

    pub fn running(&self) -> bool {
        unsafe { WaitForSingleObject(self.helper.as_raw_handle(), 0) == WAIT_TIMEOUT }
    }

    fn exited(&self, milliseconds: u32) -> bool {
        unsafe { WaitForSingleObject(self.helper.as_raw_handle(), milliseconds) == WAIT_OBJECT_0 }
    }

    pub fn stop(&self) -> io::Result<()> {
        fs::write(self.directory.join("stop"), "")?;
        if !self.exited(8000) {
            return Err(Error::other(
                "Предыдущее подключение Beam Connect ещё завершается",
            ));
        }
        Ok(())
    }
}

impl Drop for Tunnel {
    fn drop(&mut self) {
        let _ = fs::write(self.directory.join("stop"), "");
        // The helper also tracks the parent process and owns the EasyTier job.
        if self.exited(1500) {
            for name in [
                "profile",
                "stop",
                "core.toml",
                "status.json",
                "status-demand",
                "network-info.json",
                "host.lock",
                "peer.tmp",
                "node.tmp",
            ] {
                let _ = fs::remove_file(self.directory.join(name));
            }
            let _ = fs::remove_dir(&self.directory);
        }
    }
}

#[derive(Deserialize)]
struct State {
    running: bool,
    #[serde(default)]
    ready: bool,
    #[serde(default)]
    peers: Option<Vec<Peer>>,
}

#[derive(Deserialize)]
struct Peer {
    ipv4: Option<Ipv4Addr>,
    cost: Option<String>,
}

impl State {
    fn has_remote(&self, target: Ipv4Addr) -> bool {
        self.running
            && self.ready
            && self.peers.as_ref().is_some_and(|peers| {
                peers.iter().any(|peer| {
                    peer.ipv4 == Some(target)
                        && peer.cost.as_deref().is_some_and(|cost| {
                            cost == "p2p" || cost.parse::<u32>().is_ok_and(|hops| hops >= 2)
                        })
                })
            })
    }
}

fn remote_ready(path: &Path, target: Ipv4Addr) -> bool {
    let status = path.join("status.json");
    if !fs::metadata(&status)
        .and_then(|meta| meta.modified())
        .is_ok_and(|time| {
            time.elapsed()
                .is_ok_and(|age| age < Duration::from_secs(12))
        })
    {
        return false;
    }
    let Ok(file) = File::open(status) else {
        return false;
    };
    let Ok(state) = serde_json::from_reader::<_, State>(file.take(1024 * 1024)) else {
        return false;
    };
    state.has_remote(target)
}

static CONNECTION: AtomicU64 = AtomicU64::new(0);

fn start(target: Target) -> Result<Tunnel> {
    let module = module_directory()?;
    verify_module(&module)?;
    let profile_body = target.profile(
        TcpListener::bind((Ipv4Addr::LOCALHOST, 0))?
            .local_addr()?
            .port(),
        catalog::nodes,
    );
    let directory = crate::launcher::client_directory()?
        .join("Connect")
        .join(format!(
            "{}-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)?
                .as_millis(),
            CONNECTION.fetch_add(1, Ordering::Relaxed)
        ));
    fs::create_dir_all(directory.parent().expect("connection directory parent"))?;
    fs::create_dir(&directory)?;
    let profile = directory.join("profile");
    let helper = match protect(&directory)
        .and_then(|()| fs::write(&profile, profile_body.as_bytes()))
        .and_then(|()| launch(&module.join("beam-easytier-host.exe"), &profile))
    {
        Ok(helper) => helper,
        Err(error) => {
            let _ = fs::remove_file(profile);
            let _ = fs::remove_dir(directory);
            return Err(error.into());
        }
    };
    Ok(Tunnel {
        target,
        directory,
        helper,
    })
}

pub fn switch(target: &Target, previous: &mut Option<Tunnel>) -> Result<()> {
    if let Some(active) = previous.as_ref() {
        if active.connects(target) {
            return Ok(());
        }
        if active.running() {
            active.stop()?;
        }
    }
    *previous = None;
    *previous = Some(start(target.clone())?);
    Ok(())
}

pub async fn wait(tunnel: &Tunnel) -> Result<String> {
    let address = tunnel.target.address();
    let endpoint = address.to_string();
    let deadline = Instant::now() + MAX_CONNECT_WAIT;
    while Instant::now() < deadline {
        if !tunnel.running() {
            return Err(Error::other(
                "Beam Connect остановился. Проверьте виртуальный адаптер Windows.",
            )
            .into());
        }
        let _ = File::create(tunnel.directory.join("status-demand"));
        if remote_ready(&tunnel.directory, *address.ip())
            && let Ok(Ok(info)) =
                tokio::time::timeout(Duration::from_secs(1), crate::probe(&endpoint)).await
            && info.beam_server == Some(1)
            && info.discovery_only != Some(1)
            && info.https_port == address.port().checked_sub(5)
        {
            return Ok(endpoint);
        }
        tokio::time::sleep(Duration::from_millis(600)).await;
    }
    let host = match &tunnel.target {
        Target::Id(id) => format!("Компьютер с ID {}", id.display()),
        Target::Invitation(_) => "Компьютер из приглашения".to_owned(),
    };
    Err(Error::other(format!(
        "{host} не ответил. Проверьте, что сеть включена в разделе «Интернет» на сервере."
    ))
    .into())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn id_matches_legacy_network_identity() {
        for (text, port) in [
            ("482913557", 49000),
            ("482 913 557", 49000),
            ("482-913-557:52000", 52000),
        ] {
            let id = BeamId::parse(text).unwrap();
            let identity = id.identity();
            assert_eq!(
                identity.address,
                SocketAddrV4::new(Ipv4Addr::new(10, 200, 122, 1), port)
            );
            assert_eq!(identity.network, "beam-d371c47eae48888ff9c0d7c0ba6bab5a");
            assert_eq!(
                identity.secret.as_str(),
                "468df3c90119d28c62f430c85d4862ebad9e322eab3dada762841ad0ea2d60f3"
            );
            assert!(
                Target::Id(id)
                    .profile(18888, || "tcp://example.org:1".to_owned())
                    .ends_with("direct_only=0\nid=482913557\n")
            );
        }
        for text in [
            "082913557",
            "482  913 557",
            "482913557:80",
            "482913557:65515",
            "482913557:+49000",
            "192.168.1.1",
            "482913557\nsecret=x",
        ] {
            assert!(BeamId::parse(text).is_none(), "{text}");
        }
    }

    #[test]
    fn waits_for_the_requested_remote_peer_and_an_operational_adapter() {
        let target = Ipv4Addr::new(10, 200, 122, 1);
        for (ready, ip, cost, expected) in [
            (true, "10.200.122.1", "p2p", true),
            (true, "10.200.122.1", "2", true),
            (true, "10.200.122.1", "Local", false),
            (true, "10.200.122.1", "1", false),
            (true, "10.200.122.2", "p2p", false),
            (false, "10.200.122.1", "p2p", false),
        ] {
            let state: State = serde_json::from_value(serde_json::json!({
                "running": true, "ready": ready, "peers": [{"ipv4": ip, "cost": cost}]
            }))
            .unwrap();
            assert_eq!(state.has_remote(target), expected);
        }
    }

    #[test]
    fn invitation_uses_only_the_supplied_nodes_and_preserves_direct_only() {
        let invitation = Invitation::parse(&crate::invitation::tests::fixture_link()).unwrap();
        let target = Target::Invitation(invitation.clone());
        let profile = target.profile(18888, || panic!("invitation should never request ID nodes"));
        assert_eq!(profile.lines().count(), 9);
        assert!(profile.contains("subnet=10.200.122.0\n"));
        assert!(profile.contains("peers=udp://example.org:11010 tcp://[2001:db8::1]:11010\n"));
        assert!(profile.contains("port=52000\n"));
        assert!(profile.ends_with("server=0\ndirect_only=1\n"));
        assert!(target.same_network(&Target::Invitation(invitation.clone())));
        assert!(!target.same_network(&Target::Invitation(Invitation {
            secret: Zeroizing::new("a".repeat(64)),
            ..invitation
        })));
    }
}
