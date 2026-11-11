#pragma once

#include <cstdint>

#ifdef BEAM_RUST_NETWORK
#include "beam_netcore.h"
#endif

class CppBeamFrameObserver {
public:
    struct Delta {
        bool new_frame = false;
        uint32_t received = 0;
        uint32_t lost = 0;
    };

    Delta observe(uint32_t stream, uint32_t frame, bool complete) {
        if (stream_ != stream) {
            stream_ = stream;
            haveFrame_ = false;
        }
        if (complete) {
            if (haveFrame_ && frame == lastFrame_) completeFrame_ = true;
            return {};
        }
        if (haveFrame_ && frame == lastFrame_) return {}; // Another FEC block.

        Delta result {true, 0, 0};
        const uint32_t delta = frame - lastFrame_;
        if (haveFrame_ && delta <= 100000) {
            result.received = completeFrame_ ? 1 : 0;
            result.lost = delta - result.received;
        }
        lastFrame_ = frame;
        haveFrame_ = true;
        completeFrame_ = false;
        return result;
    }

private:
    uint32_t stream_ = 0, lastFrame_ = 0;
    bool haveFrame_ = false, completeFrame_ = false;
};

#ifdef BEAM_RUST_NETWORK
class RustBeamFrameObserver {
public:
    BeamNetFrameDelta observe(uint32_t stream, uint32_t frame, bool complete) {
        return beam_net_observe_frame(&observer_, stream, frame, complete);
    }

private:
    BeamNetFrameObserver observer_ {};
};

using BeamFrameObserver = RustBeamFrameObserver;
#else
using BeamFrameObserver = CppBeamFrameObserver;
#endif
