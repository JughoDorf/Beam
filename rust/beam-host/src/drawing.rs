use crate::server_info::Text;
use serde_json::Value;
use std::{ffi::c_void, slice};

const MAX_BODY_BYTES: usize = 8192;
const MAX_STROKES: usize = 64;
const MAX_STROKE_POINTS: usize = 512;
const MAX_BATCH_POINTS: usize = 32;
const FADE_MS: u64 = 500;
const FRAME_MS: u64 = 50;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
struct Geometry {
    x: i32,
    y: i32,
    width: i32,
    height: i32,
}

impl Geometry {
    fn valid(self) -> bool {
        (1..=16_384).contains(&self.width)
            && (1..=16_384).contains(&self.height)
            && i64::from(self.width) * i64::from(self.height) <= 16_000_000
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
struct Point {
    x: i32,
    y: i32,
}

impl Point {
    fn valid(self) -> bool {
        (0..=10_000).contains(&self.x) && (0..=10_000).contains(&self.y)
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
struct Brush {
    color: u32,
    thickness: i32,
    opacity: i32,
}

impl Brush {
    fn valid(self) -> bool {
        self.color <= 0xff_ffff
            && (1..=12).contains(&self.thickness)
            && (20..=100).contains(&self.opacity)
    }
}

#[repr(C)]
struct Payload {
    app: i32,
    seconds: i32,
    brush: Brush,
    eraser: bool,
    clear: bool,
    stroke: [u8; 64],
    stroke_len: usize,
    points: [Point; MAX_BATCH_POINTS],
    point_count: usize,
}

impl Default for Payload {
    fn default() -> Self {
        Self {
            app: 0,
            seconds: 0,
            brush: Brush::default(),
            eraser: false,
            clear: false,
            stroke: [0; 64],
            stroke_len: 0,
            points: [Point::default(); MAX_BATCH_POINTS],
            point_count: 0,
        }
    }
}

#[derive(Debug, PartialEq, Eq)]
enum DecodeError {
    Invalid = 400,
    Changed = 409,
    TooLarge = 413,
}

fn decode(body: &[u8], epoch: &str) -> Result<Payload, DecodeError> {
    use DecodeError::{Changed, Invalid, TooLarge};
    if body.len() > MAX_BODY_BYTES {
        return Err(TooLarge);
    }
    let json: Value = serde_json::from_slice(body).map_err(|_| Invalid)?;
    let object = json.as_object().ok_or(Invalid)?;
    if object
        .get("epoch")
        .map_or(Ok(""), |value| value.as_str().ok_or(Invalid))?
        != epoch
    {
        return Err(Changed);
    }
    if object
        .get("clear")
        .map_or(Ok(false), |value| value.as_bool().ok_or(Invalid))?
    {
        return Ok(Payload {
            clear: true,
            ..Payload::default()
        });
    }
    let integer = |key| -> Result<i32, DecodeError> {
        object
            .get(key)
            .and_then(Value::as_i64)
            .and_then(|n| i32::try_from(n).ok())
            .ok_or(Invalid)
    };
    if integer("protocol")? != 2 {
        return Err(Invalid);
    }
    let eraser = match object.get("tool").and_then(Value::as_str) {
        Some("pen") => false,
        Some("eraser") => true,
        _ => return Err(Invalid),
    };
    let brush = Brush {
        color: if eraser {
            0
        } else {
            u32::try_from(integer("color")?).map_err(|_| Invalid)?
        },
        thickness: if object.contains_key("size") {
            integer("size")?
        } else {
            4
        },
        opacity: integer("opacity")?,
    };
    let seconds = integer("seconds")?;
    let stroke = object
        .get("stroke")
        .and_then(Value::as_str)
        .ok_or(Invalid)?;
    let points = object
        .get("points")
        .and_then(Value::as_array)
        .ok_or(Invalid)?;
    if !brush.valid()
        || !(1..=60).contains(&seconds)
        || !(1..=64).contains(&stroke.len())
        || !(1..=MAX_BATCH_POINTS).contains(&points.len())
    {
        return Err(Invalid);
    }
    let mut payload = Payload {
        app: if object.contains_key("appid") {
            integer("appid")?
        } else {
            0
        },
        seconds,
        brush,
        eraser,
        stroke_len: stroke.len(),
        point_count: points.len(),
        ..Payload::default()
    };
    payload.stroke[..stroke.len()].copy_from_slice(stroke.as_bytes());
    for (out, point) in payload.points.iter_mut().zip(points) {
        let pair = point
            .as_array()
            .filter(|pair| pair.len() == 2)
            .ok_or(Invalid)?;
        let coord = |value: &Value| {
            value
                .as_i64()
                .and_then(|n| i32::try_from(n).ok())
                .ok_or(Invalid)
        };
        *out = Point {
            x: coord(&pair[0])?,
            y: coord(&pair[1])?,
        };
        if !out.valid() {
            return Err(Invalid);
        }
    }
    Ok(payload)
}

/// Native views are valid through the call. A successful decode fills the output.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_drawing_decode(body: Text, epoch: Text, output: *mut Payload) -> u16 {
    let (Ok(epoch), Some(output)) = (unsafe { epoch.read() }, unsafe { output.as_mut() }) else {
        return 400;
    };
    match decode(unsafe { body.bytes() }, epoch) {
        Ok(payload) => {
            *output = payload;
            200
        }
        Err(error) => error as u16,
    }
}

struct Stroke {
    owner: String,
    key: String,
    display: String,
    geometry: Geometry,
    brush: Brush,
    points: Vec<Point>,
    expires: u64,
}

#[repr(C)]
struct Batch {
    owner: Text,
    key: Text,
    display: Text,
    geometry: Geometry,
    brush: Brush,
    seconds: i32,
    eraser: bool,
    clear: bool,
    points: *const Point,
    count: usize,
}

#[derive(Default)]
struct Canvas {
    strokes: Vec<Stroke>,
    dirty: bool,
}

impl Canvas {
    fn retain(&mut self, keep: impl FnMut(&Stroke) -> bool) {
        let before = self.strokes.len();
        self.strokes.retain(keep);
        self.dirty |= before != self.strokes.len();
    }

    fn update(&mut self, command: &Batch, now: u64) -> bool {
        let Ok(owner) = (unsafe { command.owner.read() }) else {
            return false;
        };
        if !(1..=256).contains(&owner.len()) {
            return false;
        }
        if command.clear {
            if command.count != 0 {
                return false;
            }
            self.retain(|stroke| stroke.owner != owner);
            return true;
        }
        let (Ok(key), Ok(display)) = (unsafe { command.key.read() }, unsafe {
            command.display.read()
        }) else {
            return false;
        };
        if !(1..=64).contains(&key.len())
            || !(1..=256).contains(&display.len())
            || !command.geometry.valid()
            || !command.brush.valid()
            || !(1..=60).contains(&command.seconds)
            || !(1..=MAX_BATCH_POINTS).contains(&command.count)
            || command.points.is_null()
        {
            return false;
        }
        let points = unsafe { slice::from_raw_parts(command.points, command.count) };
        if !points.iter().all(|point| point.valid()) {
            return false;
        }
        self.retain(|stroke| {
            stroke.expires > now
                && (stroke.display != display || stroke.geometry == command.geometry)
        });
        if command.eraser {
            self.retain(|stroke| {
                stroke.owner != owner
                    || stroke.display != display
                    || !hits(
                        points,
                        command.brush,
                        &stroke.points,
                        stroke.brush,
                        stroke.geometry,
                    )
            });
            return true;
        }

        let expires = now.saturating_add(command.seconds as u64 * 1000);
        if let Some(stroke) = self.strokes.iter_mut().rev().find(|stroke| {
            stroke.owner == owner
                && stroke.key == key
                && stroke.display == display
                && stroke.brush == command.brush
                && stroke.points.len() + points.len() <= MAX_STROKE_POINTS
        }) {
            stroke.points.extend_from_slice(points);
            stroke.expires = expires;
        } else {
            if self.strokes.len() == MAX_STROKES {
                self.strokes.remove(0);
            }
            self.strokes.push(Stroke {
                owner: owner.to_owned(),
                key: key.to_owned(),
                display: display.to_owned(),
                geometry: command.geometry,
                brush: command.brush,
                points: points.to_vec(),
                expires,
            });
        }
        self.dirty = true;
        true
    }

    fn advance(&mut self, now: u64) -> (bool, u32) {
        self.retain(|stroke| stroke.expires > now);
        let mut next = None;
        let mut fading = false;
        for stroke in &self.strokes {
            let remaining = stroke.expires - now;
            let delay = if remaining > FADE_MS {
                remaining - FADE_MS
            } else {
                fading = true;
                remaining.min(FRAME_MS)
            };
            next = Some(next.map_or(delay, |current: u64| current.min(delay)));
        }
        let dirty = std::mem::take(&mut self.dirty);
        (dirty || fading, next.unwrap_or(0) as u32)
    }
}

fn hits(
    eraser: &[Point],
    eraser_brush: Brush,
    stroke: &[Point],
    brush: Brush,
    geometry: Geometry,
) -> bool {
    let pixel = |point: Point| {
        [
            f64::from(point.x) * f64::from(geometry.width - 1) / 10_000.0,
            f64::from(point.y) * f64::from(geometry.height - 1) / 10_000.0,
        ]
    };
    let radius = f64::from(eraser_brush.thickness + brush.thickness) / 2.0;
    let segments = |points: &[Point]| 0..points.len().saturating_sub(1).max(1);
    for e in segments(eraser) {
        let a = pixel(eraser[e]);
        let b = pixel(eraser[(e + 1).min(eraser.len() - 1)]);
        for i in segments(stroke) {
            let c = pixel(stroke[i]);
            let d = pixel(stroke[(i + 1).min(stroke.len() - 1)]);
            if (0..2).any(|axis| {
                a[axis].max(b[axis]) + radius < c[axis].min(d[axis])
                    || c[axis].max(d[axis]) + radius < a[axis].min(b[axis])
            }) {
                continue;
            }
            if crosses(a, b, c, d)
                || [(a, c, d), (b, c, d), (c, a, b), (d, a, b)]
                    .into_iter()
                    .any(|(p, start, end)| point_distance_squared(p, start, end) <= radius * radius)
            {
                return true;
            }
        }
    }
    false
}

fn crosses(a: [f64; 2], b: [f64; 2], c: [f64; 2], d: [f64; 2]) -> bool {
    let orientation = |[ax, ay]: [f64; 2], [bx, by]: [f64; 2], [px, py]: [f64; 2]| {
        (bx - ax) * (py - ay) - (by - ay) * (px - ax)
    };
    let opposite = |x: f64, y: f64| (x < 0.0 && y > 0.0) || (x > 0.0 && y < 0.0);
    opposite(orientation(a, b, c), orientation(a, b, d))
        && opposite(orientation(c, d, a), orientation(c, d, b))
}

fn point_distance_squared([px, py]: [f64; 2], [ax, ay]: [f64; 2], [bx, by]: [f64; 2]) -> f64 {
    let dx = bx - ax;
    let dy = by - ay;
    let length = dx * dx + dy * dy;
    let along = if length == 0.0 {
        0.0
    } else {
        (((px - ax) * dx + (py - ay) * dy) / length).clamp(0.0, 1.0)
    };
    (px - ax - along * dx).powi(2) + (py - ay - along * dy).powi(2)
}

#[derive(Clone, Copy)]
#[repr(C)]
struct Layer {
    display: Text,
    geometry: Geometry,
    color: u32,
    thickness: i32,
    alpha: u8,
    points: *const Point,
    count: usize,
}

type Visit = unsafe extern "C" fn(*mut c_void, *const Layer);

#[unsafe(no_mangle)]
extern "C" fn beam_drawing_create() -> *mut Canvas {
    Box::into_raw(Box::new(Canvas::default()))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_drawing_destroy(canvas: *mut Canvas) {
    if !canvas.is_null() {
        drop(unsafe { Box::from_raw(canvas) });
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn beam_drawing_apply(
    canvas: *mut Canvas,
    batch: *const Batch,
    now: u64,
) -> bool {
    unsafe { canvas.as_mut().zip(batch.as_ref()) }
        .is_some_and(|(canvas, batch)| canvas.update(batch, now))
}

/// Redraw snapshots borrow the canvas until the next apply, frame, or destroy.
/// The native renderer consumes the views on the same thread.
#[unsafe(no_mangle)]
unsafe extern "C" fn beam_drawing_frame(
    canvas: *mut Canvas,
    now: u64,
    redraw: *mut bool,
    visit: Visit,
    context: *mut c_void,
) -> u32 {
    let Some((canvas, redraw)) = (unsafe { canvas.as_mut().zip(redraw.as_mut()) }) else {
        return 0;
    };
    let (changed, delay) = canvas.advance(now);
    *redraw = changed;
    if changed {
        for stroke in &canvas.strokes {
            let fade = (stroke.expires - now).min(FADE_MS) as i32;
            let layer = Layer {
                display: Text::view(stroke.display.as_bytes()),
                geometry: stroke.geometry,
                color: stroke.brush.color,
                thickness: stroke.brush.thickness,
                alpha: (stroke.brush.opacity * 255 * fade / 50_000) as u8,
                points: stroke.points.as_ptr(),
                count: stroke.points.len(),
            };
            unsafe { visit(context, &layer) };
        }
    }
    delay
}

#[cfg(test)]
mod tests {
    use super::*;

    fn point(x: i32, y: i32) -> Point {
        Point { x, y }
    }

    fn brush() -> Brush {
        Brush {
            color: 0xffca28,
            thickness: 2,
            opacity: 60,
        }
    }

    fn batch(owner: &str, display: &str, points: &[Point]) -> Batch {
        Batch {
            owner: Text::view(owner.as_bytes()),
            key: Text::view(b"1"),
            display: Text::view(display.as_bytes()),
            geometry: Geometry {
                x: -1920,
                y: 0,
                width: 1920,
                height: 1080,
            },
            brush: brush(),
            seconds: 1,
            eraser: false,
            clear: false,
            points: points.as_ptr(),
            count: points.len(),
        }
    }

    #[test]
    fn accepts_one_second_from_the_client_and_rejects_bad_payloads() {
        let body = br#"{"epoch":"session","appid":9,"protocol":2,"stroke":"1","tool":"pen","color":16763432,"size":2,"opacity":60,"seconds":1,"points":[[0,10000]]}"#;
        let payload = decode(body, "session").unwrap();
        assert_eq!(
            (payload.app, payload.seconds, payload.point_count),
            (9, 1, 1)
        );
        assert_eq!(payload.points[0], point(0, 10_000));
        assert_eq!(payload.brush.thickness, 2);
        assert!(matches!(
            decode(body, "reconnected"),
            Err(DecodeError::Changed)
        ));
        assert!(matches!(
            decode(&[0; MAX_BODY_BYTES + 1], "session"),
            Err(DecodeError::TooLarge)
        ));
        for (old, new) in [
            ("\"seconds\":1", "\"seconds\":0"),
            ("\"seconds\":1", "\"seconds\":61"),
            ("\"seconds\":1", "\"seconds\":1.5"),
            ("10000", "10001"),
            ("\"tool\":\"pen\"", "\"tool\":\"other\""),
        ] {
            let invalid = str::from_utf8(body).unwrap().replace(old, new);
            assert!(matches!(
                decode(invalid.as_bytes(), "session"),
                Err(DecodeError::Invalid)
            ));
        }
    }

    #[test]
    fn one_second_expires_after_the_latest_batch_and_stops_the_timer() {
        let mut canvas = Canvas::default();
        let line = [point(1, 2), point(3, 5)];
        assert!(canvas.update(&batch("owner", "display", &line), 0));
        assert_eq!(canvas.advance(0), (true, 500));
        assert_eq!(canvas.advance(20), (false, 480));
        assert!(canvas.update(&batch("owner", "display", &[point(4, 6)]), 350));
        assert_eq!(canvas.strokes.len(), 1);
        assert_eq!(canvas.strokes[0].points.len(), 3);
        assert_eq!(canvas.advance(850), (true, 50));
        assert_eq!(canvas.advance(1349), (true, 1));
        assert_eq!(canvas.advance(1350), (true, 0));
        assert_eq!(canvas.advance(1351), (false, 0));
    }

    #[test]
    fn limits_clear_and_eraser_to_the_authenticated_owner_and_selected_display() {
        let mut canvas = Canvas::default();
        let stroke = [point(1000, 1000), point(9000, 9000)];
        for (owner, display) in [("first", "a"), ("first", "b"), ("second", "a")] {
            assert!(canvas.update(&batch(owner, display, &stroke), 0));
        }
        let eraser = [point(5000, 5000)];
        let mut command = batch("first", "a", &eraser);
        command.eraser = true;
        assert!(canvas.update(&command, 50));
        assert_eq!(canvas.strokes.len(), 2);
        let mut clear = batch("first", "", &[]);
        clear.clear = true;
        assert!(canvas.update(&clear, 100));
        assert_eq!(canvas.strokes.len(), 1);
        assert_eq!(canvas.strokes[0].owner, "second");
    }

    #[test]
    fn replacement_geometry_discards_old_coordinates_only_on_that_display() {
        let mut canvas = Canvas::default();
        let points = [point(20, 40)];
        assert!(canvas.update(&batch("first", "a", &points), 0));
        assert!(canvas.update(&batch("second", "a", &points), 0));
        assert!(canvas.update(&batch("first", "b", &points), 0));
        let mut resized = batch("first", "a", &points);
        resized.geometry.x = 0;
        assert!(canvas.update(&resized, 50));
        assert_eq!(canvas.strokes.len(), 2);
        assert!(
            canvas
                .strokes
                .iter()
                .all(|stroke| stroke.display == "b" || stroke.geometry.x == 0)
        );
    }
}
