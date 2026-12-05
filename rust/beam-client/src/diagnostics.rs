use std::{
    io,
    path::{Path, PathBuf},
};

pub fn write(kind: &str, body: &serde_json::Value) -> io::Result<PathBuf> {
    let local = std::env::var_os("LOCALAPPDATA")
        .map(PathBuf::from)
        .filter(|path| path.is_absolute())
        .ok_or_else(|| io::Error::other("Windows не предоставила LOCALAPPDATA"))?;
    let directory = local.join(Path::new("Beam/RustClient/diagnostics"));
    beam_client_core::diagnostics::write(&directory, kind, body)
}

pub fn failure(stage: &str, code: Option<i32>, reason: &str) {
    failure_details(stage, code, reason, serde_json::Value::Null);
}

pub fn failure_details(stage: &str, code: Option<i32>, reason: &str, state: serde_json::Value) {
    let _ = write(
        "failure",
        &serde_json::json!({
            "schema": 2, "client_version": env!("CARGO_PKG_VERSION"), "stage": stage,
            "code": code, "reason": reason, "state": state,
        }),
    );
}

pub fn install_panic_hook() {
    let previous = std::panic::take_hook();
    std::panic::set_hook(Box::new(move |details| {
        let current = std::thread::current();
        let _ = write(
            "panic",
            &serde_json::json!({
                "schema": 2, "client_version": env!("CARGO_PKG_VERSION"), "stage": "panic",
                "thread": current.name(), "reason": details.to_string(),
                "backtrace": std::backtrace::Backtrace::force_capture().to_string(),
            }),
        );
        previous(details);
    }));
}
