use std::{
    collections::{HashMap, VecDeque},
    ffi::c_void,
    fs,
    io::{self, Error, ErrorKind},
    path::Path,
    sync::Mutex,
};

use ring::rand::{SecureRandom, SystemRandom};
use serde_json::{Map, Value};

use crate::{
    server_info::{Output, Text},
    state_file,
};

const VERSION: u32 = 2;
static EDIT: Mutex<()> = Mutex::new(());

fn invalid(message: &'static str) -> Error {
    Error::new(ErrorKind::InvalidData, message)
}

fn uuid() -> io::Result<String> {
    let mut random = [0; 16];
    SystemRandom::new()
        .fill(&mut random)
        .map_err(|_| Error::other("Could not generate an application UUID"))?;
    random[6] = (random[6] & 0x0f) | 0x40;
    random[8] = (random[8] & 0x3f) | 0x80;
    let hex = format!("{:032x}", u128::from_be_bytes(random));
    Ok(format!(
        "{}-{}-{}-{}-{}",
        &hex[..8],
        &hex[8..12],
        &hex[12..16],
        &hex[16..20],
        &hex[20..]
    ))
}

fn catalogue(document: &mut Map<String, Value>) -> io::Result<&mut Vec<Value>> {
    document
        .entry("apps")
        .or_insert_with(|| Value::Array(Vec::new()))
        .as_array_mut()
        .ok_or_else(|| invalid("'apps' in file is not an array"))
}

fn application_id(app: &Map<String, Value>) -> io::Result<Option<&str>> {
    app.get("uuid")
        .map(|value| {
            value
                .as_str()
                .ok_or_else(|| invalid("Invalid application UUID"))
        })
        .transpose()
        .map(|uuid| uuid.filter(|id| !id.is_empty()))
}

fn assign_ids(apps: &mut [Value]) -> io::Result<()> {
    for app in apps {
        let app = app
            .as_object_mut()
            .ok_or_else(|| invalid("Invalid application entry"))?;
        if application_id(app)?.is_none() {
            app.insert("uuid".into(), Value::String(uuid()?));
            app.remove("launching");
        }
    }
    Ok(())
}

fn legacy_flag(value: &Value) -> bool {
    let on = |text: &str| {
        ["true", "on", "yes"]
            .iter()
            .any(|value| text.eq_ignore_ascii_case(value))
    };
    match value {
        Value::Bool(flag) => *flag,
        Value::String(text) => on(text),
        Value::Array(items) => items.first().and_then(Value::as_str).is_some_and(on),
        Value::Number(number) => number.as_f64().is_some_and(|number| number != 0.0),
        Value::Object(object) => !object.is_empty(),
        Value::Null => false,
    }
}

fn legacy_integer(text: &str) -> io::Result<i32> {
    let text = text.trim_start_matches(|c: char| c.is_ascii_whitespace());
    let sign = usize::from(text.starts_with(['-', '+']));
    let digits = text.as_bytes()[sign..]
        .iter()
        .take_while(|c| c.is_ascii_digit())
        .count();
    text[..sign + digits]
        .parse()
        .map_err(|_| invalid("Invalid legacy application number"))
}

fn migrate(document: &mut Map<String, Value>, repair: bool) -> io::Result<bool> {
    let version = match document.get("version") {
        None => 1.0,
        Some(value) => value
            .as_f64()
            .ok_or_else(|| invalid("Invalid application file version"))?,
    };
    if version >= f64::from(VERSION) && !(repair && version == f64::from(VERSION)) {
        return Ok(false);
    }

    let apps = catalogue(document)?;
    assign_ids(apps)?;
    for app in apps {
        let app = app.as_object_mut().expect("application objects checked");
        for key in [
            "allow-client-commands",
            "exclude-global-prep-cmd",
            "elevated",
            "auto-detach",
            "wait-all",
            "use-app-identity",
            "per-client-app-identity",
            "virtual-display",
        ] {
            if let Some(value) = app.get_mut(key) {
                *value = Value::Bool(legacy_flag(value));
            }
        }
        for key in ["exit-timeout", "scale-factor"] {
            if let Some(value) = app.get_mut(key)
                && let Some(text) = value.as_str()
            {
                *value = legacy_integer(text)?.into();
            }
        }
        if let Some(commands) = app.get_mut("prep-cmd").and_then(Value::as_array_mut) {
            for command in commands {
                if let Some(value) = command.get_mut("elevated")
                    && let Some(text) = value.as_str()
                {
                    *value = Value::Bool(text == "true");
                }
            }
        }
    }
    document.insert("version".into(), VERSION.into());
    Ok(true)
}

