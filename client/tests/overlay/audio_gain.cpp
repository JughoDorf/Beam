#include "../../app/streaming/audio/beamaudiogain.h"
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>

int main()
{
    for (int channels : {1, 2, 6, 8}) {
        std::array<float, 8*240> buffer;
        buffer.fill(.8f);
        float gain = 1;
        BeamAudioGain::apply(buffer.data(), 240, channels, gain, 100);
        for (float sample : buffer) assert(sample == .8f);
        BeamAudioGain::apply(buffer.data(), 240, channels, gain, 50);
        assert(gain == .5f && std::abs(buffer[239*channels]-.4f) < .00001f);
        for (int f = 0; f < 240; ++f) {
            assert(buffer[f*channels] >= .4f && buffer[f*channels] < .8f);
            for (int c = 1; c < channels; ++c) assert(buffer[f*channels] == buffer[f*channels+c]);
        }
        std::array<std::int16_t, 8*240> pcm;
        pcm.fill(-32768); gain = 1;
        BeamAudioGain::apply(pcm.data(), 240, channels, gain, 100);
        for (auto sample : pcm) assert(sample == -32768);
        BeamAudioGain::apply(pcm.data(), 240, channels, gain, 0);
        assert(gain == 0 && pcm[239*channels] == 0 && pcm[0] < 0);
        pcm.fill(32767);
        BeamAudioGain::apply(pcm.data(), 240, channels, gain, 50);
        assert(gain == .5f && pcm[239*channels] == 16384);
    }
    std::puts("PASS: session PCM gain, float/int16, 1/2/6/8 channels, unity bit-exact, bounded smooth ramps");
}
