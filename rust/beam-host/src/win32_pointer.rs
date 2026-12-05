use std::{ffi::CStr, mem::transmute, ptr::NonNull, sync::OnceLock};

use windows_sys::{
    Win32::{
        Foundation::{ERROR_CALL_NOT_IMPLEMENTED, GetLastError, HMODULE, POINT, RECT},
        System::LibraryLoader::{GetProcAddress, LOAD_LIBRARY_SEARCH_SYSTEM32, LoadLibraryExW},
        UI::{
            Controls::{
                HSYNTHETICPOINTERDEVICE, POINTER_FEEDBACK_DEFAULT, POINTER_FEEDBACK_MODE,
                POINTER_TYPE_INFO, POINTER_TYPE_INFO_0,
            },
            Input::Pointer::{
                POINTER_FLAG_CANCELED, POINTER_FLAG_DOWN, POINTER_FLAG_INCONTACT,
                POINTER_FLAG_INRANGE, POINTER_FLAG_UP, POINTER_FLAG_UPDATE, POINTER_INFO,
                POINTER_PEN_INFO, POINTER_TOUCH_INFO,
            },
            WindowsAndMessaging::{
                PEN_FLAG_BARREL, PEN_FLAG_ERASER, PEN_MASK_PRESSURE, PEN_MASK_ROTATION,
                PEN_MASK_TILT_X, PEN_MASK_TILT_Y, POINTER_INPUT_TYPE, PT_PEN, PT_TOUCH,
                TOUCH_MASK_CONTACTAREA, TOUCH_MASK_ORIENTATION, TOUCH_MASK_PRESSURE,
            },
        },
    },
    core::{BOOL, w},
};

use crate::win32_desktop::Binding;

const MAX_TOUCH: usize = 10;
const CONTACT: u32 = POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
const HOVER: u8 = 0;
const DOWN: u8 = 1;
const UP: u8 = 2;
const MOVE: u8 = 3;
const CANCEL: u8 = 4;
const BUTTON_ONLY: u8 = 5;
const LEAVE: u8 = 6;
const CANCEL_ALL: u8 = 7;
const ROTATION_UNKNOWN: u16 = u16::MAX;
const TILT_UNKNOWN: u8 = u8::MAX;

type ExportAddress = unsafe extern "system" fn() -> isize;
type Create = unsafe extern "system" fn(
    POINTER_INPUT_TYPE,
    u32,
    POINTER_FEEDBACK_MODE,
) -> HSYNTHETICPOINTERDEVICE;
type Inject =
    unsafe extern "system" fn(HSYNTHETICPOINTERDEVICE, *const POINTER_TYPE_INFO, u32) -> BOOL;
type Destroy = unsafe extern "system" fn(HSYNTHETICPOINTERDEVICE);

struct Api {
    create: Create,
    inject: Inject,
    destroy: Destroy,
}

fn api() -> Option<&'static Api> {
    static API: OnceLock<Option<Api>> = OnceLock::new();
    API.get_or_init(|| {
        // Hold one module reference for the lifetime of the cached function pointers.
        let user32 = unsafe {
            LoadLibraryExW(
                w!("user32.dll"),
                std::ptr::null_mut(),
                LOAD_LIBRARY_SEARCH_SYSTEM32,
            )
        };
        if user32.is_null() {
            return None;
        }
        let find =
            |module: HMODULE, name: &CStr| unsafe { GetProcAddress(module, name.as_ptr().cast()) };
        // Resolve all three entry points together to keep older Windows loaders working.
        let exports = (|| {
            Some(unsafe {
                Api {
                    create: transmute::<ExportAddress, Create>(find(
                        user32,
                        c"CreateSyntheticPointerDevice",
                    )?),
                    inject: transmute::<ExportAddress, Inject>(find(
                        user32,
                        c"InjectSyntheticPointerInput",
                    )?),
                    destroy: transmute::<ExportAddress, Destroy>(find(
                        user32,
                        c"DestroySyntheticPointerDevice",
                    )?),
                }
            })
        })();
        if exports.is_none() {
            unsafe { windows_sys::Win32::Foundation::FreeLibrary(user32) };
        }
        exports
    })
    .as_ref()
}

