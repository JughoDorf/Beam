#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <type_traits>

namespace BeamAudioGain {
// Ramp across the decoded block without a new queue/allocation. At 100%, the
// original PCM is left byte-for-byte unchanged. Only the playback thread calls this.
template<class Sample>
inline void apply(Sample* samples, int frames, int channels, float& current, int percent)
{
    if (!samples || frames <= 0 || channels <= 0) return;
    const float target = std::clamp(percent, 0, 100)/100.0f;
    if (current == 1.0f && target == 1.0f) return;
    const float start = current;
    for (int frame = 0; frame < frames; ++frame) {
        const float gain = start+(target-start)*float(frame+1)/frames;
        for (int channel = 0; channel < channels; ++channel) {
            auto& sample = samples[std::size_t(frame)*channels+channel];
            if constexpr (std::is_integral_v<Sample>) sample = Sample(std::lround(sample*gain));
            else sample *= gain;
        }
    }
    current = target;
}
}
