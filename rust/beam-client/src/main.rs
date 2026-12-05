#![cfg_attr(all(windows, feature = "native-ui"), windows_subsystem = "windows")]

use std::{
    env,
    io::{Error, ErrorKind},
    path::Path,
    process::ExitCode,
    time::{Duration, Instant},
};

use beam_client_core::net::{VerifiedHost, probe, probe_paired};
#[cfg(feature = "video-probe")]
use beam_client_core::net::{connect_paired, request_xml};
#[cfg(all(windows, feature = "viewer"))]
use beam_client_core::net::{endpoint, request_body};
use beam_protocol::{Result, ServerInfo, applist};

#[cfg(all(windows, feature = "viewer"))]
mod active_profiles;
#[cfg(all(windows, feature = "viewer"))]
mod beam_connect;
#[cfg(windows)]
mod diagnostics;
#[cfg(all(windows, feature = "viewer"))]
use beam_client_core::discovery;
#[cfg(all(windows, feature = "viewer"))]
mod enroll;
#[cfg(windows)]
mod invitation;
#[cfg(all(windows, feature = "viewer"))]
mod launch_progress;
#[cfg(all(windows, feature = "viewer"))]
mod launcher;
#[cfg(windows)]
mod native_profile;
mod profiles;
#[cfg(all(windows, feature = "viewer"))]
mod session;
#[cfg(all(windows, feature = "viewer"))]
mod updates;
#[cfg(feature = "video-probe")]
mod video_probe;
#[cfg(all(windows, feature = "viewer"))]
mod winhttp;

const USAGE: &str = "beam-rust-client <host[:port]>\nbeam-rust-client paired <host[:https-port]> <server.pem> <client.pem> <client-key.pem> <client-id>\nbeam-rust-client profiles [--ini <Beam.ini>]\nbeam-rust-client saved <id-or-name> [--ini <Beam.ini> | --profile <file>]\nbeam-rust-client apps <id-or-name> [--ini <Beam.ini> | --profile <file>]";
#[cfg(windows)]
const IMPORT_USAGE: &str =
    "beam-rust-client import-profile <id-or-name> <output-file> [--ini <Beam.ini>]";

#[derive(Clone, Copy)]
enum ProfileSource<'a> {
    Qt(Option<&'a Path>),
    #[cfg(windows)]
    Native(&'a Path),
}

impl ProfileSource<'_> {
    #[cfg(all(windows, feature = "viewer"))]
    fn append_args(self, command: &mut std::process::Command) {
        match self {
            Self::Qt(Some(path)) => {
                command.arg("--ini").arg(path);
            }
            Self::Qt(None) => {}
            Self::Native(path) => {
                command.arg("--profile").arg(path);
            }
        }
    }

    fn load(self, selector: &str) -> Result<profiles::SavedConnection> {
        match self {
            Self::Qt(ini) => profiles::load(ini, selector),
            #[cfg(windows)]
            Self::Native(path) => native_profile::load(path, Some(selector)),
        }
    }
}

async fn probe_saved(selector: &str, source: ProfileSource<'_>) -> Result<VerifiedHost> {
    verify_profile(&source.load(selector)?).await
}

async fn verify_profile(profile: &profiles::SavedConnection) -> Result<VerifiedHost> {
    let pin = profile.host.server_pin.as_deref().ok_or_else(|| {
        Error::new(
            ErrorKind::InvalidData,
            "В профиле отсутствует сертификат сервера",
        )
    })?;
    beam_client_core::net::verify_profile(
        &profile.host.id,
        &profile.host.routes,
        beam_client_core::credentials::CredentialRef {
            server_pin: pin,
            client_id: &profile.client_id,
            client_cert: &profile.client_cert,
            client_key: &profile.client_key,
        },
    )
    .await
}

fn print_profiles(ini: Option<&Path>) -> Result<()> {
    let hosts = profiles::list(ini)?;
    if hosts.is_empty() {
        println!("Сохранённых хостов нет");
    }
    for host in hosts {
        let status = if host.server_pin.is_some() {
            "есть сертификат"
        } else {
            "требуется сопряжение"
        };
        println!("{:?}  {:?}  {status}", host.id, host.name);
    }
    Ok(())
}

fn print_info(info: ServerInfo, paired: bool, elapsed: Duration) {
    println!("Хост {:?}", info.hostname);
    if paired {
        println!("ID подтверждённого хоста {:?}", info.uniqueid);
        println!("Сопряжение подтверждено");
    } else {
        println!("ID из HTTP-ответа {:?}", info.uniqueid);
    }
    if let Some(port) = info.https_port {
        println!("Порт HTTPS {port}");
    }
    if let Some(version) = info.beam_version {
        println!("Версия Beam {:?}", version);
    }
    if info.discovery_only == Some(1) {
        println!("Доступна проверка адреса");
    }
    println!("Ответ за {} мс", elapsed.as_millis());
}

fn print_apps(apps: Vec<applist::App>) {
    if apps.is_empty() {
        println!("Доступных экранов и приложений нет");
    }
    for app in apps {
        let hdr = if app.hdr == 1 { " · HDR" } else { "" };
        if app.virtual_display == 1 {
            println!("{}  {:?} · виртуальный экран{hdr}", app.id, app.title);
        } else if let Some(number) = app.number {
            let name = if app.display_name.is_empty() {
                &app.title
            } else {
                &app.display_name
            };
            let primary = if app.primary == 1 {
                " · основной"
            } else {
                ""
            };
            println!(
                "{}  Экран {number} {:?} · {}×{} · {} Гц · ({}, {}){primary}{hdr}",
                app.id, name, app.width, app.height, app.refresh, app.x, app.y
            );
        } else {
            println!("{}  {:?}{hdr}", app.id, app.title);
        }
    }
}

