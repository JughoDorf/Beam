use std::{
    alloc::{Layout, alloc_zeroed, dealloc},
    ffi::c_void,
    ptr::{self, NonNull},
    sync::Arc,
};
use windows::Win32::{
    Foundation::{E_FAIL, E_INVALIDARG, E_OUTOFMEMORY, S_OK},
    Graphics::{
        Direct3D11::{
            D3D11_CPU_ACCESS_READ, D3D11_MAP_READ, D3D11_MAPPED_SUBRESOURCE, D3D11_TEXTURE2D_DESC,
            D3D11_USAGE_STAGING, ID3D11Device, ID3D11DeviceContext, ID3D11Texture2D,
        },
        Dxgi::Common::{DXGI_FORMAT, DXGI_SAMPLE_DESC},
    },
};
use windows_core::{HRESULT, Interface};

// Leave room past the visible pixels for FFmpeg's vectorized reads.
const PADDING: usize = 64;

struct Pixels {
    data: NonNull<u8>,
    len: usize,
    layout: Layout,
}

// The capture thread writes only while it exclusively owns the pixels. FFmpeg
// holds a read-only Arc and may release it on another thread.
unsafe impl Send for Pixels {}
unsafe impl Sync for Pixels {}

impl Pixels {
    fn new(len: usize) -> Option<Self> {
        let layout = Layout::from_size_align(len.checked_add(PADDING)?, 64).ok()?;
        let data = NonNull::new(unsafe { alloc_zeroed(layout) })?;
        Some(Self { data, len, layout })
    }
}

impl Drop for Pixels {
    fn drop(&mut self) {
        unsafe { dealloc(self.data.as_ptr(), self.layout) };
    }
}

#[derive(Default)]
pub struct Frame(Option<Arc<Pixels>>);

impl Frame {
    fn writable(&mut self, len: usize) -> Option<&mut Pixels> {
        let reuse = self
            .0
            .as_mut()
            .and_then(Arc::get_mut)
            .is_some_and(|pixels| pixels.len == len);
        if !reuse {
            self.0 = Some(Arc::new(Pixels::new(len)?));
        }
        self.0.as_mut().and_then(Arc::get_mut)
    }
}

#[repr(C)]
pub struct View {
    data: *mut u8,
    stride: i32,
}

type ReleaseBuffer = unsafe extern "C" fn(*mut c_void, *mut u8);
type CreateBuffer =
    unsafe extern "C" fn(*mut u8, usize, ReleaseBuffer, *mut c_void, i32) -> *mut c_void;

