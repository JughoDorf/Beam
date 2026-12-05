use std::{collections::HashMap, slice};

const EXACT: u8 = 0;
const OPTIONAL_SLASH: u8 = 1;
const DIRECTORY: u8 = 2;
const FALLBACK: u8 = 3;

#[derive(Default)]
struct MethodRoutes {
    exact: HashMap<Vec<u8>, usize>,
    directory: Vec<(Vec<u8>, usize)>,
    fallback: Option<usize>,
}

impl MethodRoutes {
    fn insert(&mut self, path: &[u8], kind: u8, handler: usize) -> bool {
        match kind {
            EXACT => {
                self.exact.insert(path.to_vec(), handler);
            }
            OPTIONAL_SLASH => {
                self.exact.insert(path.to_vec(), handler);
                let mut trailing = path.to_vec();
                trailing.push(b'/');
                self.exact.insert(trailing, handler);
            }
            DIRECTORY => {
                if let Some((_, current)) =
                    self.directory.iter_mut().find(|(prefix, _)| prefix == path)
                {
                    *current = handler;
                } else {
                    self.directory.push((path.to_vec(), handler));
                    self.directory
                        .sort_by_key(|(prefix, _)| std::cmp::Reverse(prefix.len()));
                }
            }
            FALLBACK => self.fallback = Some(handler),
            _ => return false,
        }
        true
    }

    fn find(&self, path: &[u8]) -> Option<usize> {
        self.exact
            .get(path)
            .copied()
            .or_else(|| {
                self.directory.iter().find_map(|(prefix, handler)| {
                    let children = path.strip_prefix(prefix.as_slice())?;
                    (!children.is_empty()).then_some(*handler)
                })
            })
            .or(self.fallback)
    }
}

#[derive(Default)]
struct RouteTable(HashMap<Vec<u8>, MethodRoutes>);

#[unsafe(no_mangle)]
extern "C" fn beam_http_routes_open() -> *mut RouteTable {
    Box::into_raw(Box::new(RouteTable::default()))
}

/// No other calls may use this handle when it is closed.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_http_routes_close(table: *mut RouteTable) {
    drop(unsafe { Box::from_raw(table) });
}

/// Routes are registered during startup before any request can query the table.
/// The input method and path are only borrowed for this call.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_http_routes_insert(
    table: &mut RouteTable,
    method: *const u8,
    method_len: usize,
    path: *const u8,
    path_len: usize,
    kind: u8,
    handler: usize,
) -> bool {
    let method = unsafe { slice::from_raw_parts(method, method_len) };
    let path = if path_len == 0 {
        &[]
    } else {
        unsafe { slice::from_raw_parts(path, path_len) }
    };
    table
        .0
        .entry(method.to_vec())
        .or_default()
        .insert(path, kind, handler)
}

/// The table is read-only while serving requests. Each input slice is borrowed
/// until this call returns.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_http_routes_find(
    table: *const RouteTable,
    method: *const u8,
    method_len: usize,
    path: *const u8,
    path_len: usize,
) -> usize {
    let Some(table) = (unsafe { table.as_ref() }) else {
        return usize::MAX;
    };
    let method = unsafe { slice::from_raw_parts(method, method_len) };
    let path = unsafe { slice::from_raw_parts(path, path_len) };
    table
        .0
        .get(method)
        .and_then(|routes| routes.find(path))
        .unwrap_or(usize::MAX)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn resolves_literal_optional_slash_and_nonempty_directory_paths() {
        let mut routes = MethodRoutes::default();
        routes.insert(b"/", 0, 1);
        routes.insert(b"/login", 1, 2);
        routes.insert(b"/assets/", 2, 3);
        routes.insert(b"/assets/icons/", 2, 4);
        routes.insert(b"/assets/icons/beam.svg", 0, 5);
        routes.insert(b"", 3, 6);
        for (path, handler) in [
            (&b"/"[..], 1),
            (b"/login", 2),
            (b"/login/", 2),
            (b"/assets/index.js", 3),
            (b"/assets/icons/gui.svg", 4),
            (b"/assets/icons/beam.svg", 5),
            (b"/assets/", 6),
            (b"/login//", 6),
        ] {
            assert_eq!(routes.find(path), Some(handler), "{path:?}");
        }
    }

    #[test]
    fn methods_and_ports_only_see_their_registered_routes() {
        let mut web = RouteTable::default();
        let mut alias = RouteTable::default();
        for (table, method, path, handler) in [
            (&mut web, &b"POST"[..], &b"/api/login"[..], 1),
            (&mut alias, b"GET", b"/serverinfo", 2),
        ] {
            assert!(unsafe {
                beam_http_routes_insert(
                    table,
                    method.as_ptr(),
                    method.len(),
                    path.as_ptr(),
                    path.len(),
                    0,
                    handler,
                )
            });
        }
        let find = |table, method: &[u8], path: &[u8]| unsafe {
            beam_http_routes_find(
                table,
                method.as_ptr(),
                method.len(),
                path.as_ptr(),
                path.len(),
            )
        };
        assert_eq!(find(&web, b"POST", b"/api/login"), 1);
        assert_eq!(find(&web, b"GET", b"/api/login"), usize::MAX);
        assert_eq!(find(&alias, b"POST", b"/api/login"), usize::MAX);
        assert_eq!(find(&alias, b"GET", b"/serverinfo"), 2);
    }
}
