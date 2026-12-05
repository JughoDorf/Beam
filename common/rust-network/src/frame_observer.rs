#[repr(C)]
#[derive(Default)]
pub(crate) struct FrameObserver {
    stream: u32,
    last_frame: u32,
    have_frame: u32,
    complete_frame: u32,
}

#[repr(C)]
#[derive(Default)]
pub(crate) struct FrameDelta {
    pub(crate) new_frame: u32,
    pub(crate) received: u32,
    pub(crate) lost: u32,
}

impl FrameObserver {
    pub(crate) fn observe(&mut self, stream: u32, frame_index: u32, complete: bool) -> FrameDelta {
        if self.stream != stream {
            self.stream = stream;
            self.have_frame = 0;
        }
        let same_frame = self.have_frame != 0 && frame_index == self.last_frame;
        if complete {
            if same_frame {
                self.complete_frame = 1;
            }
            return FrameDelta::default();
        }
        if same_frame {
            return FrameDelta::default();
        }

        let delta = frame_index.wrapping_sub(self.last_frame);
        let mut result = FrameDelta {
            new_frame: 1,
            ..FrameDelta::default()
        };
        if self.have_frame != 0 && delta <= 100_000 {
            result.received = self.complete_frame;
            result.lost = delta - result.received;
        }
        self.last_frame = frame_index;
        self.have_frame = 1;
        self.complete_frame = 0;
        result
    }
}
