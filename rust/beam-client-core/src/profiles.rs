use serde::{Deserialize, Serialize};

#[derive(Clone, Copy, Debug, Default, Deserialize, Eq, PartialEq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Mode {
    FullCapture,
    #[default]
    Work,
}

impl Mode {
    pub const fn other(self) -> Self {
        match self {
            Self::FullCapture => Self::Work,
            Self::Work => Self::FullCapture,
        }
    }

    pub const fn from_full_capture(full: bool) -> Self {
        if full { Self::FullCapture } else { Self::Work }
    }
}

#[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq, Serialize)]
pub struct StreamOptions {
    pub width: i32,
    pub height: i32,
    pub fps: i32,
    pub bitrate_kbps: i32,
    pub audio: bool,
    pub clipboard: bool,
    pub adaptive_network: bool,
    pub view_only: bool,
}

impl Default for StreamOptions {
    fn default() -> Self {
        Self {
            width: 1280,
            height: 720,
            fps: 60,
            bitrate_kbps: 10_000,
            audio: false,
            clipboard: false,
            adaptive_network: true,
            view_only: true,
        }
    }
}

pub fn supported_mode(width: i32, height: i32, fps: i32, bitrate_kbps: i32) -> bool {
    (320..=1920).contains(&width)
        && (240..=1080).contains(&height)
        && width % 2 == 0
        && height % 2 == 0
        && (15..=120).contains(&fps)
        && (1_000..=50_000).contains(&bitrate_kbps)
}

#[derive(Clone, Copy, Debug, Default, Deserialize, Serialize)]
pub struct Profiles {
    pub active: Mode,
    pub full_capture: StreamOptions,
    pub work: StreamOptions,
}

impl Profiles {
    pub fn get(&self, mode: Mode) -> &StreamOptions {
        match mode {
            Mode::FullCapture => &self.full_capture,
            Mode::Work => &self.work,
        }
    }

    pub fn save(&mut self, mode: Mode, options: StreamOptions) -> bool {
        if !supported_mode(
            options.width,
            options.height,
            options.fps,
            options.bitrate_kbps,
        ) {
            return false;
        }
        match mode {
            Mode::FullCapture => self.full_capture = options,
            Mode::Work => self.work = options,
        }
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn settings_round_trip_independently() {
        let mut profiles = Profiles::default();
        let full = StreamOptions {
            width: 1920,
            height: 1080,
            fps: 120,
            ..StreamOptions::default()
        };
        assert!(profiles.save(Mode::FullCapture, full));
        profiles.active = profiles.active.other();
        let copy: Profiles =
            serde_json::from_slice(&serde_json::to_vec(&profiles).unwrap()).unwrap();
        assert_eq!(copy.active, Mode::FullCapture);
        assert_eq!(*copy.get(Mode::FullCapture), full);
        assert_eq!(*copy.get(Mode::Work), StreamOptions::default());
        assert!(!profiles.save(Mode::Work, StreamOptions { width: 555, ..full }));
    }
}
