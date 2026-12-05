use std::{ffi::c_void, ptr, slice};
use windows::Win32::{
    Foundation::{E_FAIL, E_INVALIDARG, HANDLE, S_OK},
    Graphics::{
        Direct3D11::{
            D3D11_BIND_CONSTANT_BUFFER, D3D11_BIND_SHADER_RESOURCE, D3D11_BUFFER_DESC,
            D3D11_RENDER_TARGET_VIEW_DESC, D3D11_RTV_DIMENSION_TEXTURE2D, D3D11_SUBRESOURCE_DATA,
            D3D11_TEXTURE2D_DESC, D3D11_USAGE_IMMUTABLE, D3D11_VIEWPORT, ID3D11Buffer,
            ID3D11DepthStencilView, ID3D11Device, ID3D11Device1, ID3D11DeviceContext,
            ID3D11PixelShader, ID3D11RenderTargetView, ID3D11ShaderResourceView, ID3D11Texture2D,
            ID3D11VertexShader,
        },
        Dxgi::{Common::*, IDXGIKeyedMutex},
    },
};
use windows_core::{HRESULT, Interface, Result};

#[repr(C)]
struct Shaders {
    vertex: *mut c_void,
    pixel: *mut c_void,
    pixel_fp16: *mut c_void,
}

#[repr(C)]
pub struct Output {
    texture: *mut c_void,
    y_or_yuv: Shaders,
    uv: Shaders,
    format: DXGI_FORMAT,
    source_width: i32,
    source_height: i32,
    width: i32,
    height: i32,
    rotation: i32,
}

struct Viewports {
    planes: [D3D11_VIEWPORT; 3],
    chroma: D3D11_VIEWPORT,
}

impl Viewports {
    fn new(x: f32, y: f32, width: f32, height: f32, plane_height: f32) -> Self {
        let luma = D3D11_VIEWPORT {
            TopLeftX: x,
            TopLeftY: y,
            Width: width,
            Height: height,
            MinDepth: 0.0,
            MaxDepth: 1.0,
        };
        let mut planes = [luma; 3];
        planes[1].TopLeftY += plane_height;
        planes[2].TopLeftY = planes[1].TopLeftY + plane_height;
        let chroma = D3D11_VIEWPORT {
            TopLeftX: x / 2.0,
            TopLeftY: y / 2.0,
            Width: width / 2.0,
            Height: height / 2.0,
            ..luma
        };
        Self { planes, chroma }
    }

    fn fit(input: (i32, i32), output: (i32, i32)) -> Self {
        let (source_width, source_height) = (input.0 as f32, input.1 as f32);
        let (width, height) = (output.0 as f32, output.1 as f32);
        let scale = (width / source_width).min(height / source_height);
        let fitted_width = source_width * scale;
        let fitted_height = source_height * scale;
        Self::new(
            (width - fitted_width) / 2.0,
            (height - fitted_height) / 2.0,
            fitted_width,
            fitted_height,
            height,
        )
    }
}

struct OutputFormat {
    y_or_yuv: DXGI_FORMAT,
    uv: Option<DXGI_FORMAT>,
    planes: usize,
}

impl OutputFormat {
    fn new(format: DXGI_FORMAT) -> Result<Self> {
        let (y_or_yuv, uv, planes) = match format {
            DXGI_FORMAT_NV12 => (DXGI_FORMAT_R8_UNORM, Some(DXGI_FORMAT_R8G8_UNORM), 1),
            DXGI_FORMAT_P010 => (DXGI_FORMAT_R16_UNORM, Some(DXGI_FORMAT_R16G16_UNORM), 1),
            DXGI_FORMAT_AYUV => (DXGI_FORMAT_R8G8B8A8_UINT, None, 1),
            DXGI_FORMAT_R16_UINT => (DXGI_FORMAT_R16_UINT, None, 3),
            DXGI_FORMAT_Y410 => (DXGI_FORMAT_R10G10B10A2_UINT, None, 1),
            _ => return Err(E_INVALIDARG.into()),
        };
        Ok(Self {
            y_or_yuv,
            uv,
            planes,
        })
    }
}