struct Device {
    handle: NonNull<std::ffi::c_void>,
    api: &'static Api,
}

impl Device {
    fn open(api: &'static Api, kind: POINTER_INPUT_TYPE, contacts: usize) -> Result<Self, u32> {
        let handle = unsafe { (api.create)(kind, contacts as u32, POINTER_FEEDBACK_DEFAULT) };
        let handle = NonNull::new(handle).ok_or_else(last_error)?;
        Ok(Self { handle, api })
    }

    fn send(&self, frame: &[POINTER_TYPE_INFO], sync: impl FnOnce() -> bool) -> Result<(), u32> {
        if frame.is_empty() {
            return Ok(());
        }
        let submit = || unsafe {
            ((self.api.inject)(self.handle.as_ptr(), frame.as_ptr(), frame.len() as u32) != 0)
                .then_some(())
                .ok_or_else(last_error)
        };
        submit().or_else(|error| if sync() { submit() } else { Err(error) })
    }
}

impl Drop for Device {
    fn drop(&mut self) {
        unsafe { (self.api.destroy)(self.handle.as_ptr()) };
    }
}

fn last_error() -> u32 {
    let error = unsafe { GetLastError() };
    // Kinds are returned separately from Win32 error codes.
    if error == 0 {
        31 /* ERROR_GEN_FAILURE */
    } else {
        error
    }
}

#[repr(C)]
struct Sample {
    offset_x: i32,
    offset_y: i32,
    width: i32,
    height: i32,
    x: f32,
    y: f32,
    pressure: f32,
    major: f32,
    minor: f32,
    id: u32,
    rotation: u16,
    event: u8,
    tool: u8,
    buttons: u8,
    tilt: u8,
}

#[repr(C)]
struct Report {
    error: u32,
    repeat: u32,
}

impl Report {
    fn new(result: Result<(), u32>, active: bool) -> Self {
        Self {
            error: result.err().unwrap_or(0),
            repeat: u32::from(active),
        }
    }
}

fn is_contact(info: &POINTER_INFO) -> bool {
    info.pointerFlags & POINTER_FLAG_INCONTACT != 0
}

fn update_common(info: &mut POINTER_INFO, sample: &Sample, event: u8) {
    let in_contact = is_contact(info);
    info.pointerFlags = match event {
        HOVER => POINTER_FLAG_INRANGE | POINTER_FLAG_UPDATE,
        DOWN if !in_contact => CONTACT | POINTER_FLAG_DOWN,
        DOWN | MOVE => CONTACT | POINTER_FLAG_UPDATE,
        UP => POINTER_FLAG_UP,
        CANCEL | CANCEL_ALL => {
            POINTER_FLAG_CANCELED
                | if in_contact {
                    POINTER_FLAG_UP
                } else {
                    POINTER_FLAG_UPDATE
                }
        }
        LEAVE => POINTER_FLAG_UPDATE,
        BUTTON_ONLY => info.pointerFlags,
        _ => return,
    };
    if matches!(event, HOVER | DOWN | MOVE) {
        info.ptPixelLocation = POINT {
            x: (sample.x * sample.width as f32 + sample.offset_x as f32) as i32,
            y: (sample.y * sample.height as f32 + sample.offset_y as f32) as i32,
        };
    }
}

fn contact_rect(center: POINT, sample: &Sample) -> RECT {
    let angle = if sample.rotation == ROTATION_UNKNOWN {
        45
    } else {
        sample.rotation
    };
    let (sin, cos) = f32::from(angle).to_radians().sin_cos();
    let width = (cos * sample.major).abs() + (sin * sample.minor).abs();
    let height = (sin * sample.major).abs() + (cos * sample.minor).abs();
    RECT {
        left: center
            .x
            .saturating_sub((width / 2.0).floor() as i32)
            .max(sample.offset_x),
        top: center
            .y
            .saturating_sub((height / 2.0).floor() as i32)
            .max(sample.offset_y),
        right: center
            .x
            .saturating_add((width / 2.0).ceil() as i32)
            .min(sample.offset_x.saturating_add(sample.width)),
        bottom: center
            .y
            .saturating_add((height / 2.0).ceil() as i32)
            .min(sample.offset_y.saturating_add(sample.height)),
    }
}

