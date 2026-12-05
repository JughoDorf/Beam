use std::io::{Error, ErrorKind};

use serde::Deserialize;

use crate::{Result, check_status, decode_reply};

pub const APP_LIST_PATH: &str = "/applist";
pub const MAX_APP_LIST_BYTES: usize = 1024 * 1024;

#[derive(Debug, Deserialize)]
pub struct App {
    #[serde(rename = "ID")]
    pub id: i32,
    #[serde(rename = "AppTitle")]
    pub title: String,
    #[serde(rename = "IsHdrSupported", default)]
    pub hdr: u8,
    #[serde(rename = "BeamNumber")]
    pub number: Option<u32>,
    #[serde(rename = "BeamName", default)]
    pub display_name: String,
    #[serde(rename = "BeamWidth", default)]
    pub width: u32,
    #[serde(rename = "BeamHeight", default)]
    pub height: u32,
    #[serde(rename = "BeamRefresh", default)]
    pub refresh: u32,
    #[serde(rename = "BeamX", default)]
    pub x: i32,
    #[serde(rename = "BeamY", default)]
    pub y: i32,
    #[serde(rename = "BeamPrimary", default)]
    pub primary: u8,
    #[serde(rename = "BeamVirtual", default)]
    pub virtual_display: u8,
    #[serde(rename = "BeamAll", default)]
    legacy_all_displays: u8,
}

impl App {
    pub fn is_physical_display(&self) -> bool {
        self.virtual_display == 0 && self.number.is_some_and(|number| number > 0)
    }

    pub fn is_display(&self) -> bool {
        self.virtual_display == 1 || self.is_physical_display()
    }

    pub fn display_title(&self) -> &str {
        if self.display_name.is_empty() {
            &self.title
        } else {
            &self.display_name
        }
    }
}

#[derive(Deserialize)]
struct AppList {
    #[serde(rename = "@status_code")]
    status_code: u16,
    #[serde(rename = "App", default)]
    apps: Vec<App>,
}

pub fn from_xml(xml: &str) -> Result<Vec<App>> {
    let mut reply: AppList = decode_reply(xml, MAX_APP_LIST_BYTES)?;
    check_status(reply.status_code)?;
    if reply
        .apps
        .iter()
        .any(|app| app.id == 114514 && app.title == "Permission Denied")
    {
        return Err(Error::new(
            ErrorKind::PermissionDenied,
            "Сервер запретил просмотр списка экранов и приложений",
        )
        .into());
    }
    if reply.apps.iter().any(|app| app.id == 0) {
        return Err(Error::new(
            ErrorKind::InvalidData,
            "Неверный ID в списке экранов и приложений",
        )
        .into());
    }
    reply.apps.retain(|app| app.legacy_all_displays != 1);
    Ok(reply.apps)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_apps_and_beam_displays() {
        let apps = from_xml(concat!(
            r#"<root status_code="200">"#,
            "<App><ID>10</ID><AppTitle/><UUID/></App>",
            "<App><ID>12</ID><AppTitle>Экран &amp; звук</AppTitle><IsHdrSupported>1</IsHdrSupported>",
            "<BeamNumber>2</BeamNumber><BeamName>Монитор</BeamName><BeamWidth>2560</BeamWidth>",
            "<BeamHeight>1440</BeamHeight><BeamRefresh>144</BeamRefresh><BeamPrimary>1</BeamPrimary>",
            "<BeamX>-2560</BeamX><BeamY>-300</BeamY></App>",
            "<App><ID>13</ID><AppTitle>Виртуальный</AppTitle><BeamNumber>0</BeamNumber><BeamVirtual>1</BeamVirtual></App>",
            "<App><ID>14</ID><AppTitle>Все экраны</AppTitle><BeamAll>1</BeamAll></App>",
            "</root>",
        )).unwrap();
        assert_eq!(apps.len(), 3);
        assert_eq!(apps[0].title, "");
        assert_eq!(apps[0].number, None);
        let display = &apps[1];
        assert_eq!(display.title, "Экран & звук");
        assert_eq!(
            (
                display.hdr,
                display.number,
                display.width,
                display.height,
                display.refresh
            ),
            (1, Some(2), 2560, 1440, 144)
        );
        assert_eq!((display.x, display.y, display.primary), (-2560, -300, 1));
        assert_eq!(apps[2].virtual_display, 1);
    }

    #[test]
    fn rejects_denied_and_invalid_lists() {
        for invalid in [
            r#"<root status_code="401"/>"#,
            r#"<root status_code="200"><App><ID>114514</ID><AppTitle>Permission Denied</AppTitle></App></root>"#,
            r#"<root status_code="200"><App><ID>0</ID><AppTitle>Invalid</AppTitle></App></root>"#,
        ] {
            assert!(from_xml(invalid).is_err(), "{invalid}");
        }
        assert!(from_xml(r#"<root status_code="200"/>"#).unwrap().is_empty());
    }
}
