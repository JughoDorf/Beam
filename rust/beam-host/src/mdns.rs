use std::{
    ffi::c_void,
    mem,
    ptr::{self, NonNull},
    sync::{OnceLock, mpsc},
};
use windows_sys::Win32::{
    Foundation::{ERROR_INVALID_DATA, ERROR_PROC_NOT_FOUND, ERROR_SUCCESS, FreeLibrary},
    NetworkManagement::Dns::{
        DNS_QUERY_REQUEST_VERSION1, DNS_SERVICE_CANCEL, DNS_SERVICE_INSTANCE,
        DNS_SERVICE_REGISTER_REQUEST,
    },
    System::LibraryLoader::{GetProcAddress, LOAD_LIBRARY_SEARCH_SYSTEM32, LoadLibraryExW},
};

const DNS_REQUEST_PENDING: u32 = 9506;
type Change =
    unsafe extern "system" fn(*const DNS_SERVICE_REGISTER_REQUEST, *mut DNS_SERVICE_CANCEL) -> u32;
type Free = unsafe extern "system" fn(*const DNS_SERVICE_INSTANCE);
type Completed = (u32, usize);

struct Api {
    register: Change,
    deregister: Change,
    free: Free,
}

static DNS: OnceLock<Option<Api>> = OnceLock::new();

impl Api {
    fn load() -> Option<Self> {
        let name: Vec<u16> = "dnsapi.dll\0".encode_utf16().collect();
        let module =
            unsafe { LoadLibraryExW(name.as_ptr(), ptr::null_mut(), LOAD_LIBRARY_SEARCH_SYSTEM32) };
        if module.is_null() {
            return None;
        }
        macro_rules! import {
            ($name:literal, $ty:ty) => {
                unsafe {
                    let address = GetProcAddress(module, $name.as_ptr().cast())?;
                    mem::transmute::<unsafe extern "system" fn() -> isize, $ty>(address)
                }
            };
        }
        let loaded = (|| {
            Some(Self {
                register: import!(c"DnsServiceRegister", Change),
                deregister: import!(c"DnsServiceDeRegister", Change),
                free: import!(c"DnsServiceFreeInstance", Free),
            })
        })();
        if loaded.is_none() {
            unsafe { FreeLibrary(module) };
        }
        // The successful import lives for the process. The DNS thread may
        // still be returning through that DLL when a callback wakes the host.
        loaded
    }
}

unsafe extern "system" fn completed(
    status: u32,
    context: *const c_void,
    instance: *const DNS_SERVICE_INSTANCE,
) {
    // A pending operation invokes this callback once and transfers this box.
    let sender = unsafe { Box::from_raw(context.cast_mut().cast::<mpsc::Sender<Completed>>()) };
    let _ = sender.send((status, instance as usize));
}

fn change(
    action: Change,
    instance: *mut DNS_SERVICE_INSTANCE,
    interface: u32,
) -> Result<(u32, *const DNS_SERVICE_INSTANCE), u32> {
    let (send, receive) = mpsc::channel::<Completed>();
    let context = Box::into_raw(Box::new(send));
    let request = DNS_SERVICE_REGISTER_REQUEST {
        Version: DNS_QUERY_REQUEST_VERSION1,
        InterfaceIndex: interface,
        pServiceInstance: instance,
        pRegisterCompletionCallback: Some(completed),
        pQueryContext: context.cast(),
        ..Default::default()
    };
    // Use the platform's completion. The server invokes registration on its
    // existing background task. The request lives through that completion.
    let status = unsafe { action(&request, ptr::null_mut()) };
    if status != DNS_REQUEST_PENDING {
        unsafe { drop(Box::from_raw(context)) };
        return Err(status);
    }
    let (status, instance) = receive.recv().map_err(|_| ERROR_INVALID_DATA)?;
    Ok((status, instance as *const DNS_SERVICE_INSTANCE))
}

struct Registration {
    api: &'static Api,
    instance: NonNull<DNS_SERVICE_INSTANCE>,
    interface: u32,
}

impl Registration {
    fn register(
        api: &'static Api,
        service_name: *mut u16,
        hostname: *mut u16,
        port: u16,
        interface: u32,
    ) -> Result<Self, u32> {
        // Keep the empty TXT record used by Beam's Windows publisher.
        let (mut keys, mut values) = ([ptr::null_mut()], [ptr::null_mut()]);
        let mut instance = DNS_SERVICE_INSTANCE {
            pszInstanceName: service_name,
            pszHostName: hostname,
            wPort: port,
            dwPropertyCount: 1,
            keys: keys.as_mut_ptr(),
            values: values.as_mut_ptr(),
            ..Default::default()
        };
        let (status, registered) = change(api.register, &mut instance, interface)?;
        if status != ERROR_SUCCESS {
            if !registered.is_null() {
                unsafe { (api.free)(registered) };
            }
            return Err(status);
        }
        let instance = NonNull::new(registered.cast_mut()).ok_or(ERROR_INVALID_DATA)?;
        Ok(Self {
            api,
            instance,
            interface,
        })
    }

