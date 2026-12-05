use windows_sys::Win32::{
    Foundation::RECT,
    Graphics::Gdi::{
        BI_RGB, BITMAPINFO, BITMAPINFOHEADER, DIB_RGB_COLORS, HDC, SRCCOPY, StretchDIBits,
    },
};

const SIZE: usize = 32;
const PIXELS: usize = SIZE * SIZE;

// 32×32 alpha masks of the matching SVGs in client/app/res. The original
// artwork is shared with the 2.4.0 QML controls; the theme supplies the ink.
const ATLAS: &[u8; PIXELS * 21] = include_bytes!("icons.alpha");

#[derive(Clone, Copy)]
pub enum Icon {
    Refresh,
    Add,
    Settings,
    Gamepad,
    Monitor,
    Eye,
    Control,
    Expand,
    Contain,
    Pip,
    PipOff,
    Sound,
    SoundOff,
    Chevron,
    Grid,
    List,
    More,
    Sleep,
    Search,
    Update,
    Back,
}

pub fn paint(dc: HDC, area: RECT, icon: Icon, ink: u32, surface: u32) {
    let start = icon as usize * PIXELS;
    let mut image = [0; PIXELS];
    for (out, &alpha) in image.iter_mut().zip(&ATLAS[start..start + PIXELS]) {
        *out = mix(surface, ink, u32::from(alpha));
    }
    let info = BITMAPINFO {
        bmiHeader: BITMAPINFOHEADER {
            biSize: std::mem::size_of::<BITMAPINFOHEADER>() as u32,
            biWidth: SIZE as i32,
            biHeight: -(SIZE as i32),
            biPlanes: 1,
            biBitCount: 32,
            biCompression: BI_RGB,
            ..Default::default()
        },
        ..Default::default()
    };
    unsafe {
        StretchDIBits(
            dc,
            area.left,
            area.top,
            area.right - area.left,
            area.bottom - area.top,
            0,
            0,
            SIZE as i32,
            SIZE as i32,
            image.as_ptr().cast(),
            &info,
            DIB_RGB_COLORS,
            SRCCOPY,
        );
    }
}

pub fn mix(base: u32, ink: u32, alpha: u32) -> u32 {
    let blend = |shift: u32| -> u32 {
        let a = (base >> shift) & 0xff_u32;
        let b = (ink >> shift) & 0xff_u32;
        ((a * (255 - alpha) + b * alpha + 127) / 255) << shift
    };
    blend(16) | blend(8) | blend(0)
}

pub fn center(area: RECT, size: i32) -> RECT {
    let left = (area.left + area.right - size) / 2;
    let top = (area.top + area.bottom - size) / 2;
    RECT {
        left,
        top,
        right: left + size,
        bottom: top + size,
    }
}
