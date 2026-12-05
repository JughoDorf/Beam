use std::time::{Duration, Instant};

use super::input::{
    BUTTON, DESKTOP_POINT, DOWN, Event, FOCUS_LOST, MOTION, OUTSIDE_WINDOW, POINTER_LEAVE, WHEEL,
};

const ASPECT: f32 = 16.0 / 9.0;
const SNAP_TIME: Duration = Duration::from_millis(140);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DesktopPoint {
    pub x: i32,
    pub y: i32,
}

pub(super) fn detached_bounds(point: DesktopPoint, geometry: [i32; 6]) -> Option<[i32; 4]> {
    let [left, top, area_width, area_height, width, height] = geometry.map(i64::from);
    if area_width <= 16 || area_height <= 40 || width <= 0 || height <= 0 {
        return None;
    }
    // SDL positions the client area. Leave space for the window decorations.
    let [left, top] = [left + 8, top + 32];
    let [area_width, area_height] = [area_width - 16, area_height - 40];
    let scale = 1.0_f64
        .min(area_width as f64 / width as f64)
        .min(area_height as f64 / height as f64);
    let [width, height] = [
        (width as f64 * scale).floor() as i64,
        (height as f64 * scale).floor() as i64,
    ];
    if width == 0 || height == 0 {
        return None;
    }
    let x = (i64::from(point.x) - width / 2).clamp(left, left + area_width - width);
    let y = (i64::from(point.y) - height / 2).clamp(top, top + area_height - height);
    Some([
        i32::try_from(x).ok()?,
        i32::try_from(y).ok()?,
        width as i32,
        height as i32,
    ])
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum PreviewAction {
    Show(u8),
    Swap,
    Detach(Option<DesktopPoint>),
    Close,
}

#[repr(u8)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Cursor {
    Default,
    Move,
    NorthwestSoutheast,
    NortheastSouthwest,
}

#[derive(Clone, Copy)]
struct Corner {
    left: bool,
    top: bool,
}

impl Corner {
    fn cursor(self) -> Cursor {
        if self.left == self.top {
            Cursor::NorthwestSoutheast
        } else {
            Cursor::NortheastSouthwest
        }
    }
}

#[derive(Clone, Copy)]
struct Drag {
    pointer: [f32; 2],
    rect: [f32; 4],
    corner: Option<Corner>,
    moved: bool,
}

struct Snap {
    from: [f32; 4],
    to: [f32; 4],
    started: Instant,
}

pub(super) struct Layout {
    viewport: [f32; 2],
    rect: [f32; 4],
    right: bool,
    bottom: bool,
    width: f32,
    visible: bool,
    hover: Cursor,
    drag: Option<Drag>,
    snap: Option<Snap>,
    pub action: Option<PreviewAction>,
}

impl Layout {
    pub fn new(width: i32, height: i32) -> Self {
        let mut layout = Self {
            viewport: [width.max(1) as f32, height.max(1) as f32],
            rect: [0.0; 4],
            right: true,
            bottom: true,
            width: 0.29,
            visible: false,
            hover: Cursor::Default,
            drag: None,
            snap: None,
            action: None,
        };
        layout.rect = layout.docked();
        layout
    }

    pub fn set_viewport(&mut self, width: u32, height: u32) -> bool {
        let dimensions = [width as f32, height as f32];
        if width == 0 || height == 0 || self.viewport == dimensions {
            return false;
        }
        self.viewport = dimensions;
        self.reset_position();
        self.visible
    }

    pub fn set_visible(&mut self, visible: bool) {
        if self.visible != visible {
            self.visible = visible;
            self.reset_position();
        }
    }

    fn reset_position(&mut self) {
        self.hover = Cursor::Default;
        self.drag = None;
        self.snap = None;
        self.rect = self.docked();
    }

    pub fn appearance(&self) -> (Option<[f32; 4]>, u8) {
        (
            self.visible.then_some(self.rect),
            if self.cursor() == Cursor::Default {
                184
            } else {
                255
            },
        )
    }

    pub fn dragging(&self) -> bool {
        self.drag.is_some()
    }

    pub fn cursor(&self) -> Cursor {
        self.drag.map_or(self.hover, |drag| {
            drag.corner.map_or(Cursor::Move, Corner::cursor)
        })
    }

    pub fn clear_hover(&mut self) -> bool {
        let changed = self.hover != Cursor::Default;
        self.hover = Cursor::Default;
        changed
    }

    pub fn animating(&self) -> bool {
        self.snap.is_some()
    }

    pub fn tick(&mut self, now: Instant) -> bool {
        let Some(snap) = &self.snap else { return false };
        let progress = (now.saturating_duration_since(snap.started).as_secs_f32()
            / SNAP_TIME.as_secs_f32())
        .min(1.0);
        if progress >= 1.0 {
            self.rect = snap.to;
            self.snap = None;
        } else {
            let blend = 1.0 - (1.0 - progress).powi(3);
            self.rect = std::array::from_fn(|i| snap.from[i] + (snap.to[i] - snap.from[i]) * blend);
        }
        true
    }

