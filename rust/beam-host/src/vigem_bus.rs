use std::{
    ffi::c_void,
    os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle},
    ptr,
    sync::Arc,
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

use windows_sys::{
    Win32::{
        Devices::DeviceAndDriverInstallation::{
            CM_GET_DEVICE_INTERFACE_LIST_PRESENT, CM_Get_Device_Interface_List_SizeW,
            CM_Get_Device_Interface_ListW, CM_MapCrToWin32Err, CR_BUFFER_SMALL, CR_SUCCESS,
        },
        Foundation::{
            ERROR_ALREADY_EXISTS, ERROR_BUSY, ERROR_DEVICE_NOT_CONNECTED, ERROR_DUP_NAME,
            ERROR_GEN_FAILURE, ERROR_INVALID_DATA, ERROR_INVALID_PARAMETER, ERROR_IO_PENDING,
            ERROR_NO_MORE_ITEMS, ERROR_NOT_ENOUGH_MEMORY, ERROR_OPERATION_ABORTED, ERROR_TIMEOUT,
            GENERIC_READ, GENERIC_WRITE, GetLastError, INVALID_HANDLE_VALUE, WAIT_FAILED,
            WAIT_OBJECT_0,
        },
        Storage::FileSystem::{
            CreateFileW, FILE_FLAG_OVERLAPPED, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING,
        },
        System::{
            IO::{CancelIoEx, DeviceIoControl, GetOverlappedResult, OVERLAPPED},
            Threading::{
                CreateEventW, INFINITE, ResetEvent, SetEvent, WaitForMultipleObjects,
                WaitForSingleObject,
            },
        },
    },
    core::GUID,
};

use crate::win32_gamepad::{Ds4, State, XboxReport};

// Matches the public user-mode device interface in ViGEm/km/BusShared.h.
const BUS_INTERFACE: GUID = GUID::from_u128(0x96e42b22_f5e9_42f8_b043_ed0f932f014f);
const MAX_PADS: usize = 16;
const MAX_SERIAL: u32 = u16::MAX as u32;
const DRIVER_TIMEOUT_MS: u32 = 1_000;
const READY_TIMEOUT_MS: u32 = 3_000;
const SLOT_SCAN_BUDGET: Duration = Duration::from_millis(250);
const NO_PAD: u32 = u32::MAX;
const RUMBLE: u32 = 1;
const RGB: u32 = 2;
const DS4_REFRESH_MS: u32 = 100;
const DS4_RETRY_MS: u32 = 5;

const fn ioctl_code(function: u32, access: u32) -> u32 {
    (0x2a << 16) | (access << 14) | (function << 2)
}

const PLUG: u32 = ioctl_code(0x801, 2);
const UNPLUG: u32 = ioctl_code(0x802, 2);
const VERSION: u32 = ioctl_code(0x803, 2);
const WAIT_READY: u32 = ioctl_code(0x804, 2);
const XBOX_NOTIFICATION: u32 = ioctl_code(0xa01, 3);
const XBOX_REPORT: u32 = ioctl_code(0xa02, 2);
const DS4_REPORT: u32 = ioctl_code(0xa03, 2);
const DS4_NOTIFICATION: u32 = ioctl_code(0xa04, 2);

type Status = Result<(), u32>;

fn last_error() -> u32 {
    let result = unsafe { GetLastError() };
    if result == 0 {
        ERROR_GEN_FAILURE
    } else {
        result
    }
}

fn event() -> Result<OwnedHandle, u32> {
    let handle = unsafe { CreateEventW(ptr::null(), 1, 0, ptr::null()) };
    if handle.is_null() {
        Err(last_error())
    } else {
        Ok(unsafe { OwnedHandle::from_raw_handle(handle) })
    }
}

enum Wait<'a> {
    Timeout(u32),
    Stop(&'a OwnedHandle),
}