fn touch_event(info: &mut POINTER_TOUCH_INFO, sample: &Sample, event: u8) {
    info.pointerInfo.pointerType = PT_TOUCH;
    info.pointerInfo.pointerId = sample.id;
    update_common(&mut info.pointerInfo, sample, event);
    info.touchMask = 0;
    info.pressure = 0;
    info.rcContact = RECT::default();
    if is_contact(&info.pointerInfo) {
        info.pressure = 512;
        if sample.pressure != 0.0 {
            info.touchMask |= TOUCH_MASK_PRESSURE;
            info.pressure = (sample.pressure * 1024.0) as u32;
        }
        if sample.major > 0.0 && sample.minor > 0.0 {
            info.touchMask |= TOUCH_MASK_CONTACTAREA;
            info.rcContact = contact_rect(info.pointerInfo.ptPixelLocation, sample);
        }
    }
    info.orientation = 0;
    if sample.rotation != ROTATION_UNKNOWN {
        info.touchMask |= TOUCH_MASK_ORIENTATION;
        info.orientation = u32::from(sample.rotation);
    }
}

fn pen_event(info: &mut POINTER_PEN_INFO, sample: &Sample, event: u8) {
    info.pointerInfo.pointerType = PT_PEN;
    update_common(&mut info.pointerInfo, sample, event);
    if sample.buttons == 0 {
        info.penFlags &= !PEN_FLAG_BARREL;
    } else {
        info.penFlags |= PEN_FLAG_BARREL;
    }
    if event == BUTTON_ONLY {
        return;
    }
    match sample.tool {
        0 => {} // LI_TOOL_TYPE_UNKNOWN
        2 => info.penFlags |= PEN_FLAG_ERASER,
        _ => info.penFlags &= !PEN_FLAG_ERASER,
    }
    info.penMask = 0;
    info.pressure = 0;
    if is_contact(&info.pointerInfo) && sample.pressure != 0.0 {
        info.penMask |= PEN_MASK_PRESSURE;
        info.pressure = (sample.pressure * 1024.0) as u32;
    }
    info.rotation = 0;
    info.tiltX = 0;
    info.tiltY = 0;
    if sample.rotation != ROTATION_UNKNOWN {
        info.penMask |= PEN_MASK_ROTATION;
        info.rotation = u32::from(sample.rotation);
        if sample.tilt != TILT_UNKNOWN {
            let rotation = -f32::from(sample.rotation).to_radians();
            let (sin, cos) = f32::from(sample.tilt).to_radians().sin_cos();
            info.penMask |= PEN_MASK_TILT_X | PEN_MASK_TILT_Y;
            info.tiltX = (rotation.sin() * sin).atan2(cos).to_degrees() as i32;
            info.tiltY = (rotation.cos() * sin).atan2(cos).to_degrees() as i32;
        }
    }
}

fn continuing(info: &POINTER_INFO) -> bool {
    info.pointerFlags & POINTER_FLAG_INRANGE != 0
}

fn update_flag(info: &mut POINTER_INFO) {
    info.pointerFlags = (info.pointerFlags & CONTACT) | POINTER_FLAG_UPDATE;
}

#[derive(Default)]
struct Touch {
    device: Option<Device>,
    frames: [POINTER_TYPE_INFO; MAX_TOUCH],
    count: usize,
}

impl Touch {
    fn pointer(&mut self, index: usize) -> &mut POINTER_TOUCH_INFO {
        // These slots are zero-initialized and are only used as touch entries.
        unsafe { &mut self.frames[index].Anonymous.touchInfo }
    }

