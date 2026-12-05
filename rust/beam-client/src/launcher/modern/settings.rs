use beam_media::viewer::{Brush, OverlaySettings};

use super::{
    super::theme::{ColorMode, Style},
    Options,
    preferences::Settings,
};

pub(super) fn read(settings: Settings, overlay: OverlaySettings) -> Options {
    let stream = settings.stream;
    Options {
        audio: settings.audio,
        fullscreen: settings.fullscreen,
        view_only: settings.view_only,
        software_decoding: settings.software_decoding,
        adaptive_network: settings.adaptive_network,
        auto_discovery: settings.auto_discovery,
        pip: settings.pip,
        full_capture: settings.full_capture(),
        width: stream.width,
        height: stream.height,
        fps: stream.fps,
        manual_bitrate: settings.manual_bitrate(),
        bitrate_kbps: stream.bitrate_kbps,
        audio_layout: match stream.audio_channels {
            6 => 1,
            8 => 2,
            _ => 0,
        },
        theme: i32::from(settings.appearance.style == Style::Swiss),
        color_mode: match settings.appearance.color_mode {
            ColorMode::System => 0,
            ColorMode::Light => 1,
            ColorMode::Dark => 2,
        },
        stretch: overlay.stretch,
        clipboard: settings.clipboard,
        classic_visible: overlay.classic_visible,
        mode_toasts: overlay.mode_toasts,
        update_autocheck: settings.update_autocheck,
        update_autoinstall: settings.update_autoinstall,
        system_keys: overlay.system_keys.unwrap_or(settings.full_capture()),
        overlay_scale: i32::from(overlay.scale),
        overlay_opacity: i32::from(overlay.opacity),
        reset_overlay: false,
        brush_color: Brush::COLORS
            .iter()
            .position(|(color, _)| *color == overlay.brush.color)
            .map_or(-1, |i| i as i32),
        brush_width: i32::from(overlay.brush.width),
        brush_opacity: i32::from(overlay.brush.opacity),
        brush_lifetime: i32::from(overlay.brush.lifetime),
        eraser: overlay.brush.eraser,
    }
}

pub(super) fn apply(settings: &mut Settings, was: &Options, next: &Options) {
    let other_profile = settings.full_capture() != was.full_capture;
    if other_profile {
        settings.switch_mode();
    }
    if was.update_autocheck != next.update_autocheck {
        settings.update_autocheck = next.update_autocheck;
    }
    if was.update_autoinstall != next.update_autoinstall {
        settings.update_autoinstall = next.update_autoinstall;
    }
    if was.audio != next.audio {
        settings.audio = next.audio;
    }
    if was.fullscreen != next.fullscreen {
        settings.fullscreen = next.fullscreen;
    }
    if was.view_only != next.view_only {
        settings.view_only = next.view_only;
    }
    if was.clipboard != next.clipboard {
        settings.clipboard = next.clipboard;
    }
    if was.software_decoding != next.software_decoding {
        settings.software_decoding = next.software_decoding;
    }
    if was.adaptive_network != next.adaptive_network {
        settings.adaptive_network = next.adaptive_network;
    }
    if was.auto_discovery != next.auto_discovery {
        settings.auto_discovery = next.auto_discovery;
    }
    if was.pip != next.pip {
        settings.pip = next.pip;
    }
    if was.theme != next.theme {
        settings.appearance.style = if next.theme == 1 {
            Style::Swiss
        } else {
            Style::Beam
        };
    }
    if was.color_mode != next.color_mode {
        settings.appearance.color_mode = match next.color_mode {
            1 => ColorMode::Light,
            2 => ColorMode::Dark,
            _ => ColorMode::System,
        };
    }

    let mut stream = settings.stream;
    if (was.width, was.height) != (next.width, next.height) {
        stream.width = next.width;
        stream.height = next.height;
    }
    if was.fps != next.fps {
        stream.fps = next.fps;
    }
    if was.manual_bitrate != next.manual_bitrate {
        stream.stream_profile = if next.manual_bitrate {
            crate::video_probe::StreamProfile::Manual
        } else {
            crate::video_probe::StreamProfile::Auto
        };
    }
    if was.bitrate_kbps != next.bitrate_kbps {
        stream.bitrate_kbps = next.bitrate_kbps;
    }
    if was.audio_layout != next.audio_layout {
        stream.audio_channels = match next.audio_layout {
            1 => 6,
            2 => 8,
            _ => 2,
        };
    }
    if stream.is_supported() {
        settings.stream = stream;
    }
    if other_profile {
        settings.switch_mode();
    }
}