struct Pass {
    target: Option<ID3D11RenderTargetView>,
    vertex: ID3D11VertexShader,
    pixel: ID3D11PixelShader,
    pixel_fp16: ID3D11PixelShader,
}

impl Pass {
    // Each shader pointer is borrowed from C++ while this pass is constructed.
    unsafe fn new(
        device: &ID3D11Device,
        output: &ID3D11Texture2D,
        format: DXGI_FORMAT,
        shaders: &Shaders,
    ) -> Result<Self> {
        let vertex = unsafe { ID3D11VertexShader::from_raw_borrowed(&shaders.vertex) }
            .ok_or(E_INVALIDARG)?;
        let pixel =
            unsafe { ID3D11PixelShader::from_raw_borrowed(&shaders.pixel) }.ok_or(E_INVALIDARG)?;
        let pixel_fp16 = unsafe { ID3D11PixelShader::from_raw_borrowed(&shaders.pixel_fp16) }
            .ok_or(E_INVALIDARG)?;
        let desc = D3D11_RENDER_TARGET_VIEW_DESC {
            Format: format,
            ViewDimension: D3D11_RTV_DIMENSION_TEXTURE2D,
            ..Default::default()
        };
        let mut target = None;
        unsafe { device.CreateRenderTargetView(output, Some(&desc), Some(&mut target))? };
        if target.is_none() {
            return Err(E_FAIL.into());
        }
        Ok(Self {
            target,
            vertex: vertex.clone(),
            pixel: pixel.clone(),
            pixel_fp16: pixel_fp16.clone(),
        })
    }

    fn draw(&self, context: &ID3D11DeviceContext, viewports: &[D3D11_VIEWPORT], fp16: bool) {
        let pixel = if fp16 { &self.pixel_fp16 } else { &self.pixel };
        unsafe {
            context.OMSetRenderTargets(
                Some(slice::from_ref(&self.target)),
                None::<&ID3D11DepthStencilView>,
            );
            context.VSSetShader(&self.vertex, None);
            context.PSSetShader(pixel, None);
            context.RSSetViewports(Some(viewports));
            context.Draw(3 * viewports.len() as u32, 0);
        }
    }
}

pub struct SharedImage {
    view: Option<ID3D11ShaderResourceView>,
    mutex: IDXGIKeyedMutex,
}

pub struct Converter {
    context: ID3D11DeviceContext,
    device: ID3D11Device,
    shared_device: ID3D11Device1,
    y_or_yuv: Pass,
    uv: Option<Pass>,
    fit: Viewports,
    full: Viewports,
    planes: usize,
    black: Option<ID3D11ShaderResourceView>,
}

fn create_constants<T>(device: &ID3D11Device, bytes: &[T; 4]) -> Result<Option<ID3D11Buffer>> {
    let desc = D3D11_BUFFER_DESC {
        ByteWidth: size_of_val(bytes) as u32,
        Usage: D3D11_USAGE_IMMUTABLE,
        BindFlags: D3D11_BIND_CONSTANT_BUFFER.0 as u32,
        ..Default::default()
    };
    let data = D3D11_SUBRESOURCE_DATA {
        pSysMem: bytes.as_ptr().cast(),
        ..Default::default()
    };
    let mut buffer = None;
    unsafe { device.CreateBuffer(&desc, Some(&data), Some(&mut buffer))? };
    Ok(buffer)
}

fn image_view(
    device: &ID3D11Device,
    texture: &ID3D11Texture2D,
) -> Result<Option<ID3D11ShaderResourceView>> {
    let mut view = None;
    unsafe { device.CreateShaderResourceView(texture, None, Some(&mut view))? };
    Ok(view)
}

fn create_black(device: &ID3D11Device) -> Result<Option<ID3D11ShaderResourceView>> {
    let desc = D3D11_TEXTURE2D_DESC {
        Width: 32,
        Height: 32,
        MipLevels: 1,
        ArraySize: 1,
        Format: DXGI_FORMAT_B8G8R8A8_UNORM,
        SampleDesc: DXGI_SAMPLE_DESC {
            Count: 1,
            Quality: 0,
        },
        Usage: D3D11_USAGE_IMMUTABLE,
        BindFlags: D3D11_BIND_SHADER_RESOURCE.0 as u32,
        ..Default::default()
    };
    let bytes = [0u8; 4 * 32 * 32];
    let data = D3D11_SUBRESOURCE_DATA {
        pSysMem: bytes.as_ptr().cast(),
        SysMemPitch: 4 * 32,
        SysMemSlicePitch: 0,
    };
    let mut texture = None;
    unsafe { device.CreateTexture2D(&desc, Some(&data), Some(&mut texture))? };
    image_view(device, &texture.ok_or(E_FAIL)?)
}

