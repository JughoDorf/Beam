//! Reuse a recently opened WGC target across capture sessions on the same display.

use std::{
    mem::size_of,
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering},
    },
    time::{Duration, Instant},
};

use windows::{
    Foundation::TypedEventHandler,
    Graphics::Capture::GraphicsCaptureItem,
    Win32::Graphics::{
        Dxgi::{DXGI_OUTPUT_DESC, IDXGIAdapter1, IDXGIFactory1, IDXGIOutput},
        Gdi::{DISPLAY_DEVICEW, EnumDisplayDevicesW},
    },
    core::{IInspectable, PCWSTR},
};

use crate::win32_desktop::{self, VisibleDesktop};

const MAX_AGE: Duration = Duration::from_secs(10);
// EnumDisplayDevicesW returns the monitor's device interface in DeviceID.
const EDD_GET_DEVICE_INTERFACE_NAME: u32 = 1;

pub(super) struct Target {
    pub(super) item: GraphicsCaptureItem,
    valid: Arc<AtomicBool>,
    watcher: Option<i64>,
}

impl Target {
    pub(super) fn new(item: GraphicsCaptureItem) -> Arc<Self> {
        let valid = Arc::new(AtomicBool::new(true));
        let active = Arc::clone(&valid);
        let closed = TypedEventHandler::<GraphicsCaptureItem, IInspectable>::new(move |_, _| {
            active.store(false, Ordering::Release);
            Ok(())
        });
        let watcher = item.Closed(&closed).ok();
        Arc::new(Self {
            item,
            valid,
            watcher,
        })
    }

    pub(super) fn invalidate(&self) {
        self.valid.store(false, Ordering::Release);
    }

    pub(super) fn active(&self) -> bool {
        self.valid.load(Ordering::Acquire)
    }

    fn reusable(&self) -> bool {
        self.watcher.is_some() && self.active()
    }
}

impl Drop for Target {
    fn drop(&mut self) {
        if let Some(watcher) = self.watcher {
            let _ = self.item.RemoveClosed(watcher);
        }
    }
}

#[derive(PartialEq, Eq)]
struct TargetKey {
    desktop: VisibleDesktop,
    adapter_luid: (u32, i32),
    monitor: usize,
    display_name: [u16; 32],
    monitor_interface: [u16; 128],
    rect: [i32; 4],
    rotation: i32,
}

pub(super) struct OutputIdentity {
    key: TargetKey,
    factory: IDXGIFactory1,
}

impl OutputIdentity {
    pub(super) fn read(output: &IDXGIOutput, desc: &DXGI_OUTPUT_DESC) -> Option<Self> {
        if !desc.AttachedToDesktop.as_bool()
            || desc.Monitor.0.is_null()
            || !desc.DeviceName.contains(&0)
        {
            return None;
        }
        let desktop = win32_desktop::visible_desktop()?;
        let adapter: IDXGIAdapter1 = unsafe { output.GetParent() }.ok()?;
        let factory: IDXGIFactory1 = unsafe { adapter.GetParent() }.ok()?;
        if !unsafe { factory.IsCurrent() }.as_bool() {
            return None;
        }
        let adapter_luid = unsafe { adapter.GetDesc1() }.ok()?.AdapterLuid;
        let mut physical = DISPLAY_DEVICEW {
            cb: size_of::<DISPLAY_DEVICEW>() as u32,
            ..Default::default()
        };
        let display = PCWSTR(desc.DeviceName.as_ptr());
        if !unsafe { EnumDisplayDevicesW(display, 0, &mut physical, EDD_GET_DEVICE_INTERFACE_NAME) }
            .as_bool()
            || physical.DeviceID[0] == 0
        {
            return None;
        }
        let monitor_interface = physical.DeviceID;
        // A cloned GDI output does not identify one physical monitor.
        physical.cb = size_of::<DISPLAY_DEVICEW>() as u32;
        if unsafe { EnumDisplayDevicesW(display, 1, &mut physical, EDD_GET_DEVICE_INTERFACE_NAME) }
            .as_bool()
        {
            return None;
        }
        let rect = desc.DesktopCoordinates;
        Some(Self {
            key: TargetKey {
                desktop,
                adapter_luid: (adapter_luid.LowPart, adapter_luid.HighPart),
                monitor: desc.Monitor.0 as usize,
                display_name: desc.DeviceName,
                monitor_interface,
                rect: [rect.left, rect.top, rect.right, rect.bottom],
                rotation: desc.Rotation.0,
            },
            factory,
        })
    }

    pub(super) fn cached(&self) -> Option<Arc<Target>> {
        let (target, factory) = {
            let cache = CACHE.lock().ok()?;
            let entry = cache.as_ref()?;
            if entry.identity.key != self.key || entry.since.elapsed() >= MAX_AGE {
                return None;
            }
            (Arc::clone(&entry.target), entry.identity.factory.clone())
        };
        (unsafe { factory.IsCurrent() }.as_bool() && target.reusable()).then_some(target)
    }

    pub(super) fn remember(self, output: &IDXGIOutput, target: &Arc<Target>) {
        // Target creation may block long enough for the desktop or display to
        // change. Only retain targets whose identity survives the whole open.
        let current = unsafe { output.GetDesc() }
            .ok()
            .and_then(|desc| Self::read(output, &desc));
        if !target.reusable() || !current.is_some_and(|current| current.key == self.key) {
            return;
        }
        if let Ok(mut cache) = CACHE.lock() {
            let old = cache.replace(CacheEntry {
                since: Instant::now(),
                target: Arc::clone(target),
                identity: self,
            });
            drop(cache);
            // Releasing a WinRT handler can call into Windows.
            drop(old);
        }
    }
}

struct CacheEntry {
    identity: OutputIdentity,
    target: Arc<Target>,
    since: Instant,
}

static CACHE: Mutex<Option<CacheEntry>> = Mutex::new(None);
