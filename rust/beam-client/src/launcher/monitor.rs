use std::{
    cell::RefCell,
    collections::HashMap,
    ptr,
    sync::mpsc::{self, Receiver, TryRecvError},
    thread,
    time::{Duration, Instant},
};

use tokio::sync::oneshot;
use windows::Win32::{
    Graphics::Imaging::{
        CLSID_WICImagingFactory, GUID_WICPixelFormat32bppBGR, IWICImagingFactory,
        WICBitmapDitherTypeNone, WICBitmapPaletteTypeCustom, WICDecodeMetadataCacheOnDemand,
    },
    System::Com::{
        CLSCTX_INPROC_SERVER, COINIT_MULTITHREADED, CoCreateInstance, CoInitializeEx,
        CoUninitialize,
    },
};
use windows_sys::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::{
        BI_RGB, BITMAPINFO, BITMAPINFOHEADER, DIB_RGB_COLORS, HDC, SRCCOPY, StretchDIBits,
    },
    UI::WindowsAndMessaging::*,
};

use super::{HOST, HOST_RIGHT, Host, Source, cards, combo, connection_runtime};
use crate::probe_saved;

const REFRESH_INTERVAL: Duration = Duration::from_secs(18);

pub struct Online {
    pub response_ms: u128,
    pub displays: Option<(usize, u32)>,
    pub thumbnail: Option<Thumbnail>,
    pub busy: bool,
    pub controls: &'static str,
}

pub enum Status {
    Online(Online),
    NeedsSignIn,
    Unreachable,
}

struct Checked {
    status: Status,
    at: Instant,
}

thread_local! {
    // Owner-draw notifications can run during native list updates while Launcher
    // is mutably borrowed. Keep the read-only painting data accessible then.
    static CHECKED: RefCell<HashMap<String, Checked>> = RefCell::new(HashMap::new());
}

pub fn snapshot<T>(id: &str, read: impl FnOnce(Option<&Status>) -> T) -> T {
    CHECKED.with_borrow(|checked| read(checked.get(id).map(|value| &value.status)))
}

pub fn offline(id: &str) -> bool {
    snapshot(id, |status| matches!(status, Some(Status::Unreachable)))
}

pub fn needs_sign_in(id: &str) -> bool {
    snapshot(id, |status| matches!(status, Some(Status::NeedsSignIn)))
}

pub fn invalidate(id: &str) {
    CHECKED.with_borrow_mut(|checked| checked.remove(id));
}

struct Check {
    result: Receiver<(String, Status)>,
    cancel: Option<oneshot::Sender<()>>,
}

#[derive(Default)]
pub struct Monitor {
    check: Option<Check>,
    cursor: usize,
}

impl Monitor {
    pub fn cancel(&mut self) {
        if let Some(check) = self.check.as_mut()
            && let Some(cancel) = check.cancel.take()
        {
            let _ = cancel.send(());
        }
    }

    pub fn reset(&mut self) {
        self.cancel();
        self.cursor = 0;
        CHECKED.with_borrow_mut(HashMap::clear);
    }

    pub fn reconcile(&mut self, old: &[Host], new: &[Host]) {
        self.cancel();
        let previous: HashMap<_, _> = old.iter().map(|host| (&host.profile.id, host)).collect();
        let kept: std::collections::HashSet<_> = new
            .iter()
            .filter_map(|host| {
                previous
                    .get(&host.profile.id)
                    .filter(|old| {
                        old.source == host.source && old.profile.routes == host.profile.routes
                    })
                    .map(|_| &host.profile.id)
            })
            .collect();
        CHECKED.with_borrow_mut(|checked| checked.retain(|id, _| kept.contains(id)));
    }

    pub fn refresh(&mut self) {
        self.cancel();
        CHECKED.with_borrow_mut(|checked| {
            for value in checked.values_mut() {
                value.at = value.at.checked_sub(REFRESH_INTERVAL).unwrap_or(value.at);
            }
        });
    }

