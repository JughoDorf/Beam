use std::{
    collections::BTreeMap,
    fs::{self, File, OpenOptions},
    io::{self, Read, Write},
    path::{Path, PathBuf},
    sync::Mutex,
    time::{Duration, Instant},
};

use beam_client_core::{
    credentials::PairedHost,
    discovery, net, pairing,
    profiles::{Mode, Profiles, StreamOptions},
    status::{OFFLINE_GRACE, Status, publish_completed},
    wol,
};
use beam_protocol::{DEFAULT_HTTP_PORT, Result, applist::App};
use serde::{Deserialize, Serialize};
use zeroize::Zeroizing;

const MAX_HOSTS: usize = 64;
const MAX_STATE: u64 = 4 * 1024 * 1024;

#[derive(Clone, Deserialize, Serialize)]
struct Host {
    id: String,
    name: String,
    address: String,
    paired: Option<PairedHost>,
    mac: Option<[u8; 6]>,
}

#[derive(Clone, Default, Deserialize, Serialize)]
struct State {
    profiles: Profiles,
    hosts: BTreeMap<String, Host>,
    #[serde(default)]
    hidden: Vec<String>,
}

#[derive(Clone, Serialize)]
pub struct HostStatus {
    pub id: String,
    pub name: String,
    pub address: String,
    pub status: Status,
    pub ping_ms: Option<u64>,
    pub can_wake: bool,
    pub paired: bool,
}

pub struct Client {
    root: PathBuf,
    state: Mutex<State>,
    status: Mutex<BTreeMap<String, (HostStatus, Option<Instant>)>>,
    #[cfg(target_os = "android")]
    session: Mutex<Option<crate::transport::Session>>,
    #[cfg(target_os = "android")]
    closed: std::sync::atomic::AtomicBool,
}

