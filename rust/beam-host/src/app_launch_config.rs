use std::{borrow::Cow, ffi::c_void, io, path::Path, slice};

use serde_json::{Map, Value};

use crate::{
    app_config,
    server_info::{Output, Text},
};

type Bytes<'a> = Cow<'a, [u8]>;
type Lookup<'a> = dyn Fn(&[u8]) -> io::Result<Vec<u8>> + 'a;

const ELEVATED: u32 = 1 << 0;
const AUTO_DETACH: u32 = 1 << 1;
const WAIT_ALL: u32 = 1 << 2;
const VIRTUAL_DISPLAY: u32 = 1 << 3;
const APP_IDENTITY: u32 = 1 << 4;
const PER_CLIENT_IDENTITY: u32 = 1 << 5;
const CLIENT_COMMANDS: u32 = 1 << 6;
const TERMINATE_ON_PAUSE: u32 = 1 << 7;

fn invalid(field: &str) -> io::Error {
    io::Error::new(
        io::ErrorKind::InvalidData,
        format!("Invalid application field: {field}"),
    )
}

fn string<'a>(object: &'a Map<String, Value>, key: &str) -> io::Result<&'a str> {
    object
        .get(key)
        .map_or(Ok(""), |value| value.as_str().ok_or_else(|| invalid(key)))
}

fn flag(object: &Map<String, Value>, key: &str, default: bool) -> io::Result<bool> {
    object.get(key).map_or(Ok(default), |value| {
        value.as_bool().ok_or_else(|| invalid(key))
    })
}

fn number(object: &Map<String, Value>, key: &str, default: i32) -> io::Result<i32> {
    let Some(value) = object.get(key) else {
        return Ok(default);
    };
    if let Some(value) = value.as_i64() {
        return Ok(value as i32);
    }
    if let Some(value) = value.as_u64() {
        return Ok(value as i32);
    }
    value
        .as_f64()
        .map(|value| value as i32)
        .ok_or_else(|| invalid(key))
}

fn array<'a>(object: &'a Map<String, Value>, key: &str) -> &'a [Value] {
    object
        .get(key)
        .and_then(Value::as_array)
        .map_or(&[], Vec::as_slice)
}

fn close_variable(text: &[u8], start: usize) -> io::Result<usize> {
    let mut depth = 1;
    for (offset, byte) in text[start..].iter().enumerate() {
        match byte {
            b'(' => depth += 1,
            b')' => {
                depth -= 1;
                if depth == 0 {
                    return Ok(start + offset);
                }
            }
            _ => {}
        }
    }
    Err(invalid("unclosed $(variable) reference"))
}

fn expand<'a>(text: &'a [u8], lookup: &Lookup<'_>) -> io::Result<Bytes<'a>> {
    if !text.contains(&b'$') {
        return Ok(Cow::Borrowed(text));
    }
    let mut expanded = Vec::with_capacity(text.len());
    let mut offset = 0;
    while let Some(dollar) = text[offset..].iter().position(|byte| *byte == b'$') {
        let dollar = offset + dollar;
        expanded.extend_from_slice(&text[offset..dollar]);
        offset = dollar + 1;
        match text.get(offset) {
            Some(b'$') => {
                expanded.push(b'$');
                offset += 1;
            }
            Some(b'(') => {
                let start = offset + 1;
                let end = close_variable(text, start)?;
                expanded.extend(lookup(&text[start..end])?);
                offset = end + 1;
            }
            _ => expanded.push(b'$'),
        }
    }
    expanded.extend_from_slice(&text[offset..]);
    Ok(Cow::Owned(expanded))
}

#[derive(Clone, Copy)]
#[repr(C)]
struct List<T> {
    data: *const T,
    len: usize,
}

impl<T> List<T> {
    fn new(items: &[T]) -> Self {
        Self {
            data: items.as_ptr(),
            len: items.len(),
        }
    }

    unsafe fn items(&self) -> &[T] {
        if self.len == 0 {
            &[]
        } else {
            unsafe { slice::from_raw_parts(self.data, self.len) }
        }
    }
}