    pub fn tick(
        &mut self,
        window: HWND,
        hosts: &[Host],
        projected: &[usize],
        grid: bool,
        allow_tunnel: impl Fn(&Host) -> bool,
    ) -> bool {
        let mut visibility_changed = false;
        if let Some(check) = self.check.as_ref() {
            match check.result.try_recv() {
                Err(TryRecvError::Empty) => (),
                result => {
                    if let Ok((id, status)) = result
                        && check.cancel.is_some()
                    {
                        visibility_changed = offline(&id) != matches!(status, Status::Unreachable);
                        CHECKED.with_borrow_mut(|checked| {
                            checked.insert(
                                id,
                                Checked {
                                    status,
                                    at: Instant::now(),
                                },
                            );
                            let mut images: Vec<_> = checked.values_mut()
                                .filter(|entry| matches!(&entry.status, Status::Online(info) if info.thumbnail.is_some()))
                                .collect();
                            if images.len() > 24 {
                                images.sort_unstable_by_key(|entry| entry.at);
                                let excess = images.len() - 24;
                                for entry in images.into_iter().take(excess) {
                                    if let Status::Online(info) = &mut entry.status {
                                        info.thumbnail = None;
                                    }
                                }
                            }
                        });
                        cards::repaint(window);
                    }
                    self.check = None;
                }
            }
        }
        if self.check.is_some() || hosts.is_empty() {
            return visibility_changed;
        }
        let rows = [visible_rows(window, HOST), visible_rows(window, HOST_RIGHT)];
        // Include hidden computers so a returning host reappears automatically.
        for offset in 0..hosts.len() {
            let index = (self.cursor + offset) % hosts.len();
            let host = &hosts[index];
            if host.uses_beam_connect() && !allow_tunnel(host) {
                continue;
            }
            let id = &host.profile.id;
            let due = CHECKED.with_borrow(|checked| {
                checked
                    .get(id)
                    .is_none_or(|value| value.at.elapsed() >= REFRESH_INTERVAL)
            });
            if due {
                let thumbnail = projected.binary_search(&index).ok().is_some_and(|slot| {
                    let card = cards::Card::in_projection(slot, grid);
                    rows[usize::from(card.control == HOST_RIGHT)].contains(&card.row)
                });
                self.cursor = (index + 1) % hosts.len();
                self.start(id.clone(), host.address(), host.source.clone(), thumbnail);
                break;
            }
        }
        visibility_changed
    }

    fn start(&mut self, id: String, address: String, source: Option<Source>, thumbnail: bool) {
        let (send, receive) = mpsc::channel();
        let (cancel, stopped) = oneshot::channel();
        let worker = thread::Builder::new()
            .name("Beam computer status".into())
            .spawn(move || {
                let Ok(runtime) = connection_runtime() else {
                    return;
                };
                let status = runtime.block_on(async {
                    tokio::select! {
                        biased;
                        _ = stopped => None,
                        status = check(source.as_ref(), &address, &id, thumbnail) => Some(status),
                    }
                });
                if let Some(status) = status {
                    let _ = send.send((id, status));
                }
            });
        if worker.is_ok() {
            self.check = Some(Check {
                result: receive,
                cancel: Some(cancel),
            });
        }
    }
}

fn visible_rows(window: HWND, control: i32) -> std::ops::Range<usize> {
    let list = unsafe { GetDlgItem(window, control) };
    let mut area = RECT::default();
    if unsafe { GetClientRect(list, &mut area) } == 0 {
        return 0..0;
    }
    let offset = cards::offset(list).max(0) as usize;
    let height = combo(window, control, LB_GETITEMHEIGHT, 0, 0);
    if height <= 0 {
        return 0..0;
    }
    let height = height as usize;
    offset / height..(offset + area.bottom.max(0) as usize).div_ceil(height)
}

pub(super) async fn check(
    source: Option<&Source>,
    address: &str,
    id: &str,
    thumbnail: bool,
) -> Status {
    let host = match source {
        Some(source) => probe_saved(id, source.borrowed()).await.ok(),
        None => None,
    };
    let Some(host) = host else {
        return match tokio::time::timeout(Duration::from_secs(1), crate::probe(address)).await {
            Ok(Ok(info)) if info.uniqueid == id => Status::NeedsSignIn,
            _ => Status::Unreachable,
        };
    };
    let mut info = Online {
        response_ms: host.response_time.as_millis().max(1),
        displays: None,
        thumbnail: None,
        busy: host.info.active_sessions.is_some_and(|count| count > 0),
        controls: if host.info.allows_desktop_control() {
            "Клавиатура и мышь"
        } else if host.info.allows_gamepad() {
            "Просмотр + геймпад"
        } else {
            "Только просмотр"
        },
    };
    if host.info.beam_server == Some(1)
        && host.info.discovery_only != Some(1)
        && let Ok(apps) = host.apps().await
    {
        let physical = apps.iter().filter(|app| app.is_physical_display());
        let count = physical.clone().count();
        let main = physical
            .clone()
            .find(|app| app.primary == 1)
            .or_else(|| physical.clone().next());
        if let Some(app) = main {
            info.displays = Some((count, app.refresh));
            if thumbnail
                && host.info.preview_supported == Some(1)
                && host.info.active_sessions == Some(0)
                && let Ok(jpeg) = host.preview(app.id).await
            {
                info.thumbnail = Thumbnail::decode(&jpeg);
            }
        }
    }
    Status::Online(info)
}