fn request(
    file: &OwnedHandle,
    complete: &OwnedHandle,
    code: u32,
    data: &mut [u8],
    output: bool,
    wait: Wait<'_>,
) -> Result<usize, u32> {
    let file = file.as_raw_handle();
    let complete = complete.as_raw_handle();
    if unsafe { ResetEvent(complete) } == 0 {
        return Err(last_error());
    }
    let mut overlapped = OVERLAPPED {
        hEvent: complete,
        ..Default::default()
    };
    let mut bytes = 0;
    let length = data.len() as u32;
    let buffer = data.as_mut_ptr().cast();
    let (response, capacity) = if output {
        (buffer, length)
    } else {
        (ptr::null_mut(), 0)
    };
    if unsafe {
        DeviceIoControl(
            file,
            code,
            buffer,
            length,
            response,
            capacity,
            &mut bytes,
            &mut overlapped,
        )
    } == 0
    {
        let error = last_error();
        if error != ERROR_IO_PENDING {
            return Err(error);
        }
        let wait_error = match wait {
            Wait::Timeout(ms) => match unsafe { WaitForSingleObject(complete, ms) } {
                WAIT_OBJECT_0 => None,
                WAIT_FAILED => Some(last_error()),
                _ => Some(ERROR_TIMEOUT),
            },
            Wait::Stop(stop) => {
                let handles = [stop.as_raw_handle(), complete];
                let status = unsafe { WaitForMultipleObjects(2, handles.as_ptr(), 0, INFINITE) };
                if status == WAIT_OBJECT_0 + 1 {
                    None
                } else if status == WAIT_OBJECT_0 {
                    Some(ERROR_OPERATION_ABORTED)
                } else {
                    Some(last_error())
                }
            }
        };
        if let Some(error) = wait_error {
            // Windows can still reference the buffer until the cancelled IO is complete.
            let completed = unsafe {
                CancelIoEx(file, &overlapped);
                GetOverlappedResult(file, &overlapped, &mut bytes, 1) != 0
            };
            if completed && error == ERROR_TIMEOUT {
                return Ok(bytes as usize);
            }
            return Err(error);
        }
        if unsafe { GetOverlappedResult(file, &overlapped, &mut bytes, 0) } == 0 {
            return Err(last_error());
        }
    }
    Ok(bytes as usize)
}

fn driver_interfaces() -> Result<Vec<u16>, u32> {
    loop {
        let mut length = 0;
        let status = unsafe {
            CM_Get_Device_Interface_List_SizeW(
                &mut length,
                &BUS_INTERFACE,
                ptr::null(),
                CM_GET_DEVICE_INTERFACE_LIST_PRESENT,
            )
        };
        if status != CR_SUCCESS {
            return Err(unsafe { CM_MapCrToWin32Err(status, ERROR_GEN_FAILURE) });
        }
        let mut paths = vec![0; length as usize];
        let status = unsafe {
            CM_Get_Device_Interface_ListW(
                &BUS_INTERFACE,
                ptr::null(),
                paths.as_mut_ptr(),
                length,
                CM_GET_DEVICE_INTERFACE_LIST_PRESENT,
            )
        };
        match status {
            CR_SUCCESS => return Ok(paths),
            CR_BUFFER_SMALL => continue,
            _ => return Err(unsafe { CM_MapCrToWin32Err(status, ERROR_GEN_FAILURE) }),
        }
    }
}

fn message<const N: usize>(serial: u32) -> [u8; N] {
    let mut data = [0; N];
    data[..4].copy_from_slice(&(N as u32).to_le_bytes());
    data[4..8].copy_from_slice(&serial.to_le_bytes());
    data
}

struct Driver {
    file: Arc<OwnedHandle>,
    complete: OwnedHandle,
}

impl Driver {
    fn open() -> Result<Self, u32> {
        let paths = driver_interfaces()?;
        let mut error = ERROR_DEVICE_NOT_CONNECTED;
        for path in paths
            .split_inclusive(|unit| *unit == 0)
            .take_while(|path| path.len() > 1)
        {
            let file = unsafe {
                CreateFileW(
                    path.as_ptr(),
                    GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                    ptr::null(),
                    OPEN_EXISTING,
                    FILE_FLAG_OVERLAPPED,
                    ptr::null_mut(),
                )
            };
            if file == INVALID_HANDLE_VALUE {
                error = last_error();
                continue;
            }
            let file = unsafe { OwnedHandle::from_raw_handle(file) };
            let driver = Self {
                file: Arc::new(file),
                complete: event()?,
            };
            let result = driver.send(VERSION, &mut message::<8>(1), DRIVER_TIMEOUT_MS);
            match result {
                Ok(()) => return Ok(driver),
                Err(code) => error = code,
            }
        }
        Err(error)
    }