    fn update(
        &mut self,
        api: &'static Api,
        sample: &Sample,
        sync: &mut impl FnMut() -> bool,
    ) -> Result<(), u32> {
        if sample.event == CANCEL_ALL {
            return self.cancel_all(sample, sync);
        }

        let known = self.frames[..self.count].iter().position(|frame| unsafe {
            frame.Anonymous.touchInfo.pointerInfo.pointerId == sample.id
        });
        let event = match (known, sample.event) {
            (Some(_), HOVER | DOWN | UP | MOVE | CANCEL | LEAVE) => sample.event,
            (None, HOVER | DOWN) => sample.event,
            // Resume a contact whose initial event didn't reach the host.
            (None, MOVE) => DOWN,
            _ => return Ok(()),
        };
        if known.is_none() && self.count == MAX_TOUCH {
            self.cancel_all(sample, sync)?;
        }
        if self.device.is_none() {
            self.device = Some(Device::open(api, PT_TOUCH, MAX_TOUCH)?);
        }
        let index = known.unwrap_or(self.count);
        if known.is_none() {
            self.frames[index] = POINTER_TYPE_INFO {
                r#type: PT_TOUCH,
                ..Default::default()
            };
            self.count += 1;
        }
        touch_event(self.pointer(index), sample, event);
        self.submit(sync)?;
        let info = &mut self.pointer(index).pointerInfo;
        if continuing(info) {
            update_flag(info);
        } else {
            self.count -= 1;
            self.frames.swap(index, self.count);
        }
        Ok(())
    }

    fn cancel_all(&mut self, sample: &Sample, sync: &mut impl FnMut() -> bool) -> Result<(), u32> {
        for i in 0..self.count {
            let slot = self.pointer(i);
            update_common(&mut slot.pointerInfo, sample, CANCEL_ALL);
            slot.touchMask = 0;
        }
        let result = self.submit(sync);
        self.count = 0;
        result
    }

    fn submit(&mut self, sync: &mut impl FnMut() -> bool) -> Result<(), u32> {
        let result = self.device.as_ref().map_or(Ok(()), |device| {
            device.send(&self.frames[..self.count], sync)
        });
        if result.is_err() {
            self.count = 0;
            self.device = None;
        }
        result
    }
}

#[derive(Default)]
struct Pen {
    device: Option<Device>,
    info: POINTER_PEN_INFO,
}

impl Pen {
    fn update(
        &mut self,
        api: &'static Api,
        sample: &Sample,
        sync: &mut impl FnMut() -> bool,
    ) -> Result<(), u32> {
        let active = continuing(&self.info.pointerInfo);
        let event = match (active, sample.event) {
            (true, HOVER | DOWN | UP | MOVE | CANCEL | LEAVE | CANCEL_ALL | BUTTON_ONLY)
            | (false, HOVER | DOWN) => sample.event,
            (false, MOVE) => DOWN,
            _ => return Ok(()),
        };
        if self.device.is_none() {
            self.device = Some(Device::open(api, PT_PEN, 1)?);
        }
        pen_event(&mut self.info, sample, event);
        self.submit(sync)?;
        if self.active() {
            update_flag(&mut self.info.pointerInfo);
        } else {
            self.info.pointerInfo.pointerFlags = 0;
        }
        Ok(())
    }

    fn active(&self) -> bool {
        continuing(&self.info.pointerInfo)
    }

    fn submit(&mut self, sync: &mut impl FnMut() -> bool) -> Result<(), u32> {
        let frame = POINTER_TYPE_INFO {
            r#type: PT_PEN,
            Anonymous: POINTER_TYPE_INFO_0 { penInfo: self.info },
        };
        let result = self
            .device
            .as_ref()
            .map_or(Ok(()), |device| device.send(&[frame], sync));
        if result.is_err() {
            self.info = POINTER_PEN_INFO::default();
            self.device = None;
        }
        result
    }
}

#[derive(Default)]
struct Context {
    touch: Touch,
    pen: Pen,
}

#[unsafe(no_mangle)]
extern "C" fn beam_win32_pointer_available() -> bool {
    api().is_some()
}