impl Client {
    pub fn open(root: PathBuf) -> Result<Self> {
        if !root.is_absolute() {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "Expected an absolute app directory",
            )
            .into());
        }
        fs::create_dir_all(&root)?;
        let state = match File::open(root.join("client.json")) {
            Ok(file) => {
                let mut bytes = Zeroizing::new(Vec::new());
                file.take(MAX_STATE + 1).read_to_end(&mut bytes)?;
                if bytes.len() as u64 > MAX_STATE {
                    return Err(io::Error::new(
                        io::ErrorKind::InvalidData,
                        "Client data exceeds limit",
                    )
                    .into());
                }
                serde_json::from_slice::<State>(&bytes)?
            }
            Err(error) if error.kind() == io::ErrorKind::NotFound => State::default(),
            Err(error) => return Err(error.into()),
        };
        if state.hosts.len() > MAX_HOSTS {
            return Err(
                io::Error::new(io::ErrorKind::InvalidData, "Too many saved Beam hosts").into(),
            );
        }
        Ok(Self {
            root,
            state: Mutex::new(state),
            status: Mutex::new(BTreeMap::new()),
            #[cfg(target_os = "android")]
            session: Mutex::new(None),
            #[cfg(target_os = "android")]
            closed: std::sync::atomic::AtomicBool::new(false),
        })
    }

    fn state(&self) -> Result<std::sync::MutexGuard<'_, State>> {
        self.state
            .lock()
            .map_err(|_| io::Error::other("Client state unavailable").into())
    }

    fn update(&self, edit: impl FnOnce(&mut State) -> Result<()>) -> Result<()> {
        let mut current = self.state()?;
        let mut next = current.clone();
        edit(&mut next)?;
        write_state(&self.root, &next)?;
        *current = next;
        Ok(())
    }

    pub fn profiles(&self) -> Result<Profiles> {
        Ok(self.state()?.profiles)
    }

    pub fn set_profile(&self, mode: Mode) -> Result<()> {
        self.update(|state| {
            state.profiles.active = mode;
            Ok(())
        })
    }

    pub fn save_profile(&self, mode: Mode, options: StreamOptions) -> Result<()> {
        self.update(|state| {
            if state.profiles.save(mode, options) {
                Ok(())
            } else {
                Err(
                    io::Error::new(io::ErrorKind::InvalidInput, "Unsupported stream settings")
                        .into(),
                )
            }
        })
    }

    pub fn snapshot(&self) -> Result<Vec<HostStatus>> {
        let hosts = self.state()?;
        let statuses = self
            .status
            .lock()
            .map_err(|_| io::Error::other("Host statuses unavailable"))?;
        let mut items: Vec<_> = hosts
            .hosts
            .values()
            .map(|host| {
                statuses.get(&host.id).map_or_else(
                    || host.status(Status::Offline, None),
                    |(status, _)| status.clone(),
                )
            })
            .collect();
        items.sort_by_cached_key(|host| (host.status, host.name.to_lowercase(), host.id.clone()));
        Ok(items)
    }

    fn record_status(&self, status: HostStatus) -> Result<HostStatus> {
        let mut statuses = self
            .status
            .lock()
            .map_err(|_| io::Error::other("Host statuses unavailable"))?;
        let now = Instant::now();
        let entry = statuses
            .entry(status.id.clone())
            .or_insert_with(|| (status.clone(), None));
        if status.status != Status::Offline {
            *entry = (status, None);
        } else if now.duration_since(*entry.1.get_or_insert(now)) >= OFFLINE_GRACE {
            entry.0 = status;
        }
        Ok(entry.0.clone())
    }

    pub async fn refresh(
        &self,
        browse: bool,
        previews: bool,
        mut publish: impl FnMut(&HostStatus, Option<&[u8]>),
    ) -> Result<()> {
        if browse {
            let found = discovery::find().await?;
            if !found.is_empty() {
                let mut current = self.state()?;
                let mut next = current.clone();
                let mut changed = false;
                for host in found {
                    if next.hidden.contains(&host.id) {
                        continue;
                    }
                    if !next.hosts.contains_key(&host.id) && next.hosts.len() >= MAX_HOSTS {
                        continue;
                    }
                    let address = host.address.to_string();
                    let entry = next.hosts.entry(host.id.clone()).or_insert_with(|| {
                        changed = true;
                        Host {
                            id: host.id,
                            name: host.name.clone(),
                            address: address.clone(),
                            paired: None,
                            mac: None,
                        }
                    });
                    if entry.address != address || entry.name != host.name {
                        if let Some(pair) = &mut entry.paired
                            && let Ok(route) = net::endpoint(&address, DEFAULT_HTTP_PORT)
                            && let Some(port) = route.port_u16()
                        {
                            let next = (route.host().trim_matches(['[', ']']).to_owned(), port);
                            pair.routes.retain(|route| route != &next);
                            pair.routes.insert(0, next);
                            pair.routes.truncate(4);
                        }
                        entry.address = address;
                        entry.name = host.name;
                        changed = true;
                    }
                }
                if changed {
                    write_state(&self.root, &next)?;
                    *current = next;
                }
            }
        }
        let hosts: Vec<_> = self.state()?.hosts.values().cloned().collect();
        let mut paired = Vec::new();
        let mut error = None;
        publish_completed(
            hosts.into_iter().map(|host| async move {
                if let Some(ref pair) = host.paired
                    && let Ok(Ok(verified)) = tokio::time::timeout(
                        Duration::from_millis(800),
                        net::verify_profile(&host.id, &pair.routes, pair.credentials.as_ref()),
                    )
                    .await
                {
                    return (
                        host.status(Status::Online, Some(milliseconds(verified.response_time))),
                        Some(verified),
                    );
                }
                let started = Instant::now();
                let reachable =
                    tokio::time::timeout(Duration::from_millis(800), net::probe(&host.address))
                        .await
                        .is_ok_and(|result| result.is_ok_and(|info| info.uniqueid == host.id));
                let (status, ping) = if reachable {
                    (Status::NeedsSignIn, Some(milliseconds(started.elapsed())))
                } else {
                    (Status::Offline, None)
                };
                (host.status(status, ping), None)
            }),
            |(status, verified)| match self.record_status(status) {
                Ok(status) => {
                    publish(&status, None);
                    if previews
                        && let Some(host) = verified
                        && host.info.preview_supported == Some(1)
                        && host.info.active_sessions == Some(0)
                    {
                        paired.push((status, host));
                    }
                }
                Err(cause) => error = Some(cause),
            },
        )
        .await;
        if let Some(error) = error {
            return Err(error);
        }
        if previews {
            publish_completed(
                paired.into_iter().map(|(status, host)| async move {
                    let apps = host.apps().await.ok()?;
                    let mut displays = apps.iter().filter(|app| app.is_physical_display());
                    let main = displays
                        .clone()
                        .find(|app| app.primary == 1)
                        .or_else(|| displays.next())?;
                    let jpeg = host.preview(main.id).await.ok()?;
                    is_jpeg(&jpeg).then_some((status, jpeg))
                }),
                |preview| {
                    if let Some((status, jpeg)) = preview {
                        publish(&status, Some(&jpeg));
                    }
                },
            )
            .await;
        }
        Ok(())
    }

    pub async fn add_host(&self, address: &str) -> Result<HostStatus> {
        let address = net::endpoint(address.trim(), DEFAULT_HTTP_PORT)?.to_string();
        let started = Instant::now();
        let info = net::probe(&address).await?;
        let id = info.uniqueid;
        let known = self.state()?.hosts.get(&id).cloned();
        let mut host = known.unwrap_or_else(|| Host {
            id: id.clone(),
            name: info.hostname.clone(),
            address: address.clone(),
            paired: None,
            mac: None,
        });
        host.name = info.hostname;
        host.address = address;
        if let Some(pair) = &mut host.paired {
            let route = net::endpoint(&host.address, DEFAULT_HTTP_PORT)?;
            let port = route.port_u16().unwrap_or(DEFAULT_HTTP_PORT);
            let route = (route.host().trim_matches(['[', ']']).to_owned(), port);
            pair.routes.retain(|candidate| candidate != &route);
            pair.routes.insert(0, route);
            pair.routes.truncate(4);
        }
        self.update(|state| {
            if state.hosts.len() >= MAX_HOSTS && !state.hosts.contains_key(&id) {
                return Err(io::Error::other("Saved host limit reached").into());
            }
            state.hidden.retain(|entry| entry != &id);
            state.hosts.insert(id, host.clone());
            Ok(())
        })?;
        self.record_status(host.status(Status::NeedsSignIn, Some(milliseconds(started.elapsed()))))
    }

    pub fn sign_out(&self, id: &str) -> Result<HostStatus> {
        self.update(|state| {
            let host = state
                .hosts
                .get_mut(id)
                .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "Unknown host"))?;
            host.paired = None;
            Ok(())
        })?;
        let host = self
            .state()?
            .hosts
            .get(id)
            .cloned()
            .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "Unknown host"))?;
        self.record_status(host.status(Status::NeedsSignIn, None))
    }

    pub fn remove(&self, id: &str) -> Result<()> {
        self.update(|state| {
            if state.hosts.remove(id).is_some() && !state.hidden.iter().any(|entry| entry == id) {
                if state.hidden.len() == MAX_HOSTS {
                    state.hidden.remove(0);
                }
                state.hidden.push(id.to_owned());
            }
            Ok(())
        })?;
        self.status
            .lock()
            .map_err(|_| io::Error::other("Host statuses unavailable"))?
            .remove(id);
        Ok(())
    }

    pub fn new_pin() -> Result<Zeroizing<String>> {
        pairing::new_pin()
    }

    pub async fn pair_password(
        &self,
        address: &str,
        user: &str,
        password: &str,
    ) -> Result<HostStatus> {
        let expected = self.expected_id(address)?;
        let pair =
            pairing::pair(address, user, password, expected.as_deref(), "Beam Android").await?;
        self.save_pairing(pair).await
    }

    pub async fn pair_pin(&self, address: &str, pin: &str) -> Result<HostStatus> {
        let expected = self.expected_id(address)?;
        let pair = pairing::pair_pin(address, pin, expected.as_deref(), "Beam Android").await?;
        self.save_pairing(pair).await
    }

    fn expected_id(&self, address: &str) -> Result<Option<String>> {
        let address = net::endpoint(address, DEFAULT_HTTP_PORT)?.to_string();
        Ok(self
            .state()?
            .hosts
            .values()
            .find(|host| host.address == address)
            .map(|host| host.id.clone()))
    }

    async fn save_pairing(&self, pair: PairedHost) -> Result<HostStatus> {
        let verified =
            net::verify_profile(&pair.id, &pair.routes, pair.credentials.as_ref()).await?;
        let host = Host {
            id: pair.id.clone(),
            name: pair.name.clone(),
            address: pair.address.clone(),
            mac: verified.info.mac.as_deref().and_then(wol::parse_mac),
            paired: Some(pair),
        };
        let status = host.status(Status::Online, Some(milliseconds(verified.response_time)));
        self.update(|state| {
            if state.hosts.len() >= MAX_HOSTS && !state.hosts.contains_key(&host.id) {
                return Err(io::Error::other("Saved host limit reached").into());
            }
            state.hidden.retain(|id| id != &host.id);
            state.hosts.insert(host.id.clone(), host);
            Ok(())
        })?;
        self.record_status(status)
    }

    async fn verified(&self, id: &str) -> Result<net::VerifiedHost> {
        let pair = self
            .state()?
            .hosts
            .get(id)
            .and_then(|host| host.paired.clone())
            .ok_or_else(|| {
                io::Error::new(io::ErrorKind::PermissionDenied, "Pair with the host first")
            })?;
        net::verify_profile(id, &pair.routes, pair.credentials.as_ref()).await
    }

    pub async fn displays(&self, id: &str) -> Result<Vec<App>> {
        Ok(self
            .verified(id)
            .await?
            .apps()
            .await?
            .into_iter()
            .filter(App::is_display)
            .collect())
    }

    pub fn wake(&self, id: &str) -> Result<()> {
        let mac = self
            .state()?
            .hosts
            .get(id)
            .and_then(|host| host.mac)
            .ok_or_else(|| {
                io::Error::new(
                    io::ErrorKind::NotFound,
                    "No Wake-on-LAN address for this host",
                )
            })?;
        Ok(wol::wake(mac)?)
    }

    #[cfg(target_os = "android")]
    pub fn start_session(
        &self,
        id: &str,
        display: i32,
        formats: i32,
        view_only: bool,
        listener: std::sync::Arc<dyn crate::transport::Listener>,
    ) -> Result<()> {
        let state = self.state()?;
        let paired = state
            .hosts
            .get(id)
            .and_then(|host| host.paired.clone())
            .ok_or_else(|| {
                io::Error::new(io::ErrorKind::PermissionDenied, "Сначала выполните вход")
            })?;
        let profile = state.profiles.active;
        let mut options = *state.profiles.get(profile);
        options.view_only = view_only;
        drop(state);
        if formats & 0x1101 == 0
            || !beam_client_core::profiles::supported_mode(
                options.width,
                options.height,
                options.fps,
                options.bitrate_kbps,
            )
        {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "Неподдерживаемый режим видео",
            )
            .into());
        }
        let mut session = self
            .session
            .lock()
            .map_err(|_| io::Error::other("Session unavailable"))?;
        if self.closed.load(std::sync::atomic::Ordering::Acquire) {
            return Err(io::Error::new(io::ErrorKind::NotFound, "Клиент закрыт").into());
        }
        if session.as_ref().is_some_and(|session| !session.finished()) {
            return Err(io::Error::new(io::ErrorKind::AlreadyExists, "Сеанс уже запущен").into());
        }
        session.take();
        let reports = self.root.parent().unwrap_or(&self.root).join("diagnostics");
        let plan = crate::transport::Plan {
            paired,
            display,
            profile,
            options,
            formats,
        };
        *session = Some(crate::transport::Session::start(plan, listener, reports)?);
        Ok(())
    }

    pub fn close(&self) -> Result<()> {
        #[cfg(target_os = "android")]
        self.closed
            .store(true, std::sync::atomic::Ordering::Release);
        self.stop_session()
    }

    pub fn stop_session(&self) -> Result<()> {
        #[cfg(target_os = "android")]
        {
            let mut active = self
                .session
                .lock()
                .map_err(|_| io::Error::other("Session unavailable"))?
                .take();
            if let Some(session) = &mut active {
                session.stop();
            }
        }
        Ok(())
    }

    #[cfg(target_os = "android")]
    pub fn while_session<T>(
        &self,
        action: impl FnOnce(&crate::transport::Session) -> T,
    ) -> Option<T> {
        let active = self.session.lock().ok()?;
        active
            .as_ref()
            .filter(|session| !session.finished())
            .map(action)
    }

    pub fn failure(&self, operation: &str, code: &str) {
        let body = serde_json::json!({
            "schema": 2, "client_version": env!("CARGO_PKG_VERSION"), "stage": operation, "code": code,
        });
        let _ =
            beam_client_core::diagnostics::write(&self.root.join("diagnostics"), "failure", &body);
    }
}

