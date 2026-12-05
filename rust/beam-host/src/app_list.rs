use std::{borrow::Cow, ffi::c_void, slice};

use serde::Serialize;

use crate::server_info::{Output, Text, write_xml};

#[repr(C)]
struct Display {
    name: Text,
    id: i32,
    number: i32,
    width: i32,
    height: i32,
    refresh: i32,
    x: i32,
    y: i32,
    primary: bool,
    virtual_screen: bool,
}

#[derive(Serialize)]
#[serde(rename = "root")]
struct Catalogue<T> {
    #[serde(rename = "@status_code")]
    status: u16,
    #[serde(rename = "App", skip_serializing_if = "Vec::is_empty")]
    apps: Vec<T>,
}

#[derive(Serialize)]
struct App<'a> {
    #[serde(rename = "IsHdrSupported")]
    hdr: u8,
    #[serde(rename = "AppTitle")]
    title: Cow<'a, str>,
    #[serde(rename = "BeamVirtual", skip_serializing_if = "Option::is_none")]
    virtual_screen: Option<u8>,
    #[serde(rename = "ID")]
    id: i32,
    #[serde(rename = "UUID")]
    uuid: &'static str,
    #[serde(rename = "IDX")]
    index: i32,
    #[serde(rename = "BeamNumber")]
    number: i32,
    #[serde(rename = "BeamName")]
    name: &'a str,
    #[serde(rename = "BeamWidth")]
    width: i32,
    #[serde(rename = "BeamHeight")]
    height: i32,
    #[serde(rename = "BeamRefresh")]
    refresh: i32,
    #[serde(rename = "BeamPrimary")]
    primary: u8,
    #[serde(rename = "BeamX")]
    x: i32,
    #[serde(rename = "BeamY")]
    y: i32,
}

impl<'a> App<'a> {
    unsafe fn for_display(display: &'a Display, hdr: u8) -> Result<Self, std::str::Utf8Error> {
        let name = unsafe { display.name.read() }?;
        let title = if display.virtual_screen {
            Cow::Borrowed(name)
        } else {
            let primary = if display.primary {
                ", основной"
            } else {
                ""
            };
            Cow::Owned(format!(
                "{}. {name} ({}×{}){primary}",
                display.number, display.width, display.height
            ))
        };
        Ok(Self {
            hdr,
            title,
            virtual_screen: display.virtual_screen.then_some(1),
            id: display.id,
            uuid: "",
            index: display.number,
            number: display.number,
            name,
            width: display.width,
            height: display.height,
            refresh: display.refresh,
            primary: u8::from(display.primary),
            x: display.x,
            y: display.y,
        })
    }
}

#[derive(Serialize)]
struct DeniedApp {
    #[serde(rename = "IsHdrSupported")]
    hdr: u8,
    #[serde(rename = "AppTitle")]
    title: &'static str,
    #[serde(rename = "UUID")]
    uuid: &'static str,
    #[serde(rename = "IDX")]
    index: i32,
    #[serde(rename = "ID")]
    id: i32,
}

/// Display views refer to the authorized snapshot chosen by the native caller.
/// Their strings must remain valid through the synchronous output callback.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_app_list_write(
    displays: *const Display,
    count: usize,
    allowed: bool,
    hdr: bool,
    context: *mut c_void,
    output: Output,
) -> bool {
    if !allowed {
        let denied = DeniedApp {
            hdr: 0,
            title: "Permission Denied",
            uuid: "",
            index: 0,
            id: 114514,
        };
        let catalogue = Catalogue {
            status: 200,
            apps: vec![denied],
        };
        return unsafe { write_xml(&catalogue, context, output) };
    }
    let apps = if count == 0 {
        Vec::new()
    } else {
        let display_list = unsafe { slice::from_raw_parts(displays, count) };
        let apps = display_list
            .iter()
            .map(|display| unsafe { App::for_display(display, u8::from(hdr)) })
            .collect::<Result<Vec<_>, _>>();
        let Ok(apps) = apps else {
            return false;
        };
        apps
    };
    unsafe { write_xml(&Catalogue { status: 200, apps }, context, output) }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn keeps_virtual_display_fields_and_negative_coordinates_in_the_game_stream_list() {
        let display = Display {
            name: "Монитор & ТВ".into(),
            id: 19,
            number: 1,
            width: 1920,
            height: 1080,
            refresh: 120,
            x: -1920,
            y: 0,
            primary: true,
            virtual_screen: false,
        };
        let physical = unsafe { App::for_display(&display, 1) }.unwrap();
        let virtual_display = Display {
            name: "Виртуальный экран".into(),
            id: 56,
            virtual_screen: true,
            ..display
        };
        let virtual_app = unsafe { App::for_display(&virtual_display, 1) }.unwrap();
        let xml = quick_xml::se::to_string(&Catalogue {
            status: 200,
            apps: vec![physical, virtual_app],
        })
        .unwrap();
        assert!(
            xml.contains(
                "<AppTitle>1. Монитор &amp; ТВ (1920×1080), основной</AppTitle><ID>19</ID>"
            )
        );
        assert!(xml.contains("<BeamX>-1920</BeamX><BeamY>0</BeamY></App>"));
        assert!(xml.contains(
            "<AppTitle>Виртуальный экран</AppTitle><BeamVirtual>1</BeamVirtual><ID>56</ID>"
        ));
    }
}