#[repr(C)]
struct HookView {
    run: Text,
    undo: Text,
    elevated: bool,
}

struct Hook<'a> {
    run: Bytes<'a>,
    undo: Bytes<'a>,
    elevated: bool,
}

impl Hook<'_> {
    fn view(&self) -> HookView {
        HookView {
            run: Text::view(&self.run),
            undo: Text::view(&self.undo),
            elevated: self.elevated,
        }
    }
}

fn hooks<'a>(
    application: &'a Map<String, Value>,
    key: &str,
    exclude: &str,
    global: &'a [HookView],
    lookup: &Lookup<'_>,
) -> io::Result<Vec<Hook<'a>>> {
    let mut result = Vec::new();
    if !flag(application, exclude, false)? {
        for hook in global {
            result.push(Hook {
                run: expand(unsafe { hook.run.bytes() }, lookup)?,
                undo: expand(unsafe { hook.undo.bytes() }, lookup)?,
                elevated: hook.elevated,
            });
        }
    }
    for hook in array(application, key) {
        let hook = hook.as_object().ok_or_else(|| invalid(key))?;
        result.push(Hook {
            run: expand(string(hook, "do")?.as_bytes(), lookup)?,
            undo: expand(string(hook, "undo")?.as_bytes(), lookup)?,
            elevated: flag(hook, "elevated", false)?,
        });
    }
    Ok(result)
}

#[repr(C)]
struct AppView {
    uuid: Text,
    name: Text,
    command: Text,
    directory: Text,
    output: Text,
    image: Text,
    gamepad: Text,
    prep: List<HookView>,
    state: List<HookView>,
    detached: List<Text>,
    flags: u32,
    scale: i32,
    exit_timeout: i32,
}

struct App<'a> {
    uuid: &'a str,
    name: Bytes<'a>,
    command: Bytes<'a>,
    directory: Bytes<'a>,
    output: Bytes<'a>,
    image: Bytes<'a>,
    gamepad: &'a str,
    prep: Vec<Hook<'a>>,
    state: Vec<Hook<'a>>,
    detached: Vec<Bytes<'a>>,
    flags: u32,
    scale: i32,
    exit_timeout: i32,
}

impl<'a> App<'a> {
    fn prepare(
        value: &'a Value,
        prep: &'a [HookView],
        state: &'a [HookView],
        lookup: &Lookup<'_>,
    ) -> io::Result<Self> {
        let object = value.as_object().ok_or_else(|| invalid("apps"))?;
        let uuid = object
            .get("uuid")
            .and_then(Value::as_str)
            .ok_or_else(|| invalid("uuid"))?;
        let expand_field = |key| expand(string(object, key)?.as_bytes(), lookup);
        let mut directory = expand_field("working-dir")?;
        if cfg!(windows) && object.contains_key("working-dir") {
            let directory = directory.to_mut();
            directory.retain(|byte| *byte != b'"');
            directory.push(b'\\');
        }
        let mut flags = 0;
        for (key, bit, default) in [
            ("elevated", ELEVATED, false),
            ("auto-detach", AUTO_DETACH, true),
            ("wait-all", WAIT_ALL, true),
            ("virtual-display", VIRTUAL_DISPLAY, false),
            ("use-app-identity", APP_IDENTITY, false),
            ("per-client-app-identity", PER_CLIENT_IDENTITY, false),
            ("allow-client-commands", CLIENT_COMMANDS, true),
            ("terminate-on-pause", TERMINATE_ON_PAUSE, false),
        ] {
            flags |= bit * u32::from(flag(object, key, default)?);
        }
        Ok(Self {
            uuid,
            name: expand_field("name")?,
            command: expand_field("cmd")?,
            directory,
            output: expand_field("output")?,
            image: expand_field("image-path")?,
            gamepad: string(object, "gamepad")?,
            prep: hooks(object, "prep-cmd", "exclude-global-prep-cmd", prep, lookup)?,
            state: hooks(
                object,
                "state-cmd",
                "exclude-global-state-cmd",
                state,
                lookup,
            )?,
            detached: array(object, "detached")
                .iter()
                .map(|item| {
                    expand(
                        item.as_str().ok_or_else(|| invalid("detached"))?.as_bytes(),
                        lookup,
                    )
                })
                .collect::<io::Result<_>>()?,
            flags,
            scale: number(object, "scale-factor", 100)?,
            exit_timeout: number(object, "exit-timeout", 5)?,
        })
    }

