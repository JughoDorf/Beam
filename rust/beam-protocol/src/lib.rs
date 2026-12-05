use std::io::{Error, ErrorKind};

use quick_xml::{Reader, de::Deserializer, events::Event};
use serde::{Deserialize, Serialize, de::DeserializeOwned};

pub mod applist;
pub mod launch;
pub mod pair;
pub mod tls;

pub const DEFAULT_HTTP_PORT: u16 = 49000;
pub const DEFAULT_HTTPS_PORT: u16 = 48995;
pub const SERVER_INFO_PATH: &str = "/serverinfo";
pub const MAX_SERVER_INFO_BYTES: usize = 64 * 1024;
pub const MAX_STATUS_BYTES: usize = 4096;
pub type Result<T> = std::result::Result<T, Box<dyn std::error::Error + Send + Sync>>;

#[derive(Deserialize)]
struct StatusReply {
    #[serde(rename = "@status_code")]
    code: u16,
    #[serde(rename = "@status_message", default)]
    message: String,
}

pub fn read_status(xml: &str) -> Result<()> {
    let status: StatusReply = decode_reply(xml, MAX_STATUS_BYTES)?;
    check_status_message(status.code, &status.message)
}

#[derive(Default, Deserialize)]
pub struct NetworkReply {
    #[serde(rename = "@status_code")]
    pub code: u16,
    #[serde(default)]
    pub network_version: u8,
    #[serde(default)]
    pub network_policy_revision: u16,
    #[serde(default)]
    pub network_ready: u8,
    #[serde(default)]
    pub network_supported: u8,
    #[serde(default)]
    pub network_active: u8,
    #[serde(default)]
    pub network_epoch: String,
    #[serde(default)]
    pub network_budget_kbps: u32,
    #[serde(default)]
    pub network_video_kbps: u32,
    #[serde(default)]
    pub network_target_kbps: Option<u32>,
    #[serde(default)]
    pub network_fec_percent: Option<u32>,
    #[serde(default)]
    pub network_stale_video_frames: Option<u64>,
    #[serde(default)]
    pub network_host_input_queue_p95_ms: Option<u16>,
    #[serde(default)]
    pub network_host_input_queue_samples: u64,
    #[serde(default)]
    pub network_host_input_queue_capped: u8,
    #[serde(default)]
    pub network_encoder_output_kbps: u32,
    #[serde(default)]
    pub network_fps_limit: u32,
}

impl NetworkReply {
    pub fn from_xml(xml: &str) -> Result<Self> {
        decode_reply(xml, MAX_STATUS_BYTES)
    }

    pub fn valid_epoch(&self) -> bool {
        self.network_epoch.len() == 32
            && self
                .network_epoch
                .bytes()
                .all(|byte| byte.is_ascii_hexdigit())
    }
}

#[derive(Deserialize)]
struct DrawingReply {
    drawing_epoch: String,
    drawing_protocol: u8,
}

pub fn read_drawing_epoch(xml: &str) -> Result<String> {
    read_status(xml)?;
    let reply: DrawingReply = decode_reply(xml, MAX_STATUS_BYTES)?;
    if reply.drawing_protocol != 2
        || reply.drawing_epoch.is_empty()
        || reply.drawing_epoch.len() > 128
    {
        return Err(Error::new(ErrorKind::InvalidData, "Недействительный сеанс рисования").into());
    }
    Ok(reply.drawing_epoch)
}

/// Server information sent over public discovery or a paired TLS connection.
#[derive(Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename = "root")]
pub struct ServerInfo {
    #[serde(rename = "@status_code")]
    status_code: u16,
    pub hostname: String,
    pub uniqueid: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub mac: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub appversion: Option<String>,
    #[serde(rename = "HttpsPort", default, skip_serializing_if = "Option::is_none")]
    pub https_port: Option<u16>,
    #[serde(
        rename = "ExternalPort",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub external_port: Option<u16>,
    #[serde(rename = "PairStatus", default)]
    pub pair_status: u8,
    #[serde(
        rename = "BeamServer",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub beam_server: Option<u8>,
    #[serde(
        rename = "BeamControl",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub beam_control: Option<u8>,
    #[serde(
        rename = "BeamGamepad",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub beam_gamepad: Option<u8>,
    #[serde(
        rename = "BeamDrawing",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub beam_drawing: Option<u8>,
    #[serde(
        rename = "BeamDrawingProtocol",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub beam_drawing_protocol: Option<u8>,
    #[serde(
        rename = "BeamDrawingAllModes",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub beam_drawing_all_modes: Option<u8>,
    #[serde(
        rename = "BeamVersion",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub beam_version: Option<String>,
    #[serde(
        rename = "ServerCodecModeSupport",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub codec_modes: Option<i32>,
    #[serde(
        rename = "BeamBalancedProfile",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub balanced_profile: Option<String>,
    #[serde(
        rename = "BeamWeakLinkProfile",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub weak_link_profile: Option<String>,
    #[serde(
        rename = "BeamWeakLinkStartKbps",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub weak_link_start_kbps: Option<String>,
    #[serde(
        rename = "BeamActiveSessions",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub active_sessions: Option<u32>,
    #[serde(
        rename = "BeamPreviewSupported",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub preview_supported: Option<u8>,
    #[serde(
        rename = "BeamIndependentDisplays",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub independent_displays: Option<u8>,
    #[serde(
        rename = "BeamDiscoveryOnly",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub discovery_only: Option<u8>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub state: Option<String>,
}