    fn send(&self, code: u32, data: &mut [u8], timeout: u32) -> Status {
        request(
            &self.file,
            &self.complete,
            code,
            data,
            false,
            Wait::Timeout(timeout),
        )
        .map(|_| ())
    }

    fn plug(&self, serial: u32, ds4: bool) -> Status {
        let mut data = message::<16>(serial);
        let (kind, vendor, product) = if ds4 {
            (2_u32, 0x054c_u16, 0x05c4_u16)
        } else {
            (0, 0x045e, 0x028e)
        };
        data[8..12].copy_from_slice(&kind.to_le_bytes());
        data[12..14].copy_from_slice(&vendor.to_le_bytes());
        data[14..16].copy_from_slice(&product.to_le_bytes());
        self.send(PLUG, &mut data, DRIVER_TIMEOUT_MS)?;
        // Older driver revisions do not support the ready request.
        let _ = self.send(WAIT_READY, &mut message::<8>(serial), READY_TIMEOUT_MS);
        Ok(())
    }

    fn unplug(&self, serial: u32) -> Status {
        self.send(UNPLUG, &mut message::<8>(serial), DRIVER_TIMEOUT_MS)
    }

    fn report<const N: usize>(&self, code: u32, serial: u32, data: &[u8]) -> Status {
        let mut packet = message::<N>(serial);
        packet[8..].copy_from_slice(data);
        self.send(code, &mut packet, DRIVER_TIMEOUT_MS)
    }
}

#[derive(Default)]
#[repr(C)]
struct Feedback {
    error: u32,
    flags: u32,
    low: u16,
    high: u16,
    rgb: [u8; 3],
}

type OnFeedback = extern "C" fn(*mut c_void, *const Feedback);

#[derive(Default)]
struct FeedbackChanges {
    motors: [u8; 2],
    rgb: [u8; 3],
}

impl FeedbackChanges {
    fn update(&mut self, data: &[u8], ds4: bool, rumble: bool) -> Feedback {
        let mut feedback = Feedback::default();
        let motors = if ds4 {
            [data[9], data[8]]
        } else {
            [data[8], data[9]]
        };
        if rumble && motors != self.motors {
            self.motors = motors;
            feedback.flags |= RUMBLE;
            feedback.low = u16::from(motors[0]) << 8;
            feedback.high = u16::from(motors[1]) << 8;
        }
        if ds4 {
            let rgb = [data[10], data[11], data[12]];
            if rgb != self.rgb {
                self.rgb = rgb;
                feedback.flags |= RGB;
                feedback.rgb = rgb;
            }
        }
        feedback
    }
}

struct FeedbackReader {
    stop: Arc<OwnedHandle>,
    worker: Option<JoinHandle<()>>,
}

impl FeedbackReader {
    fn start(
        file: Arc<OwnedHandle>,
        serial: u32,
        ds4: bool,
        rumble: bool,
        notify: OnFeedback,
        cookie: usize,
    ) -> Result<Self, u32> {
        let stop = Arc::new(event()?);
        let complete = event()?;
        let read_stop = Arc::clone(&stop);
        let worker = thread::Builder::new()
            .name("Beam gamepad output".into())
            .spawn(move || {
                let mut changes = FeedbackChanges::default();
                let cookie = cookie as *mut c_void;
                let (code, size) = if ds4 {
                    (DS4_NOTIFICATION, 16)
                } else {
                    (XBOX_NOTIFICATION, 12)
                };
                while unsafe { WaitForSingleObject(read_stop.as_raw_handle(), 0) } != WAIT_OBJECT_0
                {
                    let mut buffer = [0_u8; 16];
                    let data = &mut buffer[..size];
                    data[..4].copy_from_slice(&(size as u32).to_le_bytes());
                    data[4..8].copy_from_slice(&serial.to_le_bytes());
                    let feedback =
                        match request(&file, &complete, code, data, true, Wait::Stop(&read_stop)) {
                            Ok(bytes) if bytes >= if ds4 { 13 } else { 10 } => {
                                changes.update(data, ds4, rumble)
                            }
                            Ok(_) => Feedback {
                                error: ERROR_INVALID_DATA,
                                ..Default::default()
                            },
                            Err(ERROR_OPERATION_ABORTED) => return,
                            Err(error) => Feedback {
                                error,
                                ..Default::default()
                            },
                        };
                    if feedback.flags != 0 || feedback.error != 0 {
                        notify(cookie, &feedback);
                    }
                    if feedback.error != 0 {
                        return;
                    }
                }
            })
            .map_err(|error| {
                error
                    .raw_os_error()
                    .map_or(ERROR_NOT_ENOUGH_MEMORY, |code| code as u32)
            })?;
        Ok(Self {
            stop,
            worker: Some(worker),
        })
    }
}