struct Apartment;

impl Drop for Apartment {
    fn drop(&mut self) {
        unsafe { CoUninitialize() };
    }
}

pub struct Thumbnail {
    width: u32,
    height: u32,
    pixels: Vec<u8>,
}

impl Thumbnail {
    pub(super) fn decode(jpeg: &[u8]) -> Option<Self> {
        if !jpeg.starts_with(&[0xff, 0xd8, 0xff]) {
            return None;
        }
        unsafe {
            CoInitializeEx(None, COINIT_MULTITHREADED).ok().ok()?;
            let _apartment = Apartment;
            let factory: IWICImagingFactory =
                CoCreateInstance(&CLSID_WICImagingFactory, None, CLSCTX_INPROC_SERVER).ok()?;
            let stream = factory.CreateStream().ok()?;
            // The input remains borrowed until all WIC objects have been dropped.
            stream.InitializeFromMemory(jpeg).ok()?;
            let decoder = factory
                .CreateDecoderFromStream(&stream, ptr::null(), WICDecodeMetadataCacheOnDemand)
                .ok()?;
            let frame = decoder.GetFrame(0).ok()?;
            let (mut width, mut height) = (0, 0);
            frame.GetSize(&mut width, &mut height).ok()?;
            if !(1..=256).contains(&width) || !(1..=256).contains(&height) {
                return None;
            }
            let converter = factory.CreateFormatConverter().ok()?;
            converter
                .Initialize(
                    &frame,
                    &GUID_WICPixelFormat32bppBGR,
                    WICBitmapDitherTypeNone,
                    None,
                    0.0,
                    WICBitmapPaletteTypeCustom,
                )
                .ok()?;
            let mut pixels = vec![0; (width * height * 4) as usize];
            converter
                .CopyPixels(ptr::null(), width * 4, &mut pixels)
                .ok()?;
            Some(Self {
                width,
                height,
                pixels,
            })
        }
    }

    #[cfg(feature = "native-ui")]
    pub(super) fn rgba(mut self) -> (u32, u32, Vec<u8>) {
        for pixel in self.pixels.chunks_exact_mut(4) {
            pixel.swap(0, 2);
            pixel[3] = 255;
        }
        (self.width, self.height, self.pixels)
    }

    pub fn paint(&self, dc: HDC, rect: RECT) {
        let width = self.width as i32;
        let height = self.height as i32;
        let available_width = rect.right - rect.left;
        let available_height = rect.bottom - rect.top;
        let out_width = available_width
            .min(available_height * width / height)
            .max(1);
        let out_height = (out_width * height / width).max(1);
        let info = BITMAPINFO {
            bmiHeader: BITMAPINFOHEADER {
                biSize: std::mem::size_of::<BITMAPINFOHEADER>() as u32,
                biWidth: width,
                biHeight: -height,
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
                rect.left + (available_width - out_width) / 2,
                rect.top + (available_height - out_height) / 2,
                out_width,
                out_height,
                0,
                0,
                width,
                height,
                self.pixels.as_ptr().cast(),
                &info,
                DIB_RGB_COLORS,
                SRCCOPY,
            );
        }
    }
}

#[cfg(all(test, feature = "native-ui"))]
mod tests {
    use super::Thumbnail;

    #[test]
    fn preview_pixels_reorder_bgr_and_fill_opaque_alpha() {
        let (_, _, pixels) = Thumbnail {
            width: 2,
            height: 1,
            pixels: vec![30, 20, 10, 0, 60, 50, 40, 0],
        }
        .rgba();
        assert_eq!(pixels, [10, 20, 30, 255, 40, 50, 60, 255]);
        assert!(Thumbnail::decode(b"not a JPEG").is_none());
    }
}