impl Converter {
    // The texture and shader pointers in output must be live for construction.
    unsafe fn new(context: &ID3D11DeviceContext, output: &Output) -> Result<Self> {
        if [
            output.source_width,
            output.source_height,
            output.width,
            output.height,
        ]
        .into_iter()
        .any(|dimension| dimension <= 0)
            || !(0..=3).contains(&output.rotation)
        {
            return Err(E_INVALIDARG.into());
        }
        let texture =
            unsafe { ID3D11Texture2D::from_raw_borrowed(&output.texture) }.ok_or(E_INVALIDARG)?;
        let format = OutputFormat::new(output.format)?;
        let device = unsafe { context.GetDevice()? };
        let shared_device = device.cast()?;
        let fit = Viewports::fit(
            (output.source_width, output.source_height),
            (output.width, output.height),
        );
        let full = Viewports::new(
            0.0,
            0.0,
            output.width as f32,
            output.height as f32,
            output.height as f32,
        );
        let y_or_yuv = unsafe { Pass::new(&device, texture, format.y_or_yuv, &output.y_or_yuv)? };
        let uv = format
            .uv
            .map(|format| unsafe { Pass::new(&device, texture, format, &output.uv) })
            .transpose()?;
        let black = if uv.is_some() {
            None
        } else {
            create_black(&device)?
        };
        let subsample = create_constants(
            &device,
            &[
                1.0 / fit.planes[0].Width,
                1.0 / fit.planes[0].Height,
                0.0,
                0.0,
            ],
        )?;
        let rotation = create_constants(&device, &[-output.rotation, 0, 0, 0])?;
        unsafe {
            context.VSSetConstantBuffers(0, Some(&[subsample, rotation]));
            if let Some(uv) = &uv {
                context.ClearRenderTargetView(y_or_yuv.target.as_ref(), &[0.0; 4]);
                context.ClearRenderTargetView(uv.target.as_ref(), &[0.5; 4]);
            }
        }
        Ok(Self {
            context: context.clone(),
            device,
            shared_device,
            y_or_yuv,
            uv,
            fit,
            full,
            planes: format.planes,
            black,
        })
    }

    fn open_image(&self, shared: HANDLE) -> Result<SharedImage> {
        let texture: ID3D11Texture2D = unsafe { self.shared_device.OpenSharedResource1(shared)? };
        let mutex = texture.cast()?;
        let view = image_view(&self.device, &texture)?;
        Ok(SharedImage { view, mutex })
    }

    fn draw_passes(
        &self,
        view: &Option<ID3D11ShaderResourceView>,
        viewports: &Viewports,
        fp16: bool,
    ) {
        unsafe {
            self.context
                .PSSetShaderResources(0, Some(slice::from_ref(view)))
        };
        self.y_or_yuv
            .draw(&self.context, &viewports.planes[..self.planes], fp16);
        if let Some(uv) = &self.uv {
            uv.draw(&self.context, slice::from_ref(&viewports.chroma), fp16);
        }
    }

    fn draw(&mut self, image: &SharedImage, input_format: DXGI_FORMAT) -> HRESULT {
        // Windows also returns WAIT_ABANDONED and WAIT_TIMEOUT as positive
        // HRESULTs. Only S_OK grants exclusive access to the shared texture.
        let status =
            unsafe { (image.mutex.vtable().AcquireSync)(image.mutex.as_raw(), 0, u32::MAX) };
        if status != S_OK {
            return status;
        }
        let fp16 = input_format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        if let Some(black) = self.black.take() {
            self.draw_passes(&Some(black), &self.full, fp16);
        }
        self.draw_passes(&image.view, &self.fit, fp16);
        let status = unsafe { (image.mutex.vtable().ReleaseSync)(image.mutex.as_raw(), 0) };
        unsafe { self.context.PSSetShaderResources(0, Some(&[None])) };
        status
    }
}

