use serde::Serialize;
use std::{ffi::c_void, slice, str};

const GAMEPAD: u32 = 0x0100;
const DESKTOP: u32 = 0x1e00;
const SERVER_COMMAND: u32 = 0x0010_0000;
const ACTIONS: u32 = 0x0700_0000;
const NO_MAC: &str = "00:00:00:00:00:00";
const XML_BEGIN: &str = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub(super) struct Text {
    data: *const u8,
    len: usize,
}

impl Text {
    pub(super) fn view(data: &[u8]) -> Self {
        Self {
            data: data.as_ptr(),
            len: data.len(),
        }
    }

    pub(super) fn is_missing(&self) -> bool {
        self.data.is_null()
    }

    /// The native caller owns the bytes through the synchronous call.
    pub(super) unsafe fn bytes(&self) -> &[u8] {
        if self.len == 0 {
            return &[];
        }
        unsafe { slice::from_raw_parts(self.data, self.len) }
    }

    /// Borrow a valid native string view for the duration of the callback.
    pub(super) unsafe fn read(&self) -> Result<&str, str::Utf8Error> {
        str::from_utf8(unsafe { self.bytes() })
    }
}

#[repr(C)]
struct Device {
    name: Text,
    permissions: u32,
    display: i32,
    guest: bool,
    has_unique_id: bool,
    virtual_driver_ready: bool,
}

#[repr(C)]
struct Snapshot {
    hostname: Text,
    app_version: Text,
    gfe_version: Text,
    unique_id: Text,
    local_address: Text,
    commands: *const Text,
    command_count: usize,
    device: *const Device,
    session_count: i32,
    https_port: u16,
    http_port: u16,
    hevc_mode: i32,
    av1_mode: i32,
    yuv444: [bool; 3],
    independent_displays: bool,
    max_bitrate: i32,
    video_profile_available: bool,
    software_encoder: bool,
    adaptive_video_rate: bool,
}

#[derive(Serialize)]
#[serde(rename = "root")]
struct Advertisement<'a> {
    #[serde(rename = "@status_code")]
    code: u16,
    hostname: &'a str,
    appversion: &'a str,
    #[serde(rename = "GfeVersion")]
    gfe_version: &'a str,
    uniqueid: &'a str,
    #[serde(rename = "HttpsPort")]
    https_port: u16,
    #[serde(rename = "ExternalPort")]
    http_port: u16,
    #[serde(rename = "MaxLumaPixelsHEVC")]
    max_hevc_pixels: u32,
    #[serde(rename = "BeamServer")]
    beam_server: u8,
    #[serde(rename = "BeamVersion")]
    beam_version: &'static str,
    #[serde(rename = "BeamPreviewSupported")]
    preview: u8,
    #[serde(rename = "BeamActiveSessions")]
    sessions: i32,
    mac: &'a str,
    #[serde(rename = "ServerCommand", skip_serializing_if = "Vec::is_empty")]
    commands: Vec<&'a str>,
    #[serde(rename = "Permission")]
    permissions: u32,
    #[serde(rename = "BeamUser", skip_serializing_if = "Option::is_none")]
    user: Option<&'a str>,
    #[serde(rename = "BeamControl", skip_serializing_if = "Option::is_none")]
    desktop: Option<u8>,
    #[serde(rename = "BeamGamepad", skip_serializing_if = "Option::is_none")]
    gamepad: Option<u8>,
    #[serde(
        rename = "BeamDrawingSupported",
        skip_serializing_if = "Option::is_none"
    )]
    drawing_supported: Option<u8>,
    #[serde(
        rename = "BeamDrawingProtocol",
        skip_serializing_if = "Option::is_none"
    )]
    drawing_protocol: Option<u8>,
    #[serde(
        rename = "BeamDrawingAllModes",
        skip_serializing_if = "Option::is_none"
    )]
    drawing_all_modes: Option<u8>,
    #[serde(rename = "BeamDrawing", skip_serializing_if = "Option::is_none")]
    drawing: Option<u8>,
    #[serde(
        rename = "VirtualDisplayCapable",
        skip_serializing_if = "Option::is_none"
    )]
    virtual_display: Option<bool>,
    #[serde(
        rename = "VirtualDisplayDriverReady",
        skip_serializing_if = "Option::is_none"
    )]
    virtual_driver: Option<bool>,
    #[serde(rename = "LocalIP")]
    local_ip: &'a str,
    #[serde(rename = "ServerCodecModeSupport")]
    codec_modes: u32,
    #[serde(rename = "BeamIndependentDisplays")]
    independent_displays: u8,
    #[serde(rename = "PairStatus")]
    paired: u8,
    #[serde(
        rename = "BeamBalancedProfile",
        skip_serializing_if = "Option::is_none"
    )]
    balanced_profile: Option<String>,
    #[serde(
        rename = "BeamWeakLinkProfile",
        skip_serializing_if = "Option::is_none"
    )]
    weak_link_profile: Option<String>,
    #[serde(
        rename = "BeamWeakLinkStartKbps",
        skip_serializing_if = "Option::is_none"
    )]
    weak_link_start_kbps: Option<i32>,
    currentgame: u8,
    currentgameuuid: &'static str,
    state: &'static str,
    #[serde(rename = "BeamDisplay", skip_serializing_if = "Option::is_none")]
    display: Option<i32>,
}