impl Drop for FeedbackReader {
    fn drop(&mut self) {
        unsafe { SetEvent(self.stop.as_raw_handle()) };
        if let Some(worker) = self.worker.take() {
            let _ = worker.join();
        }
    }
}

struct Pad {
    serial: u32,
    ds4: Option<Ds4>,
    feedback: Option<FeedbackReader>,
    ds4_retry: u32,
}

#[derive(Default)]
#[repr(C)]
struct Report {
    error: u32,
    refresh_ms: u32,
}

impl Report {
    fn error(error: u32) -> Self {
        Self {
            error,
            refresh_ms: 0,
        }
    }
}

fn ds4_refresh(result: Status, retry: &mut u32) -> Report {
    let refresh_ms = match result {
        Ok(()) => {
            *retry = DS4_RETRY_MS;
            DS4_REFRESH_MS
        }
        Err(ERROR_NO_MORE_ITEMS) => {
            // The driver has no pending HID read to receive this report yet.
            let delay = *retry;
            *retry = (delay * 2).min(DS4_REFRESH_MS);
            delay
        }
        Err(error) => return Report::error(error),
    };
    Report {
        error: 0,
        refresh_ms,
    }
}

impl Pad {
    fn submit_ds4(&mut self, driver: &Driver, update: impl FnOnce(&mut Ds4) -> bool) -> Report {
        if let Some(ds4) = self.ds4.as_mut()
            && update(ds4)
        {
            let result =
                driver.report::<71>(DS4_REPORT, self.serial, ds4.frame(Instant::now()).bytes());
            ds4_refresh(result, &mut self.ds4_retry)
        } else {
            Report::default()
        }
    }
}

#[derive(Default)]
struct Bus {
    driver: Option<Driver>,
    pads: [Option<Pad>; MAX_PADS],
}

impl Bus {
    fn active(&self) -> bool {
        self.pads.iter().any(Option::is_some)
    }

    fn add(
        &mut self,
        index: usize,
        ds4: bool,
        rumble: bool,
        notify: Option<OnFeedback>,
        cookie: usize,
    ) -> Result<u32, u32> {
        if index >= MAX_PADS || self.pads[index].is_some() {
            return Err(ERROR_INVALID_PARAMETER);
        }
        if self.driver.is_none() {
            self.driver = Some(Driver::open()?);
        }
        let result = self.attach(index, ds4, rumble, notify, cookie);
        if result.is_err() && !self.active() {
            self.driver = None;
        }
        result
    }

    fn attach(
        &mut self,
        index: usize,
        ds4: bool,
        rumble: bool,
        notify: Option<OnFeedback>,
        cookie: usize,
    ) -> Result<u32, u32> {
        let driver = self.driver.as_ref().ok_or(ERROR_DEVICE_NOT_CONNECTED)?;
        let scan_started = Instant::now();
        for serial in 1..=MAX_SERIAL {
            if self.pads.iter().flatten().any(|pad| pad.serial == serial) {
                continue;
            }
            match driver.plug(serial, ds4) {
                Ok(()) => {}
                // ViGEmBus can report an occupied serial as ERROR_INVALID_PARAMETER.
                Err(
                    ERROR_ALREADY_EXISTS | ERROR_DUP_NAME | ERROR_BUSY | ERROR_INVALID_PARAMETER,
                ) => {
                    if scan_started.elapsed() >= SLOT_SCAN_BUDGET {
                        return Err(ERROR_BUSY);
                    }
                    continue;
                }
                Err(error) => return Err(error),
            }
            let feedback = notify
                .filter(|_| ds4 || rumble)
                .map(|notify| {
                    FeedbackReader::start(
                        Arc::clone(&driver.file),
                        serial,
                        ds4,
                        rumble,
                        notify,
                        cookie,
                    )
                })
                .transpose();
            let (reader, warning) = match feedback {
                Ok(reader) => (reader, 0),
                Err(error) => (None, error),
            };
            self.pads[index] = Some(Pad {
                serial,
                ds4: ds4.then(Ds4::new),
                feedback: reader,
                ds4_retry: DS4_RETRY_MS,
            });
            return Ok(warning);
        }
        Err(ERROR_BUSY)
    }