unsafe extern "C" fn release_pixels(opaque: *mut c_void, _data: *mut u8) {
    drop(unsafe { Arc::from_raw(opaque.cast::<Pixels>()) });
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_software_frame_new() -> *mut Frame {
    Box::into_raw(Box::new(Frame::default()))
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_software_frame_free(frame: *mut Frame) {
    if !frame.is_null() {
        drop(unsafe { Box::from_raw(frame) });
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_software_frame_prepare(frame: *mut Frame, len: usize) -> *mut u8 {
    if len == 0 {
        return ptr::null_mut();
    }
    unsafe { frame.as_mut() }
        .and_then(|frame| frame.writable(len))
        .map_or(ptr::null_mut(), |pixels| pixels.data.as_ptr())
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_software_frame_share(
    frame: *const Frame,
    data: *const u8,
    len: usize,
    create: CreateBuffer,
    readonly_flag: i32,
) -> *mut c_void {
    let Some(pixels) = (unsafe { frame.as_ref() }).and_then(|frame| frame.0.as_ref()) else {
        return ptr::null_mut();
    };
    if data != pixels.data.as_ptr() || len != pixels.len {
        return ptr::null_mut();
    }
    let opaque = Arc::into_raw(Arc::clone(pixels)).cast_mut().cast();
    let buffer = unsafe {
        create(
            pixels.data.as_ptr(),
            pixels.layout.size(),
            release_pixels,
            opaque,
            readonly_flag,
        )
    };
    // av_buffer_create leaves ownership with the caller on failure.
    if buffer.is_null() {
        unsafe { release_pixels(opaque, pixels.data.as_ptr()) };
    }
    buffer
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_software_staging_create(
    device: *mut c_void,
    width: u32,
    height: u32,
    format: DXGI_FORMAT,
    output: *mut *mut c_void,
) -> HRESULT {
    let (Some(device), Some(output)) = (
        unsafe { ID3D11Device::from_raw_borrowed(&device) },
        unsafe { output.as_mut() },
    ) else {
        return E_INVALIDARG;
    };
    *output = ptr::null_mut();
    let desc = D3D11_TEXTURE2D_DESC {
        Width: width,
        Height: height,
        MipLevels: 1,
        ArraySize: 1,
        Format: format,
        SampleDesc: DXGI_SAMPLE_DESC {
            Count: 1,
            Quality: 0,
        },
        Usage: D3D11_USAGE_STAGING,
        CPUAccessFlags: D3D11_CPU_ACCESS_READ.0 as u32,
        ..Default::default()
    };
    let mut texture = None;
    if let Err(error) = unsafe { device.CreateTexture2D(&desc, None, Some(&mut texture)) } {
        return error.code();
    }
    let Some(texture) = texture else {
        return E_FAIL;
    };
    *output = texture.into_raw();
    S_OK
}

struct Mapping<'a> {
    context: &'a ID3D11DeviceContext,
    texture: &'a ID3D11Texture2D,
}

impl Drop for Mapping<'_> {
    fn drop(&mut self) {
        unsafe { self.context.Unmap(self.texture, 0) };
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_software_readback(
    context: *mut c_void,
    texture: *mut c_void,
    frame: *mut Frame,
    width: i32,
    height: i32,
    pixel_pitch: i32,
    output: *mut View,
) -> HRESULT {
    let (Some(context), Some(texture), Some(frame), Some(output)) = (
        unsafe { ID3D11DeviceContext::from_raw_borrowed(&context) },
        unsafe { ID3D11Texture2D::from_raw_borrowed(&texture) },
        unsafe { frame.as_mut() },
        unsafe { output.as_mut() },
    ) else {
        return E_INVALIDARG;
    };
    if width <= 0 || height <= 0 || pixel_pitch <= 0 {
        return E_INVALIDARG;
    }
    let Some(width_bytes) = (width as usize).checked_mul(pixel_pitch as usize) else {
        return E_INVALIDARG;
    };
    let mut mapped = D3D11_MAPPED_SUBRESOURCE::default();
    if let Err(error) = unsafe { context.Map(texture, 0, D3D11_MAP_READ, 0, Some(&mut mapped)) } {
        return error.code();
    }
    let _mapping = Mapping { context, texture };
    let pitch = mapped.RowPitch as usize;
    let Ok(stride) = i32::try_from(mapped.RowPitch) else {
        return E_FAIL;
    };
    if mapped.pData.is_null() || pitch < width_bytes {
        return E_FAIL;
    }
    let Some(len) = pitch.checked_mul(height as usize) else {
        return E_FAIL;
    };
    let Some(pixels) = frame.writable(len) else {
        return E_OUTOFMEMORY;
    };
    let data = pixels.data.as_ptr();
    let end = len - pitch + width_bytes;
    unsafe {
        ptr::copy_nonoverlapping(mapped.pData.cast::<u8>(), data, end);
        ptr::write_bytes(data.add(end), 0, len - end);
    }
    *output = View { data, stride };
    S_OK
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Lease {
        data: *mut u8,
        release: ReleaseBuffer,
        opaque: *mut c_void,
    }

    impl Drop for Lease {
        fn drop(&mut self) {
            unsafe { (self.release)(self.opaque, self.data) };
        }
    }

    unsafe extern "C" fn retain(
        data: *mut u8,
        _: usize,
        release: ReleaseBuffer,
        opaque: *mut c_void,
        _: i32,
    ) -> *mut c_void {
        Box::into_raw(Box::new(Lease {
            data,
            release,
            opaque,
        }))
        .cast()
    }

    unsafe extern "C" fn fail(
        _: *mut u8,
        _: usize,
        _: ReleaseBuffer,
        _: *mut c_void,
        _: i32,
    ) -> *mut c_void {
        ptr::null_mut()
    }

    #[test]
    fn frame_reuses_aligned_memory_and_padding_stays_initialized() {
        let mut frame = Frame::default();
        let ptr = unsafe { beam_software_frame_prepare(&mut frame, 513) };
        assert!(!ptr.is_null());
        assert_eq!(ptr.addr() % 64, 0);
        unsafe { ptr::write_bytes(ptr, 0xa5, 513) };
        assert_eq!(unsafe { beam_software_frame_prepare(&mut frame, 513) }, ptr);
        assert_eq!(unsafe { ptr::read(ptr.add(512)) }, 0xa5);
        for i in 513..513 + PADDING {
            assert_eq!(unsafe { ptr::read(ptr.add(i)) }, 0);
        }
    }

    #[test]
    fn borrowed_pixels_outlive_capture_image_and_remain_immutable() {
        let mut frame = Frame::default();
        let len = 1024;
        let original = unsafe { beam_software_frame_prepare(&mut frame, len) };
        assert!(!original.is_null());
        unsafe { original.write(42) };
        let lease = unsafe { beam_software_frame_share(&frame, original, len, retain, 1) };
        assert!(!lease.is_null());
        let lease: Box<Lease> = unsafe { Box::from_raw(lease.cast()) };
        let next = unsafe { beam_software_frame_prepare(&mut frame, len) };
        assert!(!next.is_null());
        assert_ne!(next, original);
        unsafe { next.write(24) };
        drop(frame);
        assert_eq!(unsafe { lease.data.read() }, 42);
    }

    #[test]
    fn invalid_and_failed_shares_do_not_retain_capture_memory() {
        let mut frame = Frame::default();
        let ptr = unsafe { beam_software_frame_prepare(&mut frame, 256) };
        assert!(!ptr.is_null());
        assert!(unsafe { beam_software_frame_share(&frame, ptr, 255, retain, 1) }.is_null());
        assert!(unsafe { beam_software_frame_share(&frame, ptr, 256, fail, 1) }.is_null());
        assert_eq!(unsafe { beam_software_frame_prepare(&mut frame, 256) }, ptr);
    }
}