fn codec_flags(hevc: i32, av1: i32, yuv444: [bool; 3]) -> u32 {
    let [h264_444, hevc_444, av1_444] = yuv444;
    let mut modes = 0x0000_0001;
    if h264_444 {
        modes |= 0x0004_0000;
    }
    if hevc >= 2 {
        modes |= 0x0000_0100;
        if hevc_444 {
            modes |= 0x0008_0000;
        }
    }
    if hevc >= 3 {
        modes |= 0x0000_0200;
        if hevc_444 {
            modes |= 0x0010_0000;
        }
    }
    if av1 >= 2 {
        modes |= 0x0001_0000;
        if av1_444 {
            modes |= 0x0020_0000;
        }
    }
    if av1 >= 3 {
        modes |= 0x0002_0000;
        if av1_444 {
            modes |= 0x0040_0000;
        }
    }
    modes
}

impl Snapshot {
    unsafe fn advertisement<'a>(
        &'a self,
        mac: &'a str,
    ) -> Result<Advertisement<'a>, str::Utf8Error> {
        let device = unsafe { self.device.as_ref() };
        let verified = device.filter(|device| !device.guest);
        let paired = verified.is_some_and(|device| device.has_unique_id);
        let profiles = (paired && self.video_profile_available)
            .then(|| crate::auto_tune::host_profiles(self.software_encoder, self.max_bitrate));
        // Keep the advertised quality profile as the ceiling for hardware
        // that can raise its bitrate after the client confirms delivery.
        let weak_link_start_kbps = profiles
            .as_ref()
            .filter(|_| self.adaptive_video_rate)
            .and_then(crate::auto_tune::Profiles::weak_link_start_kbps);
        let permissions = verified.map_or(0, |device| device.permissions);
        let address = unsafe { self.local_address.read() }?;
        let user = verified
            .map(|view| unsafe { view.name.read() })
            .transpose()?
            .filter(|name| !name.is_empty());
        let commands = if self.command_count != 0 && permissions & SERVER_COMMAND != 0 {
            unsafe { slice::from_raw_parts(self.commands, self.command_count) }
                .iter()
                .map(|command| unsafe { command.read() })
                .collect::<Result<_, _>>()?
        } else {
            Vec::new()
        };
        Ok(Advertisement {
            code: 200,
            hostname: unsafe { self.hostname.read() }?,
            appversion: unsafe { self.app_version.read() }?,
            gfe_version: unsafe { self.gfe_version.read() }?,
            uniqueid: unsafe { self.unique_id.read() }?,
            https_port: self.https_port,
            http_port: self.http_port,
            max_hevc_pixels: if self.hevc_mode > 1 { 1_869_449_984 } else { 0 },
            beam_server: 1,
            beam_version: env!("CARGO_PKG_VERSION"),
            preview: 1,
            sessions: self.session_count,
            mac: if device.is_some() { mac } else { NO_MAC },
            commands,
            permissions,
            user,
            desktop: device.map(|_| u8::from(permissions & DESKTOP != 0)),
            gamepad: device.map(|_| u8::from(permissions & GAMEPAD != 0)),
            drawing_supported: device.map(|_| 1),
            drawing_protocol: device.map(|_| 2),
            drawing_all_modes: device.map(|_| 1),
            drawing: device.map(|_| u8::from(user.is_some_and(crate::accounts::allows_drawing))),
            virtual_display: device.map(|_| true),
            virtual_driver: device
                .map(|device| permissions & ACTIONS == 0 || device.virtual_driver_ready),
            // Moonlight tracks IPv6 separately and expects an IPv4 address here.
            local_ip: if address.contains(':') {
                "127.0.0.1"
            } else {
                address
            },
            codec_modes: codec_flags(self.hevc_mode, self.av1_mode, self.yuv444),
            independent_displays: u8::from(self.independent_displays),
            paired: u8::from(paired),
            balanced_profile: profiles.as_ref().map(|value| value.balanced.wire()),
            weak_link_profile: profiles.as_ref().map(|value| value.weak_link.wire()),
            weak_link_start_kbps,
            currentgame: 0,
            currentgameuuid: "",
            state: "SUNSHINE_SERVER_FREE",
            display: verified.map(|device| device.display),
        })
    }
}

