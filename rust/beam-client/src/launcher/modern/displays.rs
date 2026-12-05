use beam_protocol::applist::App;

use super::{Display, MonitorShape};

pub(super) fn card(app: &App) -> Display {
    let details = if app.width > 0 && app.height > 0 {
        let size = format!("{} × {}", app.width, app.height);
        if app.refresh > 0 {
            format!("{size} · {} Гц", app.refresh)
        } else {
            size
        }
    } else {
        "Разрешение экрана недоступно".to_owned()
    };
    Display {
        id: app.id,
        title: super::super::scenes::screen_title(app).into(),
        details: details.into(),
        primary: app.primary != 0 && app.is_physical_display(),
        is_virtual: app.virtual_display != 0,
    }
}

pub(super) fn monitor_shapes(apps: &[App]) -> Vec<MonitorShape> {
    let mut monitors = super::super::scenes::monitor_layout(apps);
    // Keep an identifiable tile for older hosts that omit display dimensions.
    if monitors.len() != apps.iter().filter(|app| app.is_physical_display()).count() {
        let mut left = 0;
        monitors = apps
            .iter()
            .enumerate()
            .filter(|(_, app)| app.is_physical_display())
            .map(|(index, app)| {
                let width = i64::from(if app.width > 0 { app.width } else { 1920 });
                let height = i64::from(if app.height > 0 { app.height } else { 1080 });
                let monitor = super::super::scenes::Monitor {
                    index,
                    number: app.number,
                    x: left,
                    y: 0,
                    width,
                    height,
                };
                left += width;
                monitor
            })
            .collect();
    }
    let Some(left) = monitors.iter().map(|monitor| monitor.x).min() else {
        return Vec::new();
    };
    let top = monitors.iter().map(|monitor| monitor.y).min().unwrap_or(0);
    let right = monitors
        .iter()
        .map(|monitor| monitor.x + monitor.width)
        .max()
        .unwrap_or(left + 1);
    let bottom = monitors
        .iter()
        .map(|monitor| monitor.y + monitor.height)
        .max()
        .unwrap_or(top + 1);
    let width = (right - left) as f32;
    let height = (bottom - top) as f32;
    // The preview has a 2:1 frame. Fit the entire desktop into it.
    let scale = (2.0 / width).min(1.0 / height);
    let offset_x = (2.0 - width * scale) / 2.0;
    let offset_y = (1.0 - height * scale) / 2.0;
    monitors
        .into_iter()
        .map(|monitor| MonitorShape {
            id: apps[monitor.index].id,
            number: monitor
                .number
                .map(|number| number.to_string())
                .unwrap_or_default()
                .into(),
            left: (offset_x + (monitor.x - left) as f32 * scale) / 2.0,
            top: offset_y + (monitor.y - top) as f32 * scale,
            width: monitor.width as f32 * scale / 2.0,
            height: monitor.height as f32 * scale,
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use beam_protocol::applist;

    #[test]
    fn previews_fit_negative_origins_and_keep_displays_in_their_relative_positions() {
        let apps = applist::from_xml(concat!(
            r#"<root status_code="200">"#,
            "<App><ID>1</ID><AppTitle>Left</AppTitle><BeamNumber>1</BeamNumber>",
            "<BeamWidth>1080</BeamWidth><BeamHeight>1920</BeamHeight><BeamX>-1080</BeamX>",
            "<BeamY>-600</BeamY></App>",
            "<App><ID>2</ID><AppTitle>Primary</AppTitle><BeamNumber>2</BeamNumber>",
            "<BeamWidth>1920</BeamWidth><BeamHeight>1080</BeamHeight><BeamPrimary>1</BeamPrimary></App>",
            "<App><ID>3</ID><AppTitle>Virtual</AppTitle><BeamVirtual>1</BeamVirtual></App>",
            "</root>",
        )).unwrap();
        let shapes = monitor_shapes(&apps);
        assert_eq!(shapes.len(), 2);
        assert!(shapes[0].left < shapes[1].left && shapes[0].top < shapes[1].top);
        for shape in shapes {
            assert!(shape.left >= 0.0 && shape.top >= 0.0);
            assert!(shape.left + shape.width <= 1.001 && shape.top + shape.height <= 1.001);
        }
    }
}