    fn deregister(self) -> u32 {
        let input = self.instance.as_ptr();
        match change(self.api.deregister, input, self.interface) {
            Ok((status, output)) => {
                if !output.is_null() && output != input {
                    unsafe { (self.api.free)(output) };
                }
                status
            }
            Err(status) => status,
        }
    }
}

impl Drop for Registration {
    fn drop(&mut self) {
        unsafe { (self.api.free)(self.instance.as_ptr()) };
    }
}

/// Both UTF-16 strings are writable, nul-terminated and remain valid until
/// return. The returned registration belongs to the caller until deregister.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_mdns_register(
    name: *mut u16,
    hostname: *mut u16,
    port: u16,
    error: &mut u32,
) -> *mut Registration {
    let Some(api) = DNS.get_or_init(Api::load).as_ref() else {
        *error = ERROR_PROC_NOT_FOUND;
        return ptr::null_mut();
    };
    match Registration::register(api, name, hostname, port, 0) {
        Ok(registered) => {
            *error = ERROR_SUCCESS;
            Box::into_raw(Box::new(registered))
        }
        Err(status) => {
            *error = status;
            ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_mdns_deregister(registration: *mut Registration) -> u32 {
    unsafe { Box::from_raw(registration) }.deregister()
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    static FREED: AtomicUsize = AtomicUsize::new(0);

    unsafe extern "system" fn mock_register(
        request: *const DNS_SERVICE_REGISTER_REQUEST,
        _: *mut DNS_SERVICE_CANCEL,
    ) -> u32 {
        let request = unsafe { &*request };
        let instance = unsafe { *request.pServiceInstance };
        assert_eq!(instance.dwPropertyCount, 1);
        assert_eq!(instance.wPort, 49000);
        unsafe { deliver(request, instance) };
        DNS_REQUEST_PENDING
    }

    unsafe extern "system" fn mock_deregister(
        request: *const DNS_SERVICE_REGISTER_REQUEST,
        _: *mut DNS_SERVICE_CANCEL,
    ) -> u32 {
        let request = unsafe { &*request };
        let instance = unsafe { *request.pServiceInstance };
        unsafe { deliver(request, instance) };
        DNS_REQUEST_PENDING
    }

    unsafe fn deliver(request: &DNS_SERVICE_REGISTER_REQUEST, instance: DNS_SERVICE_INSTANCE) {
        unsafe {
            request.pRegisterCompletionCallback.unwrap()(
                ERROR_SUCCESS,
                request.pQueryContext,
                Box::into_raw(Box::new(instance)),
            );
        }
    }

    unsafe extern "system" fn mock_free(instance: *const DNS_SERVICE_INSTANCE) {
        unsafe { drop(Box::from_raw(instance.cast_mut())) };
        FREED.fetch_add(1, Ordering::Relaxed);
    }

    #[test]
    fn registration_and_deregistration_release_both_dns_instances() {
        static API: Api = Api {
            register: mock_register,
            deregister: mock_deregister,
            free: mock_free,
        };
        let mut name: Vec<u16> = "Beam-qa._nvstream._tcp.local\0".encode_utf16().collect();
        let mut host: Vec<u16> = "test-host.local\0".encode_utf16().collect();
        let registration =
            Registration::register(&API, name.as_mut_ptr(), host.as_mut_ptr(), 49000, 0).unwrap();
        assert_eq!(registration.deregister(), ERROR_SUCCESS);
        assert_eq!(FREED.load(Ordering::Relaxed), 2);
    }

    #[test]
    #[ignore = "registers a disposable DNS-SD service on the Windows host"]
    fn windows_dns_registers_and_removes_a_disposable_service() {
        let api = DNS
            .get_or_init(Api::load)
            .as_ref()
            .expect("Windows DNS-SD API");
        let computer = std::env::var("COMPUTERNAME").unwrap();
        let mut host: Vec<u16> = format!("{computer}.local\0").encode_utf16().collect();
        let mut name: Vec<u16> = format!("beam-test-{}._beam-qa._tcp.local\0", std::process::id())
            .encode_utf16()
            .collect();
        let registration =
            Registration::register(api, name.as_mut_ptr(), host.as_mut_ptr(), 49300, 0)
                .expect("register disposable service");
        assert_eq!(registration.deregister(), ERROR_SUCCESS);
    }
}