pub(super) fn overlay_has_changes(was: &Options, next: &Options) -> bool {
    was.stretch != next.stretch
        || was.classic_visible != next.classic_visible
        || was.mode_toasts != next.mode_toasts
        || was.system_keys != next.system_keys
        || was.overlay_scale != next.overlay_scale
        || was.overlay_opacity != next.overlay_opacity
        || was.brush_color != next.brush_color
        || was.brush_width != next.brush_width
        || was.brush_opacity != next.brush_opacity
        || was.brush_lifetime != next.brush_lifetime
        || was.eraser != next.eraser
        || next.reset_overlay
}

pub(super) fn apply_overlay(overlay: &mut OverlaySettings, was: &Options, next: &Options) {
    if was.stretch != next.stretch {
        overlay.stretch = next.stretch;
    }
    if was.classic_visible != next.classic_visible {
        overlay.classic_visible = next.classic_visible;
    }
    if was.system_keys != next.system_keys {
        overlay.system_keys = Some(next.system_keys);
    }
    if was.mode_toasts != next.mode_toasts {
        overlay.mode_toasts = next.mode_toasts;
    }
    if was.overlay_scale != next.overlay_scale {
        overlay.scale = next.overlay_scale.clamp(75, 125) as u8;
    }
    if was.overlay_opacity != next.overlay_opacity {
        overlay.opacity = next.overlay_opacity.clamp(45, 100) as u8;
    }
    if was.brush_color != next.brush_color
        && let Some(&(color, _)) = Brush::COLORS.get(next.brush_color as usize)
    {
        overlay.brush.color = color;
    }
    if was.brush_width != next.brush_width {
        overlay.brush.width = next.brush_width.clamp(1, 12) as u8;
    }
    if was.brush_opacity != next.brush_opacity {
        overlay.brush.opacity = next.brush_opacity.clamp(20, 100) as u8;
    }
    if was.brush_lifetime != next.brush_lifetime {
        overlay.brush.lifetime = next.brush_lifetime.clamp(1, 60) as u8;
    }
    if was.eraser != next.eraser {
        overlay.brush.eraser = next.eraser;
    }
    if next.reset_overlay {
        overlay.x = 0.0;
        overlay.y = 0.0;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn overlay_options_apply_without_changing_other_profile_fields() {
        let mut live = OverlaySettings {
            x: 0.6,
            y: 0.8,
            ..OverlaySettings::default()
        };
        let before = read(Settings::default(), live);
        let mut after = before.clone();
        after.mode_toasts = false;
        after.overlay_scale = 180;
        after.overlay_opacity = 0;
        after.reset_overlay = true;
        after.brush_color = 1;
        after.brush_width = 15;
        after.brush_opacity = 1;
        after.brush_lifetime = 60;
        after.eraser = true;
        assert!(overlay_has_changes(&before, &after));
        apply_overlay(&mut live, &before, &after);
        assert_eq!(
            (live.x, live.y, live.scale, live.opacity),
            (0.0, 0.0, 125, 45)
        );
        assert!(!live.mode_toasts);
        assert_eq!(
            live.brush,
            Brush {
                color: Brush::COLORS[1].0,
                width: 12,
                opacity: 20,
                lifetime: 60,
                eraser: true,
            }
        );
        assert!(!live.stretch);
    }

    #[test]
    fn editing_inactive_profile_keeps_active_video_audio_and_appearance() {
        let mut prefs = Settings::default();
        prefs.initialize_profiles();
        let active = prefs;
        prefs.switch_mode();
        let before = read(prefs, OverlaySettings::default());
        prefs.switch_mode();

        let mut after = before.clone();
        after.audio = true;
        after.fullscreen = true;
        after.fps = 120;
        after.manual_bitrate = true;
        after.bitrate_kbps = 18625;
        after.theme = 1;
        apply(&mut prefs, &before, &after);

        assert_eq!(prefs.full_capture(), active.full_capture());
        assert_eq!(prefs.audio, active.audio);
        assert_eq!(prefs.fullscreen, active.fullscreen);
        assert_eq!(prefs.stream.fps, active.stream.fps);
        assert_eq!(prefs.stream.bitrate_kbps, active.stream.bitrate_kbps);
        assert!(prefs.appearance == active.appearance);

        prefs.switch_mode();
        assert!(prefs.full_capture() && prefs.audio && prefs.fullscreen);
        assert_eq!(prefs.stream.fps, 120);
        assert_eq!(prefs.stream.bitrate_kbps, 18625);
        assert!(prefs.manual_bitrate());
        assert!(prefs.appearance.style == Style::Swiss);
    }
}