    pub fn handle(&mut self, event: &Event, now: Instant) -> Option<bool> {
        if !self.visible {
            return None;
        }
        if event.kind == FOCUS_LOST {
            self.reset_position();
            return None;
        }
        if event.kind == POINTER_LEAVE {
            self.clear_hover();
            return None;
        }
        let (inside, corner) = self.hit_test(event.x, event.y);
        let hover = if inside {
            corner.map_or(Cursor::Move, Corner::cursor)
        } else {
            Cursor::Default
        };
        match event.kind {
            MOTION => {
                let changed = self.hover != hover;
                self.hover = hover;
                if self.dragging() {
                    self.drag_to(event.x, event.y);
                    return Some(true);
                }
                (inside || changed).then_some(changed)
            }
            BUTTON if event.code == 1 => {
                if event.flags & DOWN != 0 && inside {
                    self.hover = hover;
                    self.snap = None;
                    self.drag = Some(Drag {
                        pointer: [event.x, event.y],
                        rect: self.rect,
                        corner,
                        moved: false,
                    });
                    return Some(true);
                }
                if event.flags & DOWN == 0 && self.dragging() {
                    self.drag_to(event.x, event.y);
                    let drag = self.drag.take()?;
                    self.hover = hover;
                    if drag.corner.is_none() {
                        let [width, height] = self.viewport;
                        if drag.moved && event.flags & OUTSIDE_WINDOW != 0 {
                            let position =
                                (event.flags & DESKTOP_POINT != 0).then_some(DesktopPoint {
                                    x: event.desktop_x,
                                    y: event.desktop_y,
                                });
                            self.action = Some(PreviewAction::Detach(position));
                        } else if drag.moved {
                            let [x, y, w, h] = self.rect;
                            self.right = x + w / 2.0 >= width / 2.0;
                            self.bottom = y + h / 2.0 >= height / 2.0;
                        } else {
                            self.action = Some(PreviewAction::Swap);
                        }
                    }
                    let target = self.docked();
                    if self.rect != target {
                        self.snap = Some(Snap {
                            from: self.rect,
                            to: target,
                            started: now,
                        });
                    }
                    return Some(true);
                }
                inside.then_some(false)
            }
            BUTTON if event.code == 3 && inside => {
                if event.flags & DOWN == 0 {
                    self.action = Some(PreviewAction::Close);
                }
                Some(true)
            }
            BUTTON | WHEEL if inside || self.dragging() => Some(false),
            _ => None,
        }
    }

    fn hit_test(&self, px: f32, py: f32) -> (bool, Option<Corner>) {
        let [x, y, w, h] = self.rect;
        if px < x || px >= x + w || py < y || py >= y + h {
            return (false, None);
        }
        let grip = (w / 14.0).clamp(7.0, 18.0);
        let left = px - x < grip;
        let top = py - y < grip;
        let corner = (left || x + w - px < grip) && (top || y + h - py < grip);
        (true, corner.then_some(Corner { left, top }))
    }

    fn drag_to(&mut self, x: f32, y: f32) {
        let Some(drag) = &mut self.drag else { return };
        let dx = x - drag.pointer[0];
        let dy = y - drag.pointer[1];
        drag.moved |= dx.abs().max(dy.abs()) > 4.0;
        if !drag.moved {
            return;
        }
        let drag = *drag;
        if let Some(corner) = drag.corner {
            self.resize(drag.rect, corner, dx, dy);
        } else {
            let [x, y, w, h] = drag.rect;
            self.rect[0] = (x + dx).clamp(0.0, (self.viewport[0] - w).max(0.0));
            self.rect[1] = (y + dy).clamp(0.0, (self.viewport[1] - h).max(0.0));
        }
    }

    fn resize(&mut self, start: [f32; 4], corner: Corner, dx: f32, dy: f32) {
        let [x, y, width, height] = start;
        let anchor_x = if corner.left { x + width } else { x };
        let anchor_y = if corner.top { y + height } else { y };
        let room_x = if corner.left {
            anchor_x
        } else {
            self.viewport[0] - anchor_x
        };
        let room_y = if corner.top {
            anchor_y
        } else {
            self.viewport[1] - anchor_y
        };
        let dx = if corner.left { -dx } else { dx };
        let dy = if corner.top { -dy } else { dy } * ASPECT;
        let delta = if dx.abs() >= dy.abs() { dx } else { dy };
        let max = self.max_width().min(room_x).min(room_y * ASPECT).max(0.0);
        let minimum = (self.viewport[0] * 0.17).min(max);
        let width = (width + delta).clamp(minimum, max);
        let height = width / ASPECT;
        self.width = width / self.viewport[0];
        self.rect = [
            if corner.left {
                anchor_x - width
            } else {
                anchor_x
            },
            if corner.top {
                anchor_y - height
            } else {
                anchor_y
            },
            width,
            height,
        ];
    }

    fn max_width(&self) -> f32 {
        (self.viewport[0] * 0.48).min(self.viewport[1] * 0.46 * ASPECT)
    }