/// # Safety
/// The context and all non-null interfaces described by output must be live
/// and on the same device. status must be writable. The context must be used
/// by the encoder thread exclusively.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_d3d11_converter_create(
    context: *mut c_void,
    output: &Output,
    status: &mut HRESULT,
) -> *mut Converter {
    let Some(context) = (unsafe { ID3D11DeviceContext::from_raw_borrowed(&context) }) else {
        *status = E_INVALIDARG;
        return ptr::null_mut();
    };
    match unsafe { Converter::new(context, output) } {
        Ok(converter) => {
            *status = S_OK;
            Box::into_raw(Box::new(converter))
        }
        Err(error) => {
            *status = error.code();
            ptr::null_mut()
        }
    }
}

/// # Safety
/// converter must be a live handle from beam_d3d11_converter_create.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_d3d11_converter_free(converter: *mut Converter) {
    drop(unsafe { Box::from_raw(converter) });
}

/// # Safety
/// converter and shared must be live handles. shared must identify an encoder
/// input texture and status must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_d3d11_converter_open_image(
    converter: &Converter,
    shared: HANDLE,
    status: &mut HRESULT,
) -> *mut SharedImage {
    match converter.open_image(shared) {
        Ok(image) => {
            *status = S_OK;
            Box::into_raw(Box::new(image))
        }
        Err(error) => {
            *status = error.code();
            ptr::null_mut()
        }
    }
}

/// # Safety
/// image must be a live handle from beam_d3d11_converter_open_image.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_d3d11_converter_free_image(image: *mut SharedImage) {
    drop(unsafe { Box::from_raw(image) });
}

/// # Safety
/// converter and image must be live handles on the same encoder device.
/// The caller must have exclusive use of the converter and its context.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_d3d11_converter_draw(
    converter: &mut Converter,
    image: &SharedImage,
    format: DXGI_FORMAT,
) -> HRESULT {
    converter.draw(image, format)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn landscape_and_portrait_keep_aspect_and_scale_chroma() {
        let landscape = Viewports::fit((1920, 1200), (1280, 720));
        let luma = landscape.planes[0];
        assert_eq!(
            [luma.TopLeftX, luma.TopLeftY, luma.Width, luma.Height],
            [64.0, 0.0, 1152.0, 720.0]
        );
        let chroma = landscape.chroma;
        assert_eq!(
            [
                chroma.TopLeftX,
                chroma.TopLeftY,
                chroma.Width,
                chroma.Height
            ],
            [32.0, 0.0, 576.0, 360.0]
        );

        let portrait = Viewports::fit((1200, 1920), (1280, 720));
        let luma = portrait.planes[0];
        assert_eq!(
            [luma.TopLeftX, luma.TopLeftY, luma.Width, luma.Height],
            [415.0, 0.0, 450.0, 720.0]
        );
        let wide = Viewports::fit((1920, 1080), (1280, 960));
        assert_eq!(wide.planes[0].TopLeftY, 120.0);
        assert_eq!(wide.chroma.TopLeftY, 60.0);
    }

    #[test]
    fn p010_and_planar_444_keep_distinct_render_target_layouts() {
        let geometry = Viewports::fit((1920, 1080), (1280, 960));
        assert_eq!(
            geometry.planes.map(|plane| plane.TopLeftY),
            [120.0, 1080.0, 2040.0]
        );
        let p010 = OutputFormat::new(DXGI_FORMAT_P010).unwrap();
        assert_eq!(
            (p010.y_or_yuv, p010.uv, p010.planes),
            (DXGI_FORMAT_R16_UNORM, Some(DXGI_FORMAT_R16G16_UNORM), 1)
        );
        let planar = OutputFormat::new(DXGI_FORMAT_R16_UINT).unwrap();
        assert_eq!(
            (planar.y_or_yuv, planar.uv, planar.planes),
            (DXGI_FORMAT_R16_UINT, None, 3)
        );
        assert!(OutputFormat::new(DXGI_FORMAT_B8G8R8A8_UNORM).is_err());
    }
}