    fn visit(
        &self,
        context: *mut c_void,
        callback: unsafe extern "C" fn(*mut c_void, &AppView) -> bool,
    ) -> bool {
        let prep: Vec<_> = self.prep.iter().map(Hook::view).collect();
        let state: Vec<_> = self.state.iter().map(Hook::view).collect();
        let detached: Vec<_> = self
            .detached
            .iter()
            .map(|bytes| Text::view(bytes))
            .collect();
        unsafe {
            callback(
                context,
                &AppView {
                    uuid: Text::view(self.uuid.as_bytes()),
                    name: Text::view(&self.name),
                    command: Text::view(&self.command),
                    directory: Text::view(&self.directory),
                    output: Text::view(&self.output),
                    image: Text::view(&self.image),
                    gamepad: Text::view(self.gamepad.as_bytes()),
                    prep: List::new(&prep),
                    state: List::new(&state),
                    detached: List::new(&detached),
                    flags: self.flags,
                    scale: self.scale,
                    exit_timeout: self.exit_timeout,
                },
            )
        }
    }
}

type Variables<'a> = Vec<(&'a str, Bytes<'a>)>;

struct Catalogue<'a> {
    variables: Variables<'a>,
    apps: Vec<App<'a>>,
    warnings: Vec<io::Error>,
}

fn lookup_value(
    variables: &Variables<'_>,
    name: &[u8],
    lookup: &Lookup<'_>,
) -> io::Result<Vec<u8>> {
    let found = variables.iter().rev().find(|(key, _)| {
        if cfg!(windows) {
            key.as_bytes().eq_ignore_ascii_case(name)
        } else {
            key.as_bytes() == name
        }
    });
    found.map_or_else(|| lookup(name), |(_, value)| Ok(value.to_vec()))
}

fn prepare<'a>(
    document: &'a Map<String, Value>,
    prep: &'a [HookView],
    state: &'a [HookView],
    lookup: &Lookup<'_>,
) -> io::Result<Catalogue<'a>> {
    let mut variables = Variables::new();
    if let Some(env) = document.get("env").and_then(Value::as_object) {
        for (name, value) in env {
            let raw = value.as_str().ok_or_else(|| invalid("env"))?;
            let expanded = expand(raw.as_bytes(), &|name| {
                lookup_value(&variables, name, lookup)
            })?;
            variables.push((name, expanded));
        }
    }
    let mut apps = Vec::new();
    let mut warnings = Vec::new();
    for (index, app) in array(document, "apps").iter().enumerate() {
        match App::prepare(app, prep, state, &|name| {
            lookup_value(&variables, name, lookup)
        }) {
            Ok(app) => apps.push(app),
            Err(error) => warnings.push(io::Error::new(
                error.kind(),
                format!("Application {}: {error}", index + 1),
            )),
        }
    }
    Ok(Catalogue {
        variables,
        apps,
        warnings,
    })
}

#[repr(C)]
struct Callbacks {
    variable: unsafe extern "C" fn(*mut c_void, Text, *mut c_void, Output) -> bool,
    set_variable: unsafe extern "C" fn(*mut c_void, Text, Text) -> bool,
    app: unsafe extern "C" fn(*mut c_void, &AppView) -> bool,
    warning: Output,
}

unsafe extern "C" fn copy_bytes(output: *mut c_void, bytes: *const u8, len: usize) -> bool {
    if len != 0 {
        unsafe { &mut *output.cast::<Vec<u8>>() }
            .extend_from_slice(unsafe { slice::from_raw_parts(bytes, len) });
    }
    true
}