impl ServerInfo {
    pub fn allows_desktop_control(&self) -> bool {
        self.pair_status == 1 && self.beam_server == Some(1) && self.beam_control == Some(1)
    }

    pub fn allows_gamepad(&self) -> bool {
        self.pair_status == 1 && self.beam_server == Some(1) && self.beam_gamepad == Some(1)
    }

    pub fn allows_drawing(&self, full_capture: bool) -> bool {
        self.pair_status == 1
            && self.beam_server == Some(1)
            && self.beam_drawing == Some(1)
            && self.beam_drawing_protocol == Some(2)
            && (!full_capture || self.beam_drawing_all_modes == Some(1))
    }

    pub fn from_xml(xml: &str) -> Result<Self> {
        let info: Self = decode_reply(xml, MAX_SERVER_INFO_BYTES)?;
        check_status(info.status_code)?;
        validate_identity(&info.hostname, &info.uniqueid)?;
        Ok(info)
    }

    pub fn discovery_response(hostname: String, uniqueid: String, port: u16) -> Result<Self> {
        validate_identity(&hostname, &uniqueid)?;
        Ok(Self {
            status_code: 200,
            hostname,
            uniqueid,
            mac: None,
            appversion: None,
            https_port: None,
            external_port: Some(port),
            pair_status: 0,
            beam_server: None,
            beam_control: None,
            beam_gamepad: None,
            beam_drawing: None,
            beam_drawing_protocol: None,
            beam_drawing_all_modes: None,
            beam_version: Some(env!("CARGO_PKG_VERSION").to_owned()),
            codec_modes: None,
            balanced_profile: None,
            weak_link_profile: None,
            weak_link_start_kbps: None,
            active_sessions: None,
            preview_supported: None,
            independent_displays: None,
            discovery_only: Some(1),
            state: None,
        })
    }

    pub fn paired_response(hostname: String, uniqueid: String, port: u16) -> Result<Self> {
        let mut info = Self::discovery_response(hostname, uniqueid, port)?;
        info.external_port = None;
        info.https_port = Some(port);
        info.pair_status = 1;
        Ok(info)
    }

    pub fn to_xml(&self) -> Result<String> {
        Ok(quick_xml::se::to_string(self)?)
    }
}

fn decode_reply<T: DeserializeOwned>(xml: &str, byte_limit: usize) -> Result<T> {
    if xml.len() > byte_limit {
        return Err(Error::new(
            ErrorKind::InvalidData,
            "XML response exceeds its size limit",
        )
        .into());
    }
    let mut reader = Reader::from_str(xml);
    reader.config_mut().trim_text(true);
    loop {
        match reader.read_event()? {
            Event::Decl(_) | Event::Comment(_) => {}
            Event::Text(text) if text.is_empty() => {}
            Event::Start(root) | Event::Empty(root) if root.name().as_ref() == "root" => break,
            _ => {
                return Err(
                    Error::new(ErrorKind::InvalidData, "expected <root> in XML response").into(),
                );
            }
        }
    }

    let xml = xml.trim_end_matches([' ', '\t', '\r', '\n']);
    let mut deserializer = Deserializer::from_str(xml);
    let reply = T::deserialize(&mut deserializer)?;
    if !deserializer.is_empty() {
        return Err(Error::new(ErrorKind::InvalidData, "extra XML after response").into());
    }
    Ok(reply)
}

fn check_status(status_code: u16) -> Result<()> {
    if status_code != 200 {
        return Err(Error::other(format!("Beam status_code {status_code}")).into());
    }
    Ok(())
}

fn check_status_message(status_code: u16, message: &str) -> Result<()> {
    if status_code == 200 {
        return Ok(());
    }
    let message: String = message
        .trim()
        .chars()
        .filter(|character| !character.is_control())
        .take(240)
        .collect();
    if message.is_empty() {
        return check_status(status_code);
    }
    Err(Error::other(format!("{message} ({status_code})")).into())
}

pub fn valid_client_id(id: &str) -> bool {
    // Qt serializes the u64 as hexadecimal without leading zeroes.
    (1..=16).contains(&id.len()) && id.bytes().all(|byte| byte.is_ascii_hexdigit())
}

