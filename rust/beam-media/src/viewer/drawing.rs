use std::{
    collections::VecDeque,
    time::{Duration, Instant},
};

use super::input::{
    BUTTON, CTRL, DOWN, Event, FOCUS_GAINED, FOCUS_LOST, KEY, MOTION, POINTER_LEAVE,
};

const SAMPLE_INTERVAL: Duration = Duration::from_millis(16);
const FLUSH_INTERVAL: Duration = Duration::from_millis(35);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Brush {
    pub color: u32,
    pub width: u8,
    pub opacity: u8,
    pub lifetime: u8,
    pub eraser: bool,
}

impl Default for Brush {
    fn default() -> Self {
        Self {
            color: 0xffca28,
            width: 2,
            opacity: 100,
            lifetime: 1,
            eraser: false,
        }
    }
}

impl Brush {
    pub const COLORS: [(u32, &'static str); 4] = [
        (0xffca28, "Жёлтый"),
        (0xff5252, "Красный"),
        (0x40c4ff, "Синий"),
        (0x69f0ae, "Зелёный"),
    ];

    pub fn validated(self) -> Self {
        Self {
            color: self.color.min(0xffffff),
            width: self.width.clamp(1, 12),
            opacity: self.opacity.clamp(20, 100),
            lifetime: self.lifetime.clamp(1, 60),
            eraser: self.eraser,
        }
    }
}

pub enum DrawingCommand {
    Clear,
    Points {
        stroke: u64,
        brush: Brush,
        points: Vec<[u16; 2]>,
    },
}

const PREVIEW_TAIL: Duration = Duration::from_millis(130);
const MAX_MARKS: usize = 192;

#[derive(Clone, Copy)]
#[repr(C)]
pub(super) struct InkMark {
    x0: f32,
    y0: f32,
    x1: f32,
    y1: f32,
    width: f32,
    alpha: f32,
    color: u32,
}

struct Segment {
    start: [u16; 2],
    end: [u16; 2],
    brush: Brush,
    expires: Instant,
}

#[derive(Default)]
pub(super) struct Drawing {
    allowed: bool,
    enabled: bool,
    brush: Brush,
    marks: VecDeque<Segment>,
    dirty: bool,
    modifiers: u32,
    captured_left: bool,
    pressed: bool,
    stroke: u64,
    points: Vec<[u16; 2]>,
    last: Option<[u16; 2]>,
    tail: Option<[u16; 2]>,
    sampled: Option<Instant>,
    flush_at: Option<Instant>,
    total: usize,
}

impl Drawing {
    pub fn new(allowed: bool) -> Self {
        Self {
            allowed,
            enabled: allowed,
            ..Self::default()
        }
    }

    pub fn armed(&self) -> bool {
        self.enabled && self.modifiers == CTRL
    }

    pub fn enabled(&self) -> bool {
        self.enabled
    }

    pub fn set_enabled(&mut self, enabled: bool) {
        self.enabled = self.allowed && enabled;
        if !self.enabled {
            self.end_stroke();
            self.clear_preview();
        }
    }

    pub fn set_brush(&mut self, brush: Brush) {
        self.brush = brush.validated();
    }

    fn clear_preview(&mut self) {
        self.dirty |= !self.marks.is_empty();
        self.marks.clear();
    }

    pub fn preview_changed(&mut self, now: Instant) -> bool {
        let count = self.marks.len();
        self.marks.retain(|mark| now < mark.expires);
        std::mem::take(&mut self.dirty) || self.marks.len() != count
    }

    pub fn preview_wait(&self, now: Instant) -> Option<Duration> {
        self.marks
            .front()
            .map(|mark| mark.expires.saturating_duration_since(now))
    }

    pub fn preview(&self, [w, h]: [f32; 2], out: &mut Vec<InkMark>) {
        out.clear();
        out.extend(self.marks.iter().map(|mark| {
            let at = |point: [u16; 2]| {
                [
                    f32::from(point[0]) * w / 10000.0,
                    f32::from(point[1]) * h / 10000.0,
                ]
            };
            let [x0, y0] = at(mark.start);
            let [x1, y1] = at(mark.end);
            InkMark {
                x0,
                y0,
                x1,
                y1,
                width: f32::from(mark.brush.width),
                alpha: f32::from(mark.brush.opacity) / 100.0,
                color: mark.brush.color,
            }
        }));
    }

    pub fn capturing(&self) -> bool {
        self.captured_left
    }

    pub fn wants_press(&self, event: &Event) -> bool {
        self.armed() && event.kind == BUTTON && event.code == 1 && event.flags & DOWN != 0
    }

    pub fn end_stroke(&mut self) {
        self.pressed = false;
        if self.tail.is_some() || !self.points.is_empty() {
            self.flush_at = Some(Instant::now());
        }
    }