pub(super) type Output = unsafe extern "C" fn(*mut c_void, *const u8, usize) -> bool;

/// Output copies the document synchronously and cannot unwind across the ABI.
pub(super) unsafe fn write_xml(
    value: &impl Serialize,
    context: *mut c_void,
    output: Output,
) -> bool {
    let mut xml = String::with_capacity(1024);
    xml.push_str(XML_BEGIN);
    if quick_xml::se::to_writer(&mut xml, value).is_err() {
        return false;
    }
    // Preserve the document boundary expected by earlier Rust clients.
    unsafe { output(context, xml.as_ptr(), xml.len()) }
}

/// Views remain valid until this function returns. Output copies its bytes
/// synchronously. C++ exceptions may not cross either direction of this ABI.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_server_info_write(
    snapshot: &Snapshot,
    context: *mut c_void,
    output: Output,
) -> bool {
    #[cfg(windows)]
    let mut mac_buffer = [0; 23];
    #[cfg(windows)]
    let mac = if !snapshot.device.is_null() {
        let Ok(address) = (unsafe { snapshot.local_address.read() }) else {
            return false;
        };
        crate::adapters::mac_for(address).write(&mut mac_buffer)
    } else {
        NO_MAC
    };
    #[cfg(not(windows))]
    let mac = NO_MAC;
    let Ok(info) = (unsafe { snapshot.advertisement(mac) }) else {
        return false;
    };
    unsafe { write_xml(&info, context, output) }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ptr;

    impl From<&str> for Text {
        fn from(text: &str) -> Self {
            Self {
                data: text.as_ptr(),
                len: text.len(),
            }
        }
    }

    #[test]
    fn encodes_optional_device_fields_without_granting_rights_to_guests() {
        let commands = [Text::from("Запуск & тест < A"), Text::from("Быстрый старт")];
        let mut peer = Device {
            name: "Example".into(),
            permissions: SERVER_COMMAND | ACTIONS | GAMEPAD,
            display: 123,
            guest: false,
            has_unique_id: true,
            virtual_driver_ready: false,
        };
        let mut snapshot = Snapshot {
            hostname: "Хост <2>".into(),
            app_version: "7.1.431.-1".into(),
            gfe_version: "3.23.0.74".into(),
            unique_id: "abc-01".into(),
            local_address: "fe80::1%5".into(),
            commands: commands.as_ptr(),
            command_count: commands.len(),
            device: &peer,
            session_count: 2,
            https_port: 48995,
            http_port: 49000,
            hevc_mode: 3,
            av1_mode: 2,
            yuv444: [true, false, true],
            independent_displays: true,
            max_bitrate: 3_000,
            video_profile_available: true,
            software_encoder: false,
            adaptive_video_rate: true,
        };
        unsafe extern "C" fn collect(context: *mut c_void, data: *const u8, len: usize) -> bool {
            let output = unsafe { &mut *context.cast::<Vec<u8>>() };
            output.extend_from_slice(unsafe { slice::from_raw_parts(data, len) });
            true
        }

        let wire = |input: &Snapshot| {
            let mut output = Vec::<u8>::new();
            assert!(unsafe { beam_server_info_write(input, (&raw mut output).cast(), collect) });
            String::from_utf8(output).unwrap()
        };
        let paired = wire(&snapshot);
        assert!(paired.starts_with(XML_BEGIN) && paired.ends_with("</root>"));
        assert!(paired.contains("<hostname>Хост &lt;2&gt;</hostname>"));
        assert!(paired.contains("<ServerCommand>Запуск &amp; тест &lt; A</ServerCommand><ServerCommand>Быстрый старт</ServerCommand>"));
        assert!(paired.contains("<BeamControl>0</BeamControl><BeamGamepad>1</BeamGamepad>"));
        assert!(paired.contains("<BeamDrawingAllModes>1</BeamDrawingAllModes>"));
        assert!(paired.contains("<PairStatus>1</PairStatus>"));
        assert!(paired.contains("<BeamBalancedProfile>960x540x30x3000</BeamBalancedProfile>"));
        assert!(paired.contains("<BeamWeakLinkProfile>960x540x30x3000</BeamWeakLinkProfile>"));
        assert!(paired.contains("<BeamWeakLinkStartKbps>1200</BeamWeakLinkStartKbps>"));
        snapshot.adaptive_video_rate = false;
        assert!(!wire(&snapshot).contains("<BeamWeakLinkStartKbps>"));
        snapshot.adaptive_video_rate = true;
        assert!(paired.contains("<BeamDisplay>123</BeamDisplay>"));
        assert!(paired.contains("<VirtualDisplayDriverReady>false</VirtualDisplayDriverReady>"));
        assert!(paired.contains("<LocalIP>127.0.0.1</LocalIP>"));
        peer.guest = true;
        snapshot.device = &peer;
        let guest = wire(&snapshot);
        assert!(guest.contains("<PairStatus>0</PairStatus>"));
        assert!(guest.contains("<Permission>0</Permission>"));
        assert!(
            !guest.contains("<BeamUser>")
                && !guest.contains("<ServerCommand>")
                && !guest.contains("<BeamDisplay>")
                && !guest.contains("<BeamBalancedProfile>")
                && !guest.contains("<BeamWeakLinkStartKbps>")
        );
        snapshot.device = ptr::null();
        let public = wire(&snapshot);
        assert!(public.contains("<mac>00:00:00:00:00:00</mac>"));
        assert!(!public.contains("<BeamControl>") && !public.contains("<VirtualDisplayCapable>"));
        assert!(!public.contains("<BeamWeakLinkProfile>"));
        assert!(!public.contains("<BeamWeakLinkStartKbps>"));
    }

    #[test]
    fn retains_existing_game_stream_codec_flags() {
        assert_eq!(codec_flags(0, 1, [false; 3]), 1);
        assert_eq!(codec_flags(2, 2, [false; 3]), 0x0001_0101);
        assert_eq!(codec_flags(3, 3, [true; 3]), 0x007f_0301);
    }
}
