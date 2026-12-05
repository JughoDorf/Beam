use std::io::{self, Write};

pub const ENV: &str = "BEAM_LAUNCH_PROGRESS";
pub const EXCLUSIVE_WINDOW_ENV: &str = "BEAM_EXCLUSIVE_WINDOW";
const PREFIX: &[u8] = b"\x1eBEAM/1 ";

#[derive(Clone, Copy, Default, PartialEq, Eq)]
#[repr(u8)]
pub enum Stage {
    #[default]
    Prepare,
    Verify,
    Launch,
    Video,
    Retry,
    Ready,
    Showing,
}

impl Stage {
    pub fn from_code(value: u8) -> Option<Self> {
        Some(match value {
            0 => Self::Prepare,
            1 => Self::Verify,
            2 => Self::Launch,
            3 => Self::Video,
            4 => Self::Retry,
            5 => Self::Ready,
            6 => Self::Showing,
            _ => return None,
        })
    }

    pub fn title(self) -> &'static str {
        match self {
            Self::Prepare => "Подготавливаем подключение…",
            Self::Verify => "Проверяем соединение с сервером…",
            Self::Launch => "Сервер запускает экран…",
            Self::Video => "Ожидаем первый кадр…",
            Self::Retry => "Восстановление соединения…",
            Self::Ready => "Сеанс запущен",
            Self::Showing => "Открываем окно сеанса…",
        }
    }
}

pub fn enabled() -> bool {
    std::env::var_os(ENV).is_some_and(|value| value == "1")
}

pub fn before_show() -> io::Result<()> {
    use std::io::Read;
    if exclusive_window() {
        report(Stage::Showing);
        let mut reply = [0];
        io::stdin().read_exact(&mut reply)?;
        if reply != [1] {
            return Err(io::Error::other("Главное окно Beam не удалось скрыть"));
        }
    }
    Ok(())
}

pub fn exclusive_window() -> bool {
    std::env::var_os(EXCLUSIVE_WINDOW_ENV).is_some_and(|value| value == "1")
}

pub fn report(stage: Stage) {
    let mut pipe = io::stderr().lock();
    let _ = pipe.write_all(PREFIX);
    let _ = pipe.write_all(&[b'0' + stage as u8, b'\n']);
    let _ = pipe.flush();
}

pub fn parse(line: &[u8]) -> Option<Stage> {
    let line = line.strip_suffix(b"\r").unwrap_or(line);
    let &[value] = line.strip_prefix(PREFIX)? else {
        return None;
    };
    Stage::from_code(value.checked_sub(b'0')?)
}
