#[cfg(windows)]
mod windows;

#[cfg(windows)]
fn main() {
    if let Err(error) = windows::run() {
        std::process::exit(error.raw_os_error().unwrap_or(1));
    }
}

#[cfg(not(windows))]
fn main() {
    eprintln!("beam-service requires Windows");
    std::process::exit(1);
}