    fn remove(&mut self, index: usize) -> Status {
        let Some(mut pad) = self.pads.get_mut(index).and_then(Option::take) else {
            return Ok(());
        };
        // The callback and its pending request finish while the slot and driver are still valid.
        drop(pad.feedback.take());
        let result = self
            .driver
            .as_ref()
            .map_or(Ok(()), |driver| driver.unplug(pad.serial));
        if !self.active() {
            self.driver = None; // Closing the handle also removes this client's kernel targets.
        }
        result
    }

    fn update(&mut self, index: usize, state: &State, back_as_touchpad: bool) -> Report {
        let (Some(driver), Some(pad)) = (
            self.driver.as_ref(),
            self.pads.get_mut(index).and_then(Option::as_mut),
        ) else {
            return Report::error(ERROR_DEVICE_NOT_CONNECTED);
        };
        if pad.ds4.is_some() {
            pad.submit_ds4(driver, |ds4| {
                ds4.controls(state, back_as_touchpad);
                true
            })
        } else {
            Report::error(status(driver.report::<20>(
                XBOX_REPORT,
                pad.serial,
                XboxReport::from(state).bytes(),
            )))
        }
    }

    fn ds4(&mut self, index: usize, update: impl FnOnce(&mut Ds4) -> bool) -> Report {
        let (Some(driver), Some(pad)) = (
            self.driver.as_ref(),
            self.pads.get_mut(index).and_then(Option::as_mut),
        ) else {
            return Report::error(ERROR_DEVICE_NOT_CONNECTED);
        };
        pad.submit_ds4(driver, update)
    }
}

impl Drop for Bus {
    fn drop(&mut self) {
        for index in 0..self.pads.len() {
            let _ = self.remove(index);
        }
    }
}

fn status(result: Status) -> u32 {
    result.err().unwrap_or(0)
}

#[unsafe(no_mangle)]
extern "C" fn beam_vigem_probe() -> u32 {
    status(Driver::open().map(drop))
}