#[unsafe(no_mangle)]
extern "C" fn beam_win32_pointer_create() -> *mut Context {
    Box::into_raw(Box::new(Context::default()))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_pointer_free(context: *mut Context) {
    if !context.is_null() {
        drop(unsafe { Box::from_raw(context) });
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_pointer_update(
    context: *mut Context,
    sample: *const Sample,
    pen: bool,
    desktop: &mut Binding,
) -> Report {
    let (Some(context), Some(sample)) = (unsafe { context.as_mut() }, unsafe { sample.as_ref() })
    else {
        return Report::new(Ok(()), false);
    };
    let Some(api) = api() else {
        return Report::new(Err(ERROR_CALL_NOT_IMPLEMENTED), false);
    };
    let sync = &mut || desktop.synchronize();
    if pen {
        let result = context.pen.update(api, sample, sync);
        Report::new(result, context.pen.active())
    } else {
        let result = context.touch.update(api, sample, sync);
        Report::new(result, context.touch.count != 0)
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_win32_pointer_refresh(
    context: *mut Context,
    pen: bool,
    desktop: &mut Binding,
) -> Report {
    let Some(context) = (unsafe { context.as_mut() }) else {
        return Report::new(Ok(()), false);
    };
    let sync = &mut || desktop.synchronize();
    if pen && context.pen.active() {
        let result = context.pen.submit(sync);
        Report::new(result, context.pen.active())
    } else if !pen && context.touch.count != 0 {
        let result = context.touch.submit(sync);
        Report::new(result, context.touch.count != 0)
    } else {
        Report::new(Ok(()), false)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Mutex;
    use windows_sys::Win32::Foundation::{ERROR_INVALID_PARAMETER, SetLastError};

    #[derive(Default)]
    struct Effects {
        created: Vec<(i32, u32)>,
        destroyed: usize,
        frames: Vec<Vec<(u32, u32, u32)>>,
        fail: bool,
    }

    static EFFECTS: OnceLock<Mutex<Effects>> = OnceLock::new();

    fn effects() -> std::sync::MutexGuard<'static, Effects> {
        EFFECTS.get_or_init(Mutex::default).lock().unwrap()
    }

    unsafe extern "system" fn create(kind: i32, count: u32, _: i32) -> HSYNTHETICPOINTERDEVICE {
        effects().created.push((kind, count));
        NonNull::dangling().as_ptr()
    }

    unsafe extern "system" fn inject(
        _: HSYNTHETICPOINTERDEVICE,
        frame: *const POINTER_TYPE_INFO,
        count: u32,
    ) -> BOOL {
        let frame = unsafe { std::slice::from_raw_parts(frame, count as usize) };
        let mut effects = effects();
        if effects.fail {
            unsafe { SetLastError(ERROR_INVALID_PARAMETER) };
            return 0;
        }
        effects.frames.push(
            frame
                .iter()
                .map(|slot| {
                    if slot.r#type == PT_PEN {
                        let info = unsafe { slot.Anonymous.penInfo };
                        (
                            info.pointerInfo.pointerId,
                            info.pointerInfo.pointerFlags,
                            info.pressure,
                        )
                    } else {
                        let info = unsafe { slot.Anonymous.touchInfo };
                        (
                            info.pointerInfo.pointerId,
                            info.pointerInfo.pointerFlags,
                            info.pressure,
                        )
                    }
                })
                .collect(),
        );
        1
    }

    unsafe extern "system" fn destroy(_: HSYNTHETICPOINTERDEVICE) {
        effects().destroyed += 1;
    }

    static MOCK: Api = Api {
        create,
        inject,
        destroy,
    };

    fn sample(id: u32, event: u8) -> Sample {
        Sample {
            offset_x: 1920,
            offset_y: 0,
            width: 1920,
            height: 1080,
            x: 0.5,
            y: 0.5,
            pressure: 0.75,
            major: 15.0,
            minor: 5.0,
            id,
            rotation: 135,
            event,
            tool: 2,
            buttons: 1,
            tilt: 30,
        }
    }

    #[test]
    fn keeps_touch_frames_contiguous_and_recreates_failed_devices() {
        let mut touch = Touch::default();
        let mut sync = || false;
        touch.update(&MOCK, &sample(17, DOWN), &mut sync).unwrap();
        touch.update(&MOCK, &sample(19, DOWN), &mut sync).unwrap();
        assert_eq!(
            effects().frames.last().unwrap(),
            &[
                (17, CONTACT | POINTER_FLAG_UPDATE, 768),
                (19, CONTACT | POINTER_FLAG_DOWN, 768)
            ]
        );
        touch.update(&MOCK, &sample(17, UP), &mut sync).unwrap();
        assert_eq!(
            effects().frames.last().unwrap()[0],
            (17, POINTER_FLAG_UP, 0)
        );
        touch.submit(&mut sync).unwrap();
        assert_eq!(
            effects().frames.last().unwrap(),
            &[(19, CONTACT | POINTER_FLAG_UPDATE, 768)]
        );
        touch
            .update(&MOCK, &sample(0, CANCEL_ALL), &mut sync)
            .unwrap();
        assert_eq!(
            effects().frames.last().unwrap()[0].1,
            POINTER_FLAG_UP | POINTER_FLAG_CANCELED
        );
        assert_eq!(touch.count, 0);

        effects().fail = true;
        assert_eq!(
            touch.update(&MOCK, &sample(30, DOWN), &mut sync),
            Err(ERROR_INVALID_PARAMETER)
        );
        assert!(touch.device.is_none());
        assert_eq!(touch.count, 0);
        effects().fail = false;
        touch.update(&MOCK, &sample(30, MOVE), &mut sync).unwrap();
        assert_eq!(
            effects().frames.last().unwrap(),
            &[(30, CONTACT | POINTER_FLAG_DOWN, 768)]
        );
        drop(touch);
        assert_eq!(effects().created, [(PT_TOUCH, 10), (PT_TOUCH, 10)]);
        assert_eq!(effects().destroyed, 2);
    }

    #[test]
    fn preserves_pen_pressure_and_tool_flags_on_button_only_update() {
        let mut pen = POINTER_PEN_INFO::default();
        pen_event(&mut pen, &sample(0, DOWN), DOWN);
        assert_eq!(
            (
                pen.pointerInfo.ptPixelLocation.x,
                pen.pointerInfo.ptPixelLocation.y
            ),
            (2880, 540)
        );
        assert_eq!(pen.penFlags, PEN_FLAG_ERASER | PEN_FLAG_BARREL);
        assert_eq!(pen.pressure, 768);
        assert_eq!(
            pen.penMask,
            PEN_MASK_PRESSURE | PEN_MASK_ROTATION | PEN_MASK_TILT_X | PEN_MASK_TILT_Y
        );
        update_flag(&mut pen.pointerInfo);
        let mut button = sample(0, BUTTON_ONLY);
        button.buttons = 0;
        button.pressure = 0.0;
        button.rotation = ROTATION_UNKNOWN;
        button.tilt = TILT_UNKNOWN;
        pen_event(&mut pen, &button, BUTTON_ONLY);
        assert_eq!(pen.penFlags, PEN_FLAG_ERASER);
        assert_eq!((pen.pressure, pen.rotation), (768, 135));
        assert_eq!(pen.pointerInfo.pointerFlags, CONTACT | POINTER_FLAG_UPDATE);
    }

    #[test]
    fn contact_area_remains_valid_in_each_quadrant() {
        let mut contact = sample(2, DOWN);
        for angle in [45, 135, 225, 315] {
            contact.rotation = angle;
            let mut info = POINTER_TOUCH_INFO::default();
            touch_event(&mut info, &contact, DOWN);
            let center = info.pointerInfo.ptPixelLocation;
            let area = info.rcContact;
            assert!(area.left < center.x && center.x < area.right);
            assert!(area.top < center.y && center.y < area.bottom);
        }
    }

    #[test]
    #[ignore = "requires an interactive Windows 10 1809 or later desktop"]
    fn opens_and_releases_windows_pointer_devices() {
        let api = api().expect("Windows synthetic pointer APIs");
        let touch = Device::open(api, PT_TOUCH, MAX_TOUCH).expect("touch device");
        let pen = Device::open(api, PT_PEN, 1).expect("pen device");
        drop((pen, touch));
    }
}