async fn run() -> Result<()> {
    let args: Vec<_> = env::args().skip(1).collect();
    let start = Instant::now();
    match args.as_slice() {
        #[cfg(all(windows, feature = "viewer", not(feature = "native-ui")))]
        [] => launcher::run()?,
        #[cfg(all(windows, feature = "native-ui"))]
        [] => launcher::run_native()?,
        #[cfg(all(windows, feature = "native-ui"))]
        [flag] if flag == "--classic" => launcher::run()?,
        #[cfg(all(windows, feature = "native-ui"))]
        [flag] if flag == "--native-ui" => launcher::run_native()?,
        [flag] if flag == "--version" => println!("beam-rust-client {}", env!("CARGO_PKG_VERSION")),
        [flag] if flag == "--help" => {
            println!("{USAGE}");
            #[cfg(all(windows, feature = "native-ui"))]
            println!("beam-rust-client --native-ui");
            #[cfg(windows)]
            println!("{IMPORT_USAGE}");
            #[cfg(feature = "video-probe")]
            println!("{}", video_probe::USAGE);
            #[cfg(feature = "viewer")]
            println!("{}", video_probe::VIEW_USAGE);
            #[cfg(all(windows, feature = "viewer"))]
            println!(
                "{}\nbeam-rust-client discover\nbeam-rust-client check-updates",
                enroll::USAGE
            );
        }
        #[cfg(all(windows, feature = "viewer"))]
        [command] if command == "discover" => {
            for host in discovery::find().await? {
                println!("{}  {}  {:?}", host.id, host.address, host.name);
            }
        }
        #[cfg(all(windows, feature = "viewer"))]
        [command] if command == "check-updates" => {
            if let Some(release) = updates::check()? {
                println!("Доступно обновление Beam {}", release.version);
            } else {
                println!("Подходящих обновлений Beam нет");
            }
        }
        #[cfg(all(windows, feature = "viewer"))]
        [command, rest @ ..] if command == "pair" => enroll::command(rest).await?,
        #[cfg(feature = "video-probe")]
        [command, rest @ ..] if command == "video-probe" => {
            video_probe::run(rest, video_probe::Command::Probe).await?;
        }
        #[cfg(feature = "viewer")]
        [command, rest @ ..] if command == "view" => {
            video_probe::run(rest, video_probe::Command::View).await?;
        }
        [command] if command == "profiles" => print_profiles(None)?,
        [command, option, ini] if command == "profiles" && option == "--ini" => {
            print_profiles(Some(Path::new(ini)))?;
        }
        #[cfg(windows)]
        [command, selector, output, rest @ ..] if command == "import-profile" => {
            let ini = match rest {
                [] => None,
                [option, file] if option == "--ini" => Some(Path::new(file)),
                _ => return Err(Error::new(ErrorKind::InvalidInput, IMPORT_USAGE).into()),
            };
            let profile = profiles::load(ini, selector)?;
            let host = verify_profile(&profile).await?;
            native_profile::save(Path::new(output), profile)?;
            println!("Защищённый профиль {:?} сохранён", host.info.hostname);
        }
        [command, selector, rest @ ..] if matches!(command.as_str(), "saved" | "apps") => {
            let source = match rest {
                [] => ProfileSource::Qt(None),
                [option, file] if option == "--ini" => ProfileSource::Qt(Some(Path::new(file))),
                #[cfg(windows)]
                [option, file] if option == "--profile" => ProfileSource::Native(Path::new(file)),
                _ => return Err(Error::new(ErrorKind::InvalidInput, USAGE).into()),
            };
            let host = probe_saved(selector, source).await?;
            if command == "apps" {
                print_apps(host.apps().await?);
            } else {
                print_info(host.info, true, start.elapsed());
                println!("Адрес HTTPS {}", host.route);
            }
        }
        [host] => print_info(probe(host).await?, false, start.elapsed()),
        [command, host, pin, cert, key, id] if command == "paired" => {
            let info =
                probe_paired(host, Path::new(pin), Path::new(cert), Path::new(key), id).await?;
            print_info(info, true, start.elapsed());
        }
        _ => return Err(Error::new(ErrorKind::InvalidInput, USAGE).into()),
    }
    Ok(())
}

#[tokio::main(flavor = "current_thread")]
async fn main() -> ExitCode {
    #[cfg(all(windows, feature = "native-ui"))]
    if std::env::args_os()
        .nth(1)
        .is_some_and(|arg| arg != "--native-ui" && arg != "--classic")
    {
        use windows_sys::Win32::{
            Foundation::INVALID_HANDLE_VALUE,
            System::Console::{
                ATTACH_PARENT_PROCESS, AttachConsole, GetStdHandle, STD_ERROR_HANDLE,
            },
        };
        // GUI launches have no console. CLI callers keep their redirected
        // handles or use the console they already launched Beam from.
        unsafe {
            let handle = GetStdHandle(STD_ERROR_HANDLE);
            if handle.is_null() || handle == INVALID_HANDLE_VALUE {
                AttachConsole(ATTACH_PARENT_PROCESS);
            }
        }
    }
    #[cfg(windows)]
    diagnostics::install_panic_hook();
    #[cfg(all(windows, feature = "viewer"))]
    let _active_profile = active_profiles::on_start();
    match run().await {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("Beam Rust: {error}");
            ExitCode::FAILURE
        }
    }
}