#[unsafe(no_mangle)]
extern "C" fn beam_vigem_create() -> *mut Bus {
    Box::into_raw(Box::new(Bus::default()))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vigem_free(bus: *mut Bus) {
    if !bus.is_null() {
        drop(unsafe { Box::from_raw(bus) });
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vigem_active(bus: *const Bus) -> bool {
    unsafe { bus.as_ref() }.is_some_and(Bus::active)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vigem_kind(bus: *const Bus, slot: usize) -> u32 {
    unsafe { bus.as_ref() }
        .and_then(|bus| bus.pads.get(slot))
        .and_then(Option::as_ref)
        .map_or(NO_PAD, |pad| if pad.ds4.is_some() { 2 } else { 0 })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vigem_add(
    bus: *mut Bus,
    slot: usize,
    ds4: bool,
    rumble: bool,
    notify: Option<OnFeedback>,
    cookie: *mut c_void,
    warning: *mut u32,
) -> u32 {
    let Some(bus) = (unsafe { bus.as_mut() }) else {
        return ERROR_INVALID_PARAMETER;
    };
    match bus.add(slot, ds4, rumble, notify, cookie as usize) {
        Ok(code) => {
            if let Some(warning) = unsafe { warning.as_mut() } {
                *warning = code;
            }
            0
        }
        Err(error) => error,
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vigem_remove(bus: *mut Bus, slot: usize) -> u32 {
    unsafe { bus.as_mut() }.map_or(ERROR_INVALID_PARAMETER, |bus| status(bus.remove(slot)))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vigem_update(
    bus: *mut Bus,
    slot: usize,
    state: *const State,
    back_click: bool,
) -> Report {
    match (unsafe { bus.as_mut() }, unsafe { state.as_ref() }) {
        (Some(bus), Some(state)) => bus.update(slot, state, back_click),
        _ => Report::error(ERROR_INVALID_PARAMETER),
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vigem_refresh(bus: *mut Bus, slot: usize) -> Report {
    unsafe { bus.as_mut() }.map_or(Report::error(ERROR_INVALID_PARAMETER), |bus| {
        bus.ds4(slot, |_| true)
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vigem_touch(
    bus: *mut Bus,
    slot: usize,
    event: u8,
    id: u32,
    x: f32,
    y: f32,
) -> Report {
    unsafe { bus.as_mut() }.map_or(Report::error(ERROR_INVALID_PARAMETER), |bus| {
        bus.ds4(slot, |ds4| ds4.touch(event, id, x, y))
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vigem_motion(
    bus: *mut Bus,
    slot: usize,
    kind: u8,
    x: f32,
    y: f32,
    z: f32,
) -> Report {
    unsafe { bus.as_mut() }.map_or(Report::error(ERROR_INVALID_PARAMETER), |bus| {
        bus.ds4(slot, |ds4| ds4.motion(kind, [x, y, z]))
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_vigem_battery(
    bus: *mut Bus,
    slot: usize,
    state: u8,
    percentage: u8,
) -> Report {
    unsafe { bus.as_mut() }.map_or(Report::error(ERROR_INVALID_PARAMETER), |bus| {
        bus.ds4(slot, |ds4| {
            ds4.battery(state, percentage);
            true
        })
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn feedback_tracks_each_device_separately() {
        let mut older = FeedbackChanges::default();
        let mut frame = message::<16>(1);
        frame[8..13].copy_from_slice(&[8, 17, 2, 4, 6]);
        let ds4 = older.update(&frame, true, true);
        assert_eq!(
            (ds4.flags, ds4.low, ds4.high, ds4.rgb),
            (3, 4352, 2048, [2, 4, 6])
        );
        assert_eq!(older.update(&frame, true, true).flags, 0);
        let mut reconnected = FeedbackChanges::default();
        let ds4 = reconnected.update(&frame, true, false);
        assert_eq!((ds4.flags, ds4.low, ds4.rgb), (RGB, 0, [2, 4, 6]));
        frame[8..13].fill(0);
        assert_eq!(older.update(&frame, true, true).flags, RUMBLE | RGB);
        let mut xbox = FeedbackChanges::default();
        frame[8..10].copy_from_slice(&[21, 10]);
        let xbox = xbox.update(&frame[..12], false, true);
        assert_eq!((xbox.flags, xbox.low, xbox.high), (RUMBLE, 5376, 2560));
    }

    #[test]
    fn encodes_driver_header_and_rejects_invalid_pad_indices() {
        assert_eq!(message::<8>(1), [8, 0, 0, 0, 1, 0, 0, 0]);
        let mut bus = Bus::default();
        assert_eq!(
            bus.add(MAX_PADS, false, false, None, 0),
            Err(ERROR_INVALID_PARAMETER)
        );
        assert!(bus.remove(MAX_PADS).is_ok());
        assert!(!bus.active());
    }

    #[test]
    #[ignore = "requires the ViGEmBus driver with an available Xbox slot"]
    fn separates_two_driver_connections_and_releases_slots() {
        let mut first = Bus::default();
        let mut second = Bus::default();
        first
            .add(0, false, false, None, 0)
            .expect("attach Xbox 360");
        second
            .add(0, true, false, None, 0)
            .expect("attach DualShock 4");
        assert_ne!(
            first.pads[0].as_ref().unwrap().serial,
            second.pads[0].as_ref().unwrap().serial
        );
        first.remove(0).expect("detach Xbox 360");
        assert!(first.driver.is_none());
        assert_eq!(second.ds4(0, |_| true).error, 0);
        second.remove(0).expect("detach DualShock 4");
        assert!(second.driver.is_none());
    }

    #[test]
    fn retries_ds4_when_the_driver_has_no_pending_read() {
        let mut retry = DS4_RETRY_MS;
        for ms in [5, 10, 20, 40, 80, 100, 100] {
            let report = ds4_refresh(Err(ERROR_NO_MORE_ITEMS), &mut retry);
            assert_eq!((report.error, report.refresh_ms), (0, ms));
        }
        assert_eq!(ds4_refresh(Ok(()), &mut retry).refresh_ms, 100);
        assert_eq!(retry, 5);
        let failed = ds4_refresh(Err(ERROR_DEVICE_NOT_CONNECTED), &mut retry);
        assert_eq!(
            (failed.error, failed.refresh_ms),
            (ERROR_DEVICE_NOT_CONNECTED, 0)
        );
    }
}