    pub fn cancel_stroke(&mut self) {
        self.clear_preview();
        self.pressed = false;
        self.points.clear();
        self.tail = None;
        self.flush_at = None;
    }

    pub fn flush_wait(&self, now: Instant) -> Option<Duration> {
        self.flush_at.map(|at| at.saturating_duration_since(now))
    }

    pub fn handle(&mut self, event: &Event) -> bool {
        if !self.allowed {
            return false;
        }
        match event.kind {
            KEY | FOCUS_GAINED => {
                self.modifiers = event.modifiers;
                if !self.armed() {
                    self.end_stroke();
                }
            }
            FOCUS_LOST => {
                self.modifiers = 0;
                self.captured_left = false;
                self.end_stroke();
            }
            POINTER_LEAVE => self.end_stroke(),
            BUTTON if event.code == 1 => {
                if event.flags & DOWN != 0 {
                    if !self.armed() || !event.inside() {
                        return false;
                    }
                    self.captured_left = true;
                    if !self.points.is_empty() {
                        return true;
                    }
                    self.stroke = self.stroke.wrapping_add(1);
                    self.total = 0;
                    self.last = None;
                    self.pressed = true;
                    self.sample(event, true, Instant::now());
                } else if self.captured_left {
                    self.captured_left = false;
                    if self.pressed {
                        self.sample(event, true, Instant::now());
                    }
                    self.end_stroke();
                } else {
                    return false;
                }
                return true;
            }
            MOTION if self.captured_left => {
                if self.pressed {
                    self.sample(event, false, Instant::now());
                }
                return true;
            }
            _ => {}
        }
        false
    }

    fn sample(&mut self, event: &Event, force: bool, now: Instant) {
        if !event.inside() || event.width < 2 || event.height < 2 {
            self.end_stroke();
            return;
        }
        let point = [
            ((event.x / (event.width - 1) as f32) * 10000.0)
                .round()
                .min(10000.0) as u16,
            ((event.y / (event.height - 1) as f32) * 10000.0)
                .round()
                .min(10000.0) as u16,
        ];
        if !force && self.sampled.is_some_and(|at| now - at < SAMPLE_INTERVAL) {
            // Keep the latest position even if Ctrl is released before the next sample.
            self.tail = (self.last != Some(point)).then_some(point);
            if self.tail.is_some() {
                self.flush_at.get_or_insert(now + FLUSH_INTERVAL);
            }
        } else {
            self.tail = None;
            self.push_point(point, now);
        }
    }

    fn push_point(&mut self, point: [u16; 2], now: Instant) {
        if self.last == Some(point) || self.points.len() == 32 {
            return;
        }
        if self.total == 480 {
            if !self.points.is_empty() {
                self.flush_at = Some(now);
                return;
            }
            self.stroke = self.stroke.wrapping_add(1);
            self.total = 0;
            if let Some(last) = self.last {
                self.points.push(last);
                self.total += 1;
            }
        }
        if !self.brush.eraser {
            if self.marks.len() == MAX_MARKS {
                self.marks.pop_front();
            }
            // The server paints the persistent stroke in the captured desktop.
            // This tail makes the newest input visible until that video arrives.
            self.marks.push_back(Segment {
                start: self.last.unwrap_or(point),
                end: point,
                brush: self.brush,
                expires: now + PREVIEW_TAIL,
            });
            self.dirty = true;
        } else {
            self.clear_preview();
        }
        self.last = Some(point);
        self.sampled = Some(now);
        self.total += 1;
        self.points.push(point);
        if self.points.len() == 32 {
            self.flush_at = Some(now);
        } else {
            self.flush_at.get_or_insert(now + FLUSH_INTERVAL);
        }
    }

