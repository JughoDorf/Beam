use std::ffi::c_void;

use serde::Serialize;

use crate::server_info::{Output, Text, write_xml};

#[repr(C)]
struct Request {
    app: i64,
    current: i64,
    input_app: i64,
    terminate_app: i64,
    input_mode: bool,
    input_uuid: bool,
    terminate_uuid: bool,
    has_uuid: bool,
    matching_uuid: bool,
    may_launch: bool,
    may_view: bool,
    has_parameters: bool,
}

#[derive(Debug, PartialEq, Eq)]
#[repr(u8)]
enum Action {
    Start,
    Join,
    InputOnly,
    Terminate,
    PermissionDenied,
    MissingParameter,
    AppBusy,
    NoTarget,
}

impl Request {
    fn action(&self) -> Action {
        let input = self.input_mode && (self.app == self.input_app || self.input_uuid);
        let may_join = self.current > 0
            && (!self.terminate_uuid || self.app != self.terminate_app)
            && (input || self.app == self.current || self.matching_uuid);
        if !(if may_join {
            self.may_view
        } else {
            self.may_launch
        }) {
            return Action::PermissionDenied;
        }
        if !self.has_parameters {
            return Action::MissingParameter;
        }
        if input {
            return Action::InputOnly;
        }
        if (self.input_mode && self.app == self.terminate_app) || self.terminate_uuid {
            return Action::Terminate;
        }
        if self.current > 0
            && self.current != self.input_app
            && ((self.app > 0 && self.app != self.current)
                || (self.has_uuid && !self.matching_uuid))
        {
            return Action::AppBusy;
        }
        if self.app <= 0 && !self.has_uuid {
            return Action::NoTarget;
        }
        if self.app == self.current || self.matching_uuid {
            Action::Join
        } else {
            Action::Start
        }
    }
}

#[unsafe(no_mangle)]
extern "C" fn beam_session_start_action(request: &Request) -> Action {
    request.action()
}

const RESUME: u8 = 1;
const GAME_SESSION: u8 = 2;
const CANCEL: u8 = 3;

#[repr(C)]
struct Reply {
    message: Text,
    url: Text,
    code: u16,
    field: u8,
    launch_busy: bool,
}

#[derive(Serialize)]
#[serde(rename = "root")]
struct SessionXml<'a> {
    #[serde(rename = "@status_code")]
    code: u16,
    #[serde(rename = "@status_message", skip_serializing_if = "Option::is_none")]
    message: Option<&'a str>,
    #[serde(rename = "sessionUrl0", skip_serializing_if = "Option::is_none")]
    url: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    resume: Option<u8>,
    #[serde(skip_serializing_if = "Option::is_none")]
    gamesession: Option<u8>,
    #[serde(skip_serializing_if = "Option::is_none")]
    cancel: Option<u8>,
    #[serde(rename = "BeamLaunchBusy", skip_serializing_if = "Option::is_none")]
    launch_busy: Option<u8>,
}

impl Reply {
    unsafe fn xml(&self) -> Result<SessionXml<'_>, std::str::Utf8Error> {
        let message = unsafe { self.message.read() }?;
        let url = unsafe { self.url.read() }?;
        let success = u8::from(self.code == 200);
        Ok(SessionXml {
            code: self.code,
            message: (!message.is_empty()).then_some(message),
            url: (!url.is_empty()).then_some(url),
            resume: (self.field == RESUME).then_some(success),
            gamesession: (self.field == GAME_SESSION).then_some(success),
            cancel: (self.field == CANCEL).then_some(success),
            launch_busy: self.launch_busy.then_some(1),
        })
    }
}

/// Views remain valid until the callback has consumed the XML.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_session_start_reply(
    reply: &Reply,
    context: *mut c_void,
    write: Output,
) -> bool {
    let Ok(xml) = (unsafe { reply.xml() }) else {
        return false;
    };
    unsafe { write_xml(&xml, context, write) }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn view_permission_can_join_but_never_starts_an_unrelated_app() {
        let mut request = Request {
            app: 11,
            current: 11,
            input_app: 20,
            terminate_app: 21,
            input_mode: true,
            input_uuid: false,
            terminate_uuid: false,
            has_uuid: false,
            matching_uuid: false,
            may_launch: false,
            may_view: true,
            has_parameters: true,
        };
        assert_eq!(request.action(), Action::Join);
        request.app = 20;
        assert_eq!(request.action(), Action::InputOnly);
        request.app = 12;
        assert_eq!(request.action(), Action::PermissionDenied);
        request.may_launch = true;
        assert_eq!(request.action(), Action::AppBusy);
        request.app = 21;
        assert_eq!(request.action(), Action::Terminate);
        request.has_parameters = false;
        assert_eq!(request.action(), Action::MissingParameter);
        request.has_parameters = true;
        request.app = 0;
        request.current = 0;
        assert_eq!(request.action(), Action::NoTarget);
        request.app = 12;
        assert_eq!(request.action(), Action::Start);
    }

    #[test]
    fn preserves_client_fields_and_escapes_addresses_and_errors() {
        let success = Reply {
            message: Text::default(),
            url: Text::view(b"rtspenc://[::1]:47021"),
            code: 200,
            field: GAME_SESSION,
            launch_busy: false,
        };
        let success = unsafe { success.xml() }.unwrap();
        assert_eq!(
            quick_xml::se::to_string(&success).unwrap(),
            "<root status_code=\"200\"><sessionUrl0>rtspenc://[::1]:47021</sessionUrl0><gamesession>1</gamesession></root>"
        );
        let denied = Reply {
            message: Text::view("Экран <1> & \"2\"".as_bytes()),
            url: Text::default(),
            code: 403,
            field: RESUME,
            launch_busy: false,
        };
        let denied = unsafe { denied.xml() }.unwrap();
        assert_eq!(
            quick_xml::se::to_string(&denied).unwrap(),
            "<root status_code=\"403\" status_message=\"Экран &lt;1&gt; &amp; &quot;2&quot;\"><resume>0</resume></root>"
        );
    }
}