impl Host {
    fn status(&self, status: Status, ping_ms: Option<u64>) -> HostStatus {
        HostStatus {
            id: self.id.clone(),
            name: self.name.clone(),
            address: self.address.clone(),
            status,
            ping_ms,
            can_wake: self.mac.is_some(),
            paired: self.paired.is_some(),
        }
    }
}

fn write_state(root: &Path, state: &State) -> Result<()> {
    let bytes = Zeroizing::new(serde_json::to_vec(state)?);
    if bytes.len() as u64 > MAX_STATE {
        return Err(io::Error::other("Client state exceeds limit").into());
    }
    let tmp = root.join("client.pending");
    let mut flags = OpenOptions::new();
    flags.create(true).truncate(true).write(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        flags.mode(0o600);
    }
    let mut file = flags.open(&tmp)?;
    file.write_all(&bytes)?;
    file.sync_all()?;
    drop(file);
    fs::rename(tmp, root.join("client.json"))?;
    Ok(())
}

fn milliseconds(elapsed: Duration) -> u64 {
    elapsed.as_millis().clamp(1, u64::MAX.into()) as u64
}

fn is_jpeg(bytes: &[u8]) -> bool {
    bytes.len() >= 4 && bytes.starts_with(&[0xff, 0xd8]) && bytes.ends_with(&[0xff, 0xd9])
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{
        sync::atomic::{AtomicU64, Ordering},
        time::{SystemTime, UNIX_EPOCH},
    };

    struct Temp(PathBuf);
    impl Temp {
        fn new() -> Self {
            static SEQ: AtomicU64 = AtomicU64::new(0);
            let epoch = SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos();
            Self(std::env::temp_dir().join(format!(
                "beam-android-{epoch}-{}-{}",
                std::process::id(),
                SEQ.fetch_add(1, Ordering::Relaxed)
            )))
        }
    }
    impl Drop for Temp {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[test]
    fn removed_hosts_stay_hidden_after_reopening_the_client() {
        let root = Temp::new();
        let client = Client::open(root.0.clone()).unwrap();
        client
            .update(|state| {
                state.hosts.insert(
                    "host-id".into(),
                    Host {
                        id: "host-id".into(),
                        name: "Desktop".into(),
                        address: "127.0.0.1:47989".into(),
                        paired: None,
                        mac: Some([0, 1, 2, 3, 4, 5]),
                    },
                );
                Ok(())
            })
            .unwrap();
        assert!(client.snapshot().unwrap()[0].can_wake);
        client.remove("host-id").unwrap();
        let reopened = Client::open(root.0.clone()).unwrap();
        assert!(reopened.snapshot().unwrap().is_empty());
        assert_eq!(reopened.state().unwrap().hidden, ["host-id"]);
    }

    #[test]
    fn stores_profiles_in_app_directory_and_rejects_bad_config() {
        let root = Temp::new();
        let client = Client::open(root.0.clone()).unwrap();
        client.set_profile(Mode::FullCapture).unwrap();
        client
            .save_profile(
                Mode::FullCapture,
                StreamOptions {
                    fps: 90,
                    ..StreamOptions::default()
                },
            )
            .unwrap();
        assert!(
            client
                .save_profile(
                    Mode::Work,
                    StreamOptions {
                        fps: 0,
                        ..StreamOptions::default()
                    }
                )
                .is_err()
        );
        let again = Client::open(root.0.clone()).unwrap().profiles().unwrap();
        assert_eq!(again.active, Mode::FullCapture);
        assert_eq!(again.full_capture.fps, 90);
        assert_eq!(again.work.fps, 60);
    }

    #[test]
    fn retains_online_card_after_first_failed_probe() {
        let root = Temp::new();
        let client = Client::open(root.0.clone()).unwrap();
        let host = Host {
            id: "host".into(),
            name: "Beam PC".into(),
            address: "pc:49000".into(),
            paired: None,
            mac: None,
        };
        assert_eq!(
            client
                .record_status(host.status(Status::Online, Some(2)))
                .unwrap()
                .status,
            Status::Online
        );
        assert_eq!(
            client
                .record_status(host.status(Status::Offline, None))
                .unwrap()
                .status,
            Status::Online
        );
    }

    #[test]
    fn previews_require_jpeg_markers() {
        assert!(is_jpeg(&[0xff, 0xd8, 0xff, 0xd9]));
        assert!(!is_jpeg(b"not an image"));
    }
}