fn save(document: &mut Map<String, Value>, mut app: Map<String, Value>) -> io::Result<()> {
    let id = application_id(&app)?
        .map(str::to_owned)
        .map_or_else(uuid, Ok)?;
    app.insert("uuid".into(), Value::String(id.clone()));
    for key in ["prep-cmd", "detached"] {
        if app.get(key).is_some_and(|value| {
            value.is_null()
                || value.as_array().is_some_and(Vec::is_empty)
                || value.as_object().is_some_and(Map::is_empty)
        }) {
            app.remove(key);
        }
    }
    app.remove("launching");
    app.remove("index");
    let apps = catalogue(document)?;
    assign_ids(apps)?;
    let app = Value::Object(app);
    if let Some(existing) = apps
        .iter_mut()
        .find(|app| app["uuid"].as_str() == Some(id.as_str()))
    {
        *existing = app;
    } else {
        apps.push(app);
    }
    Ok(())
}

fn reorder(document: &mut Map<String, Value>, input: &Map<String, Value>) -> io::Result<()> {
    let order = input
        .get("order")
        .and_then(Value::as_array)
        .ok_or_else(|| invalid("Missing or invalid 'order' array in request body"))?;
    let apps = catalogue(document)?;
    let positions = {
        let mut positions = HashMap::<_, VecDeque<_>>::new();
        for (index, app) in apps.iter().enumerate() {
            if let Some(id) = app["uuid"].as_str() {
                positions.entry(id).or_default().push_back(index);
            }
        }
        order
            .iter()
            .filter_map(Value::as_str)
            .filter_map(|id| positions.get_mut(id)?.pop_front())
            .collect::<Vec<_>>()
    };
    let mut remaining = std::mem::take(apps)
        .into_iter()
        .map(Some)
        .collect::<Vec<_>>();
    for index in positions {
        apps.extend(remaining[index].take());
    }
    apps.extend(remaining.into_iter().flatten());
    Ok(())
}

fn delete(document: &mut Map<String, Value>, input: &Map<String, Value>) -> io::Result<()> {
    let id = input
        .get("uuid")
        .and_then(Value::as_str)
        .ok_or_else(|| invalid("Missing or invalid uuid in request body"))?;
    if document.contains_key("apps") {
        let apps = catalogue(document)?;
        for app in apps.iter() {
            application_id(
                app.as_object()
                    .ok_or_else(|| invalid("Invalid application entry"))?,
            )?;
        }
        apps.retain(|app| app["uuid"].as_str().unwrap_or_default() != id);
    }
    Ok(())
}

fn read(path: &Path) -> io::Result<Map<String, Value>> {
    let bytes = fs::read(path)?;
    Ok(serde_json::from_slice(
        bytes.strip_prefix(b"\xef\xbb\xbf").unwrap_or(&bytes),
    )?)
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Operation {
    Read,
    Save,
    Reorder,
    Delete,
}

pub(super) fn load(path: &Path) -> io::Result<Map<String, Value>> {
    let _edit = EDIT
        .lock()
        .map_err(|_| Error::other("Application file lock failed"))?;
    let mut document = read(path)?;
    if migrate(&mut document, false)?
        && let Err(error) = state_file::persist(path, &document)
    {
        // Keep usable legacy settings when the installation is read-only.
        eprintln!("Could not save migrated applications: {error}");
    }
    Ok(document)
}

pub(super) fn repair(path: &Path, document: &mut Map<String, Value>) -> io::Result<()> {
    let _edit = EDIT
        .lock()
        .map_err(|_| Error::other("Application file lock failed"))?;
    let original = read(path)?;
    let mut normalized = original.clone();
    if migrate(&mut normalized, true)? && normalized != original {
        state_file::persist(path, &normalized)?;
    }
    *document = normalized;
    Ok(())
}

fn run(path: &Path, operation: Operation, payload: &[u8]) -> io::Result<Option<Vec<u8>>> {
    use Operation::*;
    if operation == Read {
        let mut document = read(path)?;
        let metadata: Map<String, Value> = serde_json::from_slice(payload)?;
        document.extend(metadata);
        return Ok(Some(serde_json::to_vec(&document)?));
    }
    match operation {
        Save | Reorder | Delete => {
            let _edit = EDIT
                .lock()
                .map_err(|_| Error::other("Application file lock failed"))?;
            let mut document = read(path)?;
            let input = serde_json::from_slice(payload)?;
            match operation {
                Save => save(&mut document, input)?,
                Reorder => reorder(&mut document, &input)?,
                _ => delete(&mut document, &input)?,
            }
            state_file::persist(path, &document)?;
            Ok(None)
        }
        Read => unreachable!("read does not acquire the edit lock"),
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_app_config(
    path: Text,
    operation: u32,
    payload: Text,
    context: *mut c_void,
    output: Output,
) -> bool {
    let result = (|| {
        let operation = match operation {
            0 => Operation::Read,
            2 => Operation::Save,
            3 => Operation::Reorder,
            4 => Operation::Delete,
            _ => return Err(invalid("Invalid application file operation")),
        };
        let path = unsafe { path.read() }.map_err(Error::other)?;
        run(Path::new(path), operation, unsafe { payload.bytes() })
    })();
    match result {
        Ok(Some(document)) => unsafe { output(context, document.as_ptr(), document.len()) },
        Ok(None) => true,
        Err(error) => {
            let text = error.to_string();
            unsafe { output(context, text.as_ptr(), text.len()) };
            false
        }
    }
}
