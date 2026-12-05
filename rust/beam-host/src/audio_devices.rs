use std::{collections::HashSet, ffi::c_char, marker::PhantomData, rc::Rc};

use windows::{
    Win32::{
        Foundation::{PROPERTYKEY, RPC_E_CHANGED_MODE},
        Media::Audio::{
            AudioSessionStateExpired, DEVICE_STATE_ACTIVE, IAudioSessionControl2,
            IAudioSessionManager2, IMMDevice, IMMDeviceCollection, IMMDeviceEnumerator,
            MMDeviceEnumerator, eConsole, eRender,
        },
        System::Com::{
            CLSCTX_ALL, COINIT_MULTITHREADED, CoCreateInstance, CoInitializeEx, CoTaskMemFree,
            CoUninitialize, STGM_READ, StructuredStorage::PropVariantToStringAlloc,
        },
    },
    core::{GUID, Interface, PWSTR, Result},
};

const FRIENDLY_NAME: PROPERTYKEY = PROPERTYKEY {
    fmtid: GUID::from_u128(0xa45c254e_df1c_4efd_8020_67d146a850e0),
    pid: 14,
};

pub(super) struct Apartment {
    initialized: bool,
    _local: PhantomData<Rc<()>>,
}

impl Apartment {
    pub(super) fn enter_mta() -> Result<Self> {
        Self::enter(false)
    }

    fn enter(allow_existing_sta: bool) -> Result<Self> {
        let result = unsafe { CoInitializeEx(None, COINIT_MULTITHREADED) };
        let initialized = result.is_ok();
        if !(initialized || allow_existing_sta && result == RPC_E_CHANGED_MODE) {
            result.ok()?;
        }
        Ok(Self {
            initialized,
            _local: PhantomData,
        })
    }
}

impl Drop for Apartment {
    fn drop(&mut self) {
        if self.initialized {
            unsafe { CoUninitialize() };
        }
    }
}

pub(super) struct Devices {
    enumerator: IMMDeviceEnumerator,
    _apartment: Apartment,
}

impl Devices {
    pub(super) fn open() -> Result<Self> {
        let apartment = Apartment::enter(true)?;
        let enumerator = unsafe { CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL)? };
        Ok(Self {
            enumerator,
            _apartment: apartment,
        })
    }

    pub(super) fn current(&self) -> Result<IMMDevice> {
        unsafe { self.enumerator.GetDefaultAudioEndpoint(eRender, eConsole) }
    }

    fn active(&self) -> Result<IMMDeviceCollection> {
        unsafe {
            self.enumerator
                .EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE)
        }
    }

    /// A partial list can populate the settings picker. Exclusion decisions
    /// involving multiple runtimes need the complete set of session owners.
    pub(super) fn audio_owners(&self, require_complete: bool) -> Result<HashSet<u32>> {
        let devices = self.active()?;
        let mut owners = HashSet::new();
        for i in 0..unsafe { devices.GetCount()? } {
            let found = unsafe { devices.Item(i) }.and_then(|device| session_owners(&device));
            match found {
                Ok(found) => owners.extend(found),
                Err(error) if require_complete => return Err(error),
                Err(_) => continue,
            }
        }
        Ok(owners)
    }
}

fn take_wide(text: PWSTR) -> String {
    if text.is_null() {
        return String::new();
    }
    let value = String::from_utf16_lossy(unsafe { text.as_wide() });
    unsafe { CoTaskMemFree(Some(text.0.cast())) };
    value
}

pub(super) fn endpoint_id(device: &IMMDevice) -> Result<String> {
    unsafe { device.GetId() }.map(take_wide)
}

fn endpoint_name(device: &IMMDevice) -> Result<String> {
    let properties = unsafe { device.OpenPropertyStore(STGM_READ)? };
    let value = unsafe { properties.GetValue(&FRIENDLY_NAME)? };
    unsafe { PropVariantToStringAlloc(&value) }.map(take_wide)
}

pub(super) fn session_owners(device: &IMMDevice) -> Result<HashSet<u32>> {
    let manager: IAudioSessionManager2 = unsafe { device.Activate(CLSCTX_ALL, None)? };
    let sessions = unsafe { manager.GetSessionEnumerator()? };
    let mut owners = HashSet::new();
    for i in 0..unsafe { sessions.GetCount()? } {
        let session = unsafe { sessions.GetSession(i)? };
        if unsafe { session.GetState()? } != AudioSessionStateExpired {
            let session: IAudioSessionControl2 = session.cast()?;
            let pid = unsafe { session.GetProcessId()? };
            if pid != 0 {
                owners.insert(pid);
            }
        }
    }
    Ok(owners)
}

type ListDevice =
    unsafe extern "C" fn(*mut std::ffi::c_void, *const c_char, usize, *const c_char, usize, bool);

/// # Safety
/// The callback and context must be valid for a synchronous call. All strings
/// are UTF-8 and borrowed until the callback returns.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_audio_list_devices(visit: ListDevice, context: *mut std::ffi::c_void) {
    let Ok(devices) = Devices::open() else {
        return;
    };
    let current = devices
        .current()
        .and_then(|device| endpoint_id(&device))
        .ok();
    let Ok(active) = devices.active() else { return };
    let Ok(count) = (unsafe { active.GetCount() }) else {
        return;
    };
    for i in 0..count {
        let Ok(device) = (unsafe { active.Item(i) }) else {
            continue;
        };
        let Ok(id) = endpoint_id(&device) else {
            continue;
        };
        if id.is_empty() {
            continue;
        }
        let name = endpoint_name(&device).ok().filter(|name| !name.is_empty());
        let name = name.as_deref().unwrap_or(&id);
        unsafe {
            visit(
                context,
                id.as_ptr().cast(),
                id.len(),
                name.as_ptr().cast(),
                name.len(),
                current.as_deref() == Some(&id),
            )
        };
    }
}
