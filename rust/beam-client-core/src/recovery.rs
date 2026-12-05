use std::collections::VecDeque;

pub const REFERENCE_CAPACITY: usize = 20;

pub enum Reference {
    Ack(u32),
    Lost(u32, u32),
}

#[derive(Default)]
pub struct References {
    pub acks: [u32; REFERENCE_CAPACITY],
    pub count: usize,
    pub range: Option<(u32, u32)>,
}

pub enum Recovery {
    None,
    Key,
    References(References),
}

#[derive(Default)]
pub struct Requests {
    key: bool,
    references: VecDeque<Reference>,
}

impl Requests {
    pub const fn new() -> Self {
        Self {
            key: false,
            references: VecDeque::new(),
        }
    }

    pub fn reserve(&mut self) {
        self.references.reserve(REFERENCE_CAPACITY);
    }

    pub fn clear(&mut self) {
        self.references.clear();
        self.key = false;
    }

    pub fn request_key(&mut self) {
        self.references.clear();
        self.key = true;
    }

    pub fn push_ref(&mut self, message: Reference) {
        if self.key {
            return;
        }
        if self.references.len() == REFERENCE_CAPACITY {
            self.request_key();
        } else {
            self.references.push_back(message);
        }
    }

    pub fn take(&mut self) -> Recovery {
        if std::mem::take(&mut self.key) {
            return Recovery::Key;
        }
        if self.references.is_empty() {
            return Recovery::None;
        }
        let mut batch = References::default();
        while let Some(reference) = self.references.pop_front() {
            match reference {
                Reference::Ack(frame) => {
                    batch.acks[batch.count] = frame;
                    batch.count += 1;
                }
                Reference::Lost(first, last) => {
                    let (first, last) = batch.range.map_or((first, last), |(start, end)| {
                        (start.min(first), end.max(last))
                    });
                    // A wrapped range is ambiguous on the old wire. Recover
                    // with an IDR instead of invalidating most of the stream.
                    if last < first || last - first > i32::MAX as u32 {
                        self.references.clear();
                        return Recovery::Key;
                    }
                    batch.range = Some((first, last));
                }
            }
        }
        Recovery::References(batch)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn excessive_reference_loss_coalesces_to_one_idr_request() {
        let mut requests = Requests::new();
        for index in 0..=REFERENCE_CAPACITY {
            requests.push_ref(Reference::Ack(index as u32));
        }
        assert!(matches!(requests.take(), Recovery::Key));
        assert!(matches!(requests.take(), Recovery::None));
    }
}
