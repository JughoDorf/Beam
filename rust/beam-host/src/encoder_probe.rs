use std::ffi::c_void;

#[repr(C)]
#[derive(Clone, Copy)]
pub struct CodecModes {
    hevc: i32,
    av1: i32,
}

impl CodecModes {
    fn satisfies(self, requested: Self) -> bool {
        self.hevc >= requested.hevc && self.av1 >= requested.av1
    }

    fn negotiate(self, requested: Self) -> Self {
        fn mode(available: i32, requested: i32) -> i32 {
            if requested == 0 {
                available
            } else {
                available.min(requested)
            }
        }
        Self {
            hevc: mode(self.hevc, requested.hevc),
            av1: mode(self.av1, requested.av1),
        }
    }
}

#[repr(C)]
pub struct ProbeResult {
    modes: CodecModes,
    available: bool,
}

#[repr(C)]
pub struct Selection {
    index: usize,
    modes: CodecModes,
}

fn select_encoder(
    count: usize,
    configured: usize,
    modes: CodecModes,
    mut probe: impl FnMut(usize) -> Option<CodecModes>,
) -> Selection {
    if configured < count {
        if let Some(support) = probe(configured) {
            return Selection {
                index: configured,
                modes: support.negotiate(modes),
            };
        }
    }

    let mut fallback = None;
    for index in 0..count {
        if index == configured {
            continue;
        }
        let Some(support) = probe(index) else {
            continue;
        };
        let selection = Selection {
            index,
            modes: support.negotiate(modes),
        };
        if support.satisfies(modes) {
            return selection;
        }
        // Keep the first working encoder for fallback without probing it again.
        fallback.get_or_insert(selection);
    }
    fallback.unwrap_or(Selection {
        index: count,
        modes,
    })
}

/// # Safety
/// The callback and its context live for this call. The callback must be
/// synchronous and may not unwind into Rust. Each index is in 0..count.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn beam_encoder_select(
    count: usize,
    configured: usize,
    previous: usize,
    modes: CodecModes,
    context: *mut c_void,
    probe: unsafe extern "C" fn(*mut c_void, usize, bool) -> ProbeResult,
) -> Selection {
    select_encoder(count, configured, modes, |index| {
        let expect_failure = previous < count && previous != index;
        let result = unsafe { probe(context, index, expect_failure) };
        result.available.then_some(result.modes)
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn beam_encoder_reuse_probe(
    boot_settled: bool,
    displays_known: bool,
    graphics_changed: bool,
    environment_matches: bool,
    always_reprobe: bool,
    configured_selected: bool,
) -> bool {
    boot_settled
        && displays_known
        && !graphics_changed
        && environment_matches
        && (!always_reprobe || configured_selected)
}

#[cfg(test)]
mod tests {
    use super::*;

    const H264: CodecModes = CodecModes { hevc: 1, av1: 1 };
    const HEVC: CodecModes = CodecModes { hevc: 2, av1: 1 };
    const HDR: CodecModes = CodecModes { hevc: 3, av1: 1 };

    #[test]
    fn explicitly_selected_encoder_takes_precedence_over_codec_preference() {
        let result = select_encoder(3, 2, HDR, |index| {
            assert_eq!(index, 2);
            Some(H264)
        });
        assert_eq!(result.index, 2);
        assert_eq!(result.modes.hevc, 1);
    }

    #[test]
    fn probes_each_encoder_once_and_keeps_first_supported_fallback() {
        let mut order = Vec::new();
        let result = select_encoder(4, 2, HDR, |index| {
            order.push(index);
            [Some(H264), Some(HEVC), None, None][index]
        });
        assert_eq!(order, [2, 0, 1, 3]);
        assert_eq!(result.index, 0);
        assert_eq!(result.modes.hevc, 1);
    }

    #[test]
    fn automatic_selection_prefers_an_encoder_that_meets_codec_requirements() {
        let result = select_encoder(3, 3, HDR, |index| [None, Some(HEVC), Some(HDR)][index]);
        assert_eq!(result.index, 2);
        assert_eq!(result.modes.hevc, 3);

        let result = select_encoder(2, 2, HEVC, |_| None);
        assert_eq!(result.index, 2);
        assert_eq!(result.modes.hevc, 2);
    }

    #[test]
    fn cached_software_probe_requires_an_explicit_selection_and_stable_display() {
        assert!(!beam_encoder_reuse_probe(
            true, true, false, true, true, false
        ));
        assert!(beam_encoder_reuse_probe(
            true, true, false, true, true, true
        ));
        assert!(beam_encoder_reuse_probe(
            true, true, false, true, false, false
        ));
        assert!(!beam_encoder_reuse_probe(
            false, true, false, true, true, true
        ));
        assert!(!beam_encoder_reuse_probe(
            true, false, false, true, true, true
        ));
        assert!(!beam_encoder_reuse_probe(
            true, true, true, true, true, true
        ));
        assert!(!beam_encoder_reuse_probe(
            true, true, false, false, true, true
        ));
    }
}