// Returns 1 for a complete catalogue, 0 for an unreadable document and -1
// if the catalogue cannot supply any usable applications or handoff failed.
// A malformed application does not prevent other valid apps from loading.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_app_launch_config(
    path: Text,
    prep: List<HookView>,
    state: List<HookView>,
    context: *mut c_void,
    callbacks: &Callbacks,
) -> i32 {
    let warn = |error: io::Error| {
        let text = error.to_string();
        unsafe { (callbacks.warning)(context, text.as_ptr(), text.len()) };
    };
    let Ok(path) = (unsafe { path.read() }) else {
        return 0;
    };
    let path = Path::new(path);
    let mut document = match app_config::load(path) {
        Ok(document) => document,
        Err(error) => {
            warn(error);
            return 0;
        }
    };
    let (prep, state) = unsafe { (prep.items(), state.items()) };
    let lookup = |name: &[u8]| {
        let mut result = Vec::new();
        if !unsafe {
            (callbacks.variable)(
                context,
                Text::view(name),
                (&mut result as *mut Vec<u8>).cast(),
                copy_bytes,
            )
        } {
            return Err(invalid("environment lookup"));
        }
        Ok(result)
    };
    let first = prepare(&document, prep, state, &lookup);
    let prepared = if first.as_ref().is_ok_and(|ready| ready.warnings.is_empty()) {
        first
    } else {
        drop(first);
        if let Err(error) = app_config::repair(path, &mut document) {
            warn(error);
        }
        prepare(&document, prep, state, &lookup)
    };
    let Catalogue {
        variables,
        apps,
        warnings,
    } = match prepared {
        Ok(prepared) => prepared,
        Err(error) => {
            warn(error);
            return -1;
        }
    };
    let no_valid_apps = apps.is_empty() && !warnings.is_empty();
    for warning in warnings {
        warn(warning);
    }
    if no_valid_apps {
        return -1;
    }
    for (name, value) in variables {
        if !unsafe {
            (callbacks.set_variable)(context, Text::view(name.as_bytes()), Text::view(&value))
        } {
            return -1;
        }
    }
    if !apps.iter().all(|app| app.visit(context, callbacks.app)) {
        return -1;
    }
    1
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn substitution_preserves_native_bytes_and_rejects_an_unclosed_variable() {
        let lookup = |name: &[u8]| {
            Ok(if name == b"VAR(x86)" {
                vec![0xe9]
            } else {
                Vec::new()
            })
        };
        assert_eq!(
            expand(b"$$(literal)$(VAR(x86))$(UNKNOWN) $suffix$", &lookup)
                .unwrap()
                .as_ref(),
            b"$(literal)\xe9 $suffix$"
        );
        assert!(expand(b"$(VAR(x86)", &lookup).is_err());
    }

    #[test]
    fn local_hooks_append_to_global_hooks_unless_explicitly_excluded() {
        let document = json!({
            "env": {"A": "parent", "B": "$(A)-child"},
            "apps": [{
                "uuid": "fixture",
                "state-cmd": [{"do": "$(B)", "undo": "local undo", "elevated": true}],
                "exclude-global-prep-cmd": true,
                "prep-cmd": [{"do": "local prep"}],
                "allow-client-commands": false,
                "exit-timeout": 7,
            }]
        });
        let global = [HookView {
            run: Text::view(b"global $(A)"),
            undo: Text::view(b"global undo"),
            elevated: false,
        }];
        let catalogue = prepare(document.as_object().unwrap(), &global, &global, &|_| {
            Ok(Vec::new())
        })
        .unwrap();
        assert!(catalogue.warnings.is_empty());
        let app = &catalogue.apps[0];
        assert_eq!(app.prep.len(), 1);
        assert_eq!(app.prep[0].run.as_ref(), b"local prep");
        assert_eq!(app.state.len(), 2);
        assert_eq!(app.state[0].run.as_ref(), b"global parent");
        assert_eq!(app.state[1].run.as_ref(), b"parent-child");
        assert!(app.state[1].elevated);
        assert_eq!(
            app.flags & (AUTO_DETACH | WAIT_ALL | CLIENT_COMMANDS),
            AUTO_DETACH | WAIT_ALL
        );
        assert_eq!(app.exit_timeout, 7);
    }
}
