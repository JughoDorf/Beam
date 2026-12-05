use beam_client_core::{
    credentials::PairedHost,
    pairing::{self, MAX_PASSWORD_BYTES},
};
use beam_protocol::Result;
use std::{
    env,
    io::{self, BufRead, Error, ErrorKind, IsTerminal, Read},
    path::Path,
};
use windows_sys::Win32::{
    Foundation::HANDLE,
    System::Console::{
        ENABLE_ECHO_INPUT, GetConsoleMode, GetStdHandle, STD_INPUT_HANDLE, SetConsoleMode,
    },
};
use zeroize::Zeroizing;

use crate::{
    native_profile,
    profiles::{Profile, SavedConnection},
};

pub(super) use beam_client_core::pairing::hex;
#[cfg(feature = "native-ui")]
pub use beam_client_core::pairing::new_pin;

pub const USAGE: &str =
    "beam-rust-client pair <host[:port]> <user> <output-file> [--password-stdin]";

pub async fn command(args: &[String]) -> Result<()> {
    let [host, user, output, rest @ ..] = args else {
        return Err(invalid(USAGE).into());
    };
    let stdin_mode = match rest {
        [] => false,
        [flag] if flag == "--password-stdin" => true,
        _ => return Err(invalid(USAGE).into()),
    };
    let path = Path::new(output);
    if path.try_exists()? {
        return Err(Error::new(ErrorKind::AlreadyExists, "Файл профиля уже существует").into());
    }
    let password = read_password(stdin_mode)?;
    let connection = pair(host, user, &password, None).await?;
    let name = connection.host.name.clone();
    native_profile::save(path, connection)?;
    println!("Сопряжение с {name:?} подтверждено");
    Ok(())
}

fn device_name() -> String {
    env::var("COMPUTERNAME").unwrap_or_else(|_| "Beam".to_owned())
}

pub async fn pair(
    address: &str,
    user: &str,
    password: &str,
    expected_host: Option<&str>,
) -> Result<SavedConnection> {
    pairing::pair(address, user, password, expected_host, &device_name())
        .await
        .map(saved)
}

#[cfg(feature = "native-ui")]
pub async fn pair_pin(
    address: &str,
    pin: &str,
    expected_host: Option<&str>,
) -> Result<SavedConnection> {
    pairing::pair_pin(address, pin, expected_host, &device_name())
        .await
        .map(saved)
}

fn saved(paired: PairedHost) -> SavedConnection {
    let PairedHost {
        id,
        name,
        routes,
        credentials,
        ..
    } = paired;
    SavedConnection {
        host: Profile {
            id,
            name,
            routes,
            server_pin: Some(credentials.server_pin),
            beam_id: None,
            beam_invitation: None,
        },
        client_id: credentials.client_id,
        client_cert: credentials.client_cert,
        client_key: credentials.client_key,
    }
}

fn invalid(message: &str) -> Error {
    Error::new(ErrorKind::InvalidInput, message)
}

struct ConsoleEcho(HANDLE, u32);

impl Drop for ConsoleEcho {
    fn drop(&mut self) {
        unsafe {
            SetConsoleMode(self.0, self.1);
        }
    }
}

fn read_password(stdin_mode: bool) -> Result<Zeroizing<String>> {
    let stdin = io::stdin();
    let echo = if stdin_mode {
        None
    } else {
        if !stdin.is_terminal() {
            return Err(invalid("Для чтения пароля из канала укажите --password-stdin").into());
        }
        let input = unsafe { GetStdHandle(STD_INPUT_HANDLE) };
        let mut mode = 0;
        if unsafe { GetConsoleMode(input, &mut mode) } == 0
            || unsafe { SetConsoleMode(input, mode & !ENABLE_ECHO_INPUT) } == 0
        {
            return Err(Error::last_os_error().into());
        }
        eprintln!("Введите пароль Beam и нажмите Enter.");
        Some(ConsoleEcho(input, mode))
    };
    let mut password = Zeroizing::new(String::new());
    stdin
        .lock()
        .take(MAX_PASSWORD_BYTES + 2)
        .read_line(&mut password)?;
    if echo.is_some() {
        eprintln!();
    }
    drop(echo);
    if password.ends_with('\n') {
        password.pop();
        if password.ends_with('\r') {
            password.pop();
        }
    }
    if password.is_empty() || password.len() as u64 > MAX_PASSWORD_BYTES {
        return Err(invalid("Некорректный пароль Beam").into());
    }
    Ok(password)
}
