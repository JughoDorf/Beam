use std::{
    fmt,
    io::{Error, ErrorKind},
};

use serde::Deserialize;

use crate::{Result, check_status_message, decode_reply};

pub const MAX_LAUNCH_BYTES: usize = 16 * 1024;

#[derive(Deserialize)]
struct LaunchReply {
    #[serde(rename = "@status_code")]
    status_code: u16,
    #[serde(rename = "@status_message", default)]
    status_message: String,
    #[serde(default)]
    gamesession: u8,
    #[serde(rename = "sessionUrl0", default)]
    session_url: String,
    #[serde(rename = "BeamLaunchBusy", default)]
    launch_busy: u8,
}

/// A server-confirmed rejection before a new session has been reserved.
#[derive(Debug)]
pub struct Busy(Box<dyn std::error::Error + Send + Sync>);

impl fmt::Display for Busy {
    fn fmt(&self, formatter: &mut fmt::Formatter<'_>) -> fmt::Result {
        fmt::Display::fmt(&self.0, formatter)
    }
}

impl std::error::Error for Busy {}

pub fn from_xml(xml: &str) -> Result<String> {
    let reply: LaunchReply = decode_reply(xml, MAX_LAUNCH_BYTES)?;
    if let Err(error) = check_status_message(reply.status_code, &reply.status_message) {
        if reply.status_code == 503
            && reply.launch_busy == 1
            && reply.gamesession == 0
            && reply.session_url.is_empty()
        {
            return Err(Busy(error).into());
        }
        return Err(error);
    }
    if reply.gamesession != 1 || reply.session_url.is_empty() {
        return Err(
            Error::new(ErrorKind::InvalidData, "Beam did not start a video session").into(),
        );
    }
    Ok(reply.session_url)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn returns_the_server_launch_rejection() {
        let error =
            from_xml(r#"<root status_code="409" status_message="Экран &amp; сеанс недоступен"/>"#)
                .unwrap_err();
        assert_eq!(error.to_string(), "Экран & сеанс недоступен (409)");
        assert!(
            from_xml(r#"<root status_code="200"><gamesession>0</gamesession></root>"#).is_err()
        );
    }

    #[test]
    fn only_explicit_unaccepted_launch_is_retryable() {
        let busy = r#"<root status_code="503"><gamesession>0</gamesession><BeamLaunchBusy>1</BeamLaunchBusy></root>"#;
        assert!(from_xml(busy).unwrap_err().is::<Busy>());
        for other in [
            r#"<root status_code="503"><gamesession>0</gamesession></root>"#,
            r#"<root status_code="503"><gamesession>1</gamesession><BeamLaunchBusy>1</BeamLaunchBusy></root>"#,
            r#"<root status_code="503"><sessionUrl0>rtsp://localhost:1</sessionUrl0><BeamLaunchBusy>1</BeamLaunchBusy></root>"#,
            r#"<root status_code="403"><BeamLaunchBusy>1</BeamLaunchBusy></root>"#,
        ] {
            assert!(!from_xml(other).unwrap_err().is::<Busy>());
        }
    }
}