    fn docked(&self) -> [f32; 4] {
        let [w, h] = self.viewport;
        let margin = (h * 0.023).min(w * 0.1);
        let width = (w * self.width.clamp(0.17, 0.48)).min(self.max_width());
        let height = width / ASPECT;
        [
            if self.right {
                w - width - margin
            } else {
                margin
            },
            if self.bottom {
                h - height - margin
            } else {
                margin
            },
            width,
            height,
        ]
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pointer(kind: u32, x: f32, y: f32, down: bool) -> Event {
        Event {
            kind,
            code: 1,
            x,
            y,
            width: 1000,
            height: 600,
            flags: u32::from(down)
                | if x < 0.0 || y < 0.0 {
                    OUTSIDE_WINDOW
                } else {
                    0
                },
            ..Event::default()
        }
    }

    #[test]
    fn drag_animates_to_corner_and_preserves_the_desktop_drop_point() {
        let now = Instant::now();
        let mut layout = Layout::new(1000, 600);
        layout.set_visible(true);
        let [x, y, w, h] = layout.appearance().0.unwrap();
        assert_eq!(layout.appearance().1, 184);
        layout.handle(&pointer(BUTTON, x + w / 2.0, y + h / 2.0, true), now);
        layout.handle(&pointer(MOTION, 150.0, 100.0, false), now);
        layout.handle(&pointer(BUTTON, 150.0, 100.0, false), now);
        let unsettled = layout.rect;
        assert!(layout.animating());
        assert!(layout.tick(now + SNAP_TIME / 2));
        assert_ne!(layout.rect, unsettled);
        layout.tick(now + SNAP_TIME);
        let [x, y, w, h] = layout.rect;
        assert!(x < 20.0 && y < 20.0);
        assert!(!layout.animating() && layout.action.is_none());
        layout.handle(&pointer(BUTTON, x + w / 2.0, y + h / 2.0, true), now);
        layout.handle(&pointer(MOTION, -70.0, 150.0, false), now);
        let mut drop = pointer(BUTTON, -70.0, 150.0, false);
        drop.flags |= DESKTOP_POINT;
        drop.desktop_x = -1920;
        drop.desktop_y = 350;
        layout.handle(&drop, now);
        assert!(matches!(
            layout.action,
            Some(PreviewAction::Detach(Some(DesktopPoint {
                x: -1920,
                y: 350
            })))
        ));
    }

    #[test]
    fn four_corners_resize_vertically_around_the_opposite_vertex() {
        let now = Instant::now();
        for top in [true, false] {
            for left in [true, false] {
                let mut layout = Layout::new(1000, 600);
                layout.set_visible(true);
                let [x, y, w, h] = layout.rect;
                let px = if left { x + 1.0 } else { x + w - 1.0 };
                let py = if top { y + 1.0 } else { y + h - 1.0 };
                let expected_x = if left { x + w } else { x };
                let expected_y = if top { y + h } else { y };
                layout.handle(&pointer(BUTTON, px, py, true), now);
                // Shrink vertically. Some corners are already near the edge.
                let next_y = py + if top { 30.0 } else { -30.0 };
                layout.handle(&pointer(MOTION, px, next_y, false), now);
                let [a, b, width, height] = layout.rect;
                assert!(width < w && height < h);
                assert!((width / height - ASPECT).abs() < 0.001);
                assert!(((if left { a + width } else { a }) - expected_x).abs() < 0.01);
                assert!(((if top { b + height } else { b }) - expected_y).abs() < 0.01);
                layout.handle(&pointer(BUTTON, px, next_y, false), now);
                assert!(layout.action.is_none());
                layout.tick(now + SNAP_TIME);
                let [x, y, w, h] = layout.rect;
                layout.handle(&pointer(BUTTON, x + w / 2.0, y + h / 2.0, true), now);
                layout.handle(&pointer(BUTTON, x + w / 2.0, y + h / 2.0, false), now);
                assert!(matches!(layout.action, Some(PreviewAction::Swap)));
            }
        }
    }

    #[test]
    fn a_new_video_size_redocks_without_a_pointer_event() {
        let mut layout = Layout::new(1920, 1080);
        layout.set_visible(true);
        assert!(layout.set_viewport(320, 480));
        let [x, y, w, h] = layout.rect;
        assert!(x >= 0.0 && y >= 0.0 && x + w <= 320.0 && y + h <= 480.0);
        assert!(!layout.set_viewport(320, 480));
    }

    #[test]
    fn keeps_a_detached_window_on_a_negative_coordinate_work_area() {
        let point = DesktopPoint { x: -1918, y: 37 };
        let rect = detached_bounds(point, [-1920, 0, 1920, 1040, 960, 540]);
        assert_eq!(rect, Some([-1912, 32, 960, 540]));
        let [x, y, w, h] = detached_bounds(
            DesktopPoint { x: -13, y: 425 },
            [-680, 25, 680, 430, 960, 540],
        )
        .unwrap();
        assert!(x >= -680 && x + w <= 0 && y >= 25 && y + h <= 455);
        assert!((w as f32 / h as f32 - ASPECT).abs() < 0.01);
    }
}