fn validate_identity(hostname: &str, uniqueid: &str) -> Result<()> {
    for (field, value) in [("hostname", hostname), ("uniqueid", uniqueid)] {
        if value.trim().is_empty() || value.len() > 255 || value.chars().any(char::is_control) {
            return Err(Error::new(
                ErrorKind::InvalidData,
                format!("invalid serverinfo {field}"),
            )
            .into());
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn drawing_in_full_capture_requires_host_support_and_grant() {
        let legacy = "<root status_code=\"200\"><hostname>Host</hostname><uniqueid>beam</uniqueid>\
            <PairStatus>1</PairStatus><BeamServer>1</BeamServer><BeamControl>0</BeamControl>\
            <BeamDrawing>1</BeamDrawing><BeamDrawingProtocol>2</BeamDrawingProtocol></root>";
        let info = ServerInfo::from_xml(legacy).unwrap();
        assert!(info.allows_drawing(false));
        assert!(!info.allows_drawing(true));
        let current = legacy.replace(
            "</root>",
            "<BeamDrawingAllModes>1</BeamDrawingAllModes></root>",
        );
        assert!(ServerInfo::from_xml(&current).unwrap().allows_drawing(true));
        let denied = current.replace("<BeamDrawing>1", "<BeamDrawing>0");
        let info = ServerInfo::from_xml(&denied).unwrap();
        assert!(!info.allows_drawing(false) && !info.allows_drawing(true));
    }

    #[test]
    fn reads_current_beam_response_and_ignores_other_fields() {
        let info = ServerInfo::from_xml(concat!(
            r#"<?xml version="1.0" encoding="utf-8"?>"#,
            r#"<root status_code="200"><hostname>Рабочий &amp; игровой ПК</hostname>"#,
            "<appversion>7.1.431.-1</appversion><GfeVersion>3.23.0.74</GfeVersion>",
            "<uniqueid>beam-host-id</uniqueid><HttpsPort>48995</HttpsPort>",
            "<ExternalPort>49000</ExternalPort><BeamServer>1</BeamServer><BeamVersion>2.5.0</BeamVersion>",
            "<SupportedDisplayMode><DisplayMode><Width>1920</Width></DisplayMode></SupportedDisplayMode>",
            "<PairStatus>0</PairStatus><state>SUNSHINE_SERVER_FREE</state></root>\r\n \t",
        )).unwrap();
        assert_eq!(info.hostname, "Рабочий & игровой ПК");
        assert_eq!(info.https_port, Some(48995));
        assert_eq!(info.beam_server, Some(1));
        assert_eq!(info.beam_version.as_deref(), Some("2.5.0"));
        assert_eq!(info.pair_status, 0);
    }

    #[test]
    fn discovery_response_round_trips_and_does_not_advertise_streaming() {
        let info =
            ServerInfo::discovery_response("ПК & <ТВ>".into(), "test-host".into(), 49100).unwrap();
        assert_eq!(ServerInfo::from_xml(&info.to_xml().unwrap()).unwrap(), info);
        assert_eq!(info.https_port, None);
        assert_eq!(info.beam_server, None);
        assert_eq!(info.discovery_only, Some(1));
    }

    #[test]
    fn desktop_control_requires_an_explicit_paired_beam_grant() {
        for (paired, grant, allowed) in [
            (0, "", false),
            (0, "<BeamControl>1</BeamControl>", false),
            (1, "", false),
            (1, "<BeamControl>0</BeamControl>", false),
            (1, "<BeamControl>1</BeamControl>", true),
        ] {
            let xml = format!(
                r#"<root status_code="200"><hostname>PC</hostname><uniqueid>id</uniqueid><BeamServer>1</BeamServer><PairStatus>{paired}</PairStatus>{grant}</root>"#
            );
            assert_eq!(
                ServerInfo::from_xml(&xml).unwrap().allows_desktop_control(),
                allowed
            );
        }
    }

    #[test]
    fn rejects_invalid_replies() {
        for xml in [
            r#"<other status_code="200"><hostname>PC</hostname><uniqueid>id</uniqueid></other>"#,
            r#"<root status_code="200"><hostname>PC</hostname></root>"#,
            r#"<root status_code="200"><hostname>PC</hostname><uniqueid>id</uniqueid>"#,
            r#"<root status_code="200"><hostname>PC</hostname><uniqueid>id</uniqueid></root><extra/>"#,
            r#"<root status_code="200"><hostname>&custom;</hostname><uniqueid>id</uniqueid></root>"#,
            r#"<root status_code="403"><hostname>PC</hostname><uniqueid>id</uniqueid></root>"#,
        ] {
            assert!(ServerInfo::from_xml(xml).is_err(), "{xml}");
        }
    }
}