    pub fn take(&mut self, now: Instant, brush: Brush) -> Option<DrawingCommand> {
        if self.flush_wait(now)? != Duration::ZERO {
            return None;
        }
        if let Some(point) = self.tail.take() {
            self.push_point(point, now);
        }
        self.flush_at = None;
        (!self.points.is_empty()).then(|| DrawingCommand::Points {
            stroke: self.stroke,
            brush,
            points: std::mem::take(&mut self.points),
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn preview_uses_brush_values_and_expires_without_a_new_frame() {
        let mut drawing = Drawing::new(true);
        drawing.set_brush(Brush {
            color: 0xff0000,
            width: 7,
            opacity: 60,
            lifetime: 42,
            eraser: false,
        });
        let start = Instant::now();
        drawing.push_point([5000, 2500], start);
        assert!(drawing.preview_changed(start));
        let mut marks = Vec::new();
        drawing.preview([400.0, 200.0], &mut marks);
        assert_eq!(
            (marks[0].x1, marks[0].y1, marks[0].width, marks[0].color),
            (200.0, 50.0, 7.0, 0xff0000)
        );
        assert_eq!(marks[0].alpha, 0.6);
        assert!(drawing.preview_changed(start + PREVIEW_TAIL));
        drawing.preview([400.0, 200.0], &mut marks);
        assert!(marks.is_empty());
    }

    #[test]
    fn chord_owns_left_button_even_after_ctrl_is_released() {
        let mut drawing = Drawing::new(true);
        let mut mouse = Event {
            kind: BUTTON,
            code: 1,
            flags: DOWN,
            x: 32.0,
            y: 64.0,
            width: 100,
            height: 100,
            ..Event::default()
        };
        assert!(!drawing.handle(&mouse));
        drawing.handle(&Event {
            kind: KEY,
            modifiers: 2,
            ..Event::default()
        });
        assert!(drawing.handle(&mouse));
        drawing.handle(&Event {
            kind: KEY,
            ..Event::default()
        });
        assert!(drawing.capturing());
        mouse.flags = 0;
        assert!(drawing.handle(&mouse));
        assert!(!drawing.capturing());
        assert!(drawing.take(Instant::now(), Brush::default()).is_some());

        let mut denied = Drawing::new(false);
        denied.handle(&Event {
            kind: KEY,
            modifiers: 2,
            ..Event::default()
        });
        mouse.flags = DOWN;
        assert!(!denied.handle(&mouse));
    }

    #[test]
    fn maps_to_monitor_and_flushes_on_release() {
        let mut drawing = Drawing::new(true);
        drawing.handle(&Event {
            kind: KEY,
            modifiers: 2,
            ..Event::default()
        });
        let click = Event {
            kind: BUTTON,
            code: 1,
            flags: DOWN,
            x: 50.0,
            y: 100.0,
            width: 101,
            height: 101,
            ..Event::default()
        };
        assert!(drawing.handle(&click));
        assert!(drawing.handle(&Event { flags: 0, ..click }));
        assert!(matches!(
            drawing.take(Instant::now(), Brush::default()),
            Some(DrawingCommand::Points { points, .. }) if points == [[5000, 10000]]
        ));
        assert!(drawing.take(Instant::now(), Brush::default()).is_none());
    }

    #[test]
    fn cancels_incomplete_stroke_on_screen_switch() {
        let mut drawing = Drawing::new(true);
        drawing.handle(&Event {
            kind: KEY,
            modifiers: 2,
            ..Event::default()
        });
        drawing.handle(&Event {
            kind: BUTTON,
            code: 1,
            flags: DOWN,
            width: 100,
            height: 100,
            ..Event::default()
        });
        drawing.cancel_stroke();
        drawing.end_stroke();
        assert!(drawing.take(Instant::now(), Brush::default()).is_none());
    }

    #[test]
    fn sends_while_holding_the_pointer_still() {
        let mut drawing = Drawing::new(true);
        drawing.handle(&Event {
            kind: KEY,
            modifiers: CTRL,
            ..Event::default()
        });
        let now = Instant::now();
        assert!(drawing.handle(&Event {
            kind: BUTTON,
            code: 1,
            flags: DOWN,
            width: 100,
            height: 100,
            ..Event::default()
        }));
        let wait = drawing.flush_wait(now).unwrap();
        assert!(wait >= Duration::from_millis(35));
        let brush = Brush::default();
        assert!(drawing.take(now, brush).is_none());
        assert!(matches!(
            drawing.take(now + wait, brush),
            Some(DrawingCommand::Points { brush, points, .. })
                if brush.width == 2 && brush.lifetime == 1 && points == [[0, 0]]
        ));
        assert!(drawing.capturing());
    }

    #[test]
    fn focus_gain_can_arm_drawing_with_ctrl_already_held() {
        let mut drawing = Drawing::new(true);
        drawing.handle(&Event {
            kind: FOCUS_GAINED,
            modifiers: CTRL,
            ..Event::default()
        });
        assert!(drawing.armed());
        drawing.handle(&Event {
            kind: FOCUS_LOST,
            ..Event::default()
        });
        assert!(!drawing.armed());
    }

    #[test]
    fn keeps_last_position_when_ctrl_is_released_during_a_quick_drag() {
        let mut drawing = Drawing::new(true);
        drawing.handle(&Event {
            kind: KEY,
            modifiers: CTRL,
            ..Event::default()
        });
        let click = Event {
            kind: BUTTON,
            code: 1,
            flags: DOWN,
            width: 101,
            height: 101,
            ..Event::default()
        };
        assert!(drawing.handle(&click));
        drawing.sample(
            &Event {
                kind: MOTION,
                x: 25.0,
                y: 30.0,
                ..click
            },
            false,
            drawing.sampled.unwrap() + Duration::from_millis(5),
        );
        drawing.handle(&Event {
            kind: KEY,
            ..Event::default()
        });
        assert!(matches!(
            drawing.take(Instant::now(), Brush::default()),
            Some(DrawingCommand::Points { points, .. }) if points == [[0, 0], [2500, 3000]]
        ));
        assert!(drawing.capturing());
    }
}
