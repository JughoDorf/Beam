use std::{
    collections::HashMap,
    sync::mpsc::{self, SyncSender},
    thread,
    time::{Duration, Instant},
};

use slint::{Image, Rgba8Pixel, SharedPixelBuffer, SharedString, Weak};

use super::{BeamDesktop, STATE, connection_runtime, update_model};
use crate::{VerifiedHost, launcher::monitor::Thumbnail};

const REFRESH_INTERVAL: Duration = Duration::from_secs(18);
const PENDING_PREVIEWS: usize = 6;
const REQUEST_TIMEOUT: Duration = Duration::from_secs(4);

struct Request {
    id: SharedString,
    ticket: u64,
    host: VerifiedHost,
}

#[derive(Default)]
struct Entry {
    image: Image,
    last_request: Option<Instant>,
    ticket: u64,
}

#[derive(Default)]
pub(super) struct Previews {
    rows: HashMap<SharedString, Entry>,
    next_ticket: u64,
    worker: Option<SyncSender<Request>>,
}

impl Previews {
    pub fn image(&self, id: &SharedString) -> Image {
        self.rows
            .get(id)
            .map(|row| row.image.clone())
            .unwrap_or_default()
    }

    pub fn clear(&mut self, id: &SharedString) {
        self.rows.remove(id);
    }

    pub fn refresh(&mut self, id: Option<&SharedString>) {
        for (host, entry) in &mut self.rows {
            if id.is_none_or(|id| id == host) {
                entry.last_request = None;
                entry.ticket = 0;
            }
        }
    }

    pub fn schedule(&mut self, window: Weak<BeamDesktop>, id: SharedString, host: VerifiedHost) {
        if host.info.preview_supported != Some(1) || host.info.active_sessions != Some(0) {
            return;
        }
        let entry = self.rows.entry(id.clone()).or_default();
        if entry
            .last_request
            .is_some_and(|last| last.elapsed() < REFRESH_INTERVAL)
        {
            return;
        }
        if self.worker.is_none() {
            self.worker = start_worker(window);
        }
        let Some(worker) = &self.worker else { return };
        self.next_ticket = self.next_ticket.wrapping_add(1).max(1);
        let ticket = self.next_ticket;
        match worker.try_send(Request { id, ticket, host }) {
            Ok(()) => {
                entry.ticket = ticket;
                entry.last_request = Some(Instant::now());
            }
            Err(mpsc::TrySendError::Disconnected(_)) => self.worker = None,
            Err(mpsc::TrySendError::Full(_)) => {}
        }
    }
}

fn start_worker(window: Weak<BeamDesktop>) -> Option<SyncSender<Request>> {
    let runtime = connection_runtime().ok()?;
    let (sender, receiver) = mpsc::sync_channel::<Request>(PENDING_PREVIEWS);
    thread::Builder::new()
        .name("Beam computer previews".to_owned())
        .spawn(move || {
            for Request { id, ticket, host } in receiver {
                let buffer = runtime
                    .block_on(async { tokio::time::timeout(REQUEST_TIMEOUT, fetch(&host)).await })
                    .ok()
                    .flatten();
                let Some(buffer) = buffer else { continue };
                if window
                    .upgrade_in_event_loop(move |window| {
                        let updated = STATE.with_borrow_mut(|state| {
                            let Some(entry) = state.previews.rows.get_mut(&id) else {
                                return false;
                            };
                            if ticket != entry.ticket {
                                return false;
                            }
                            entry.image = Image::from_rgba8(buffer);
                            true
                        });
                        if updated {
                            update_model(&window);
                        }
                    })
                    .is_err()
                {
                    break;
                }
            }
        })
        .ok()?;
    Some(sender)
}

async fn fetch(host: &VerifiedHost) -> Option<SharedPixelBuffer<Rgba8Pixel>> {
    let apps = host.apps().await.ok()?;
    let displays = apps.iter().filter(|app| app.is_physical_display());
    let app = displays
        .clone()
        .find(|app| app.primary == 1)
        .or_else(|| displays.clone().next())?;
    let jpeg = host.preview(app.id).await.ok()?;
    let (width, height, rgba) = Thumbnail::decode(&jpeg)?.rgba();
    Some(SharedPixelBuffer::clone_from_slice(&rgba, width, height))
}
