#pragma once

#include "renderer.h"
#include "SDL_compat.h"

class SdlAudioRenderer : public IAudioRenderer
{
public:
    SdlAudioRenderer();

    virtual ~SdlAudioRenderer();

    virtual bool prepareForPlayback(const OPUS_MULTISTREAM_CONFIGURATION* opusConfig);

    virtual void* getAudioBuffer(int* size);

    virtual bool submitAudio(int bytesWritten);

    virtual AudioFormat getAudioBufferFormat();

    virtual void beamSetJitterBuffer(int targetMs);

private:
    bool beamSubmitWithJitterBuffer(int bytesWritten);
    bool beamFrameIsQuiet(int bytesWritten);
    void beamReportJitterBuffer(Uint32 now, Uint32 queuedMs);
    void beamAdaptJitterTarget(Uint32 now, Uint32 gapMs, bool underrun);

    SDL_AudioDeviceID m_AudioDevice;
    void* m_AudioBuffer;
    Uint32 m_FrameSize;
    Uint32 m_FrameDurationMs;
    Uint32 m_BytesPerMs;

    // Beam: jitter buffer of the unstable network profile (off while the target is 0)
    int m_JitterTargetMs;          // current cushion, from m_JitterBaseMs up to BEAM_JITTER_MAX_TARGET_MS
    int m_JitterBaseMs;            // the cushion asked for; the target comes back to it
    Uint32 m_JitterLastSubmit;     // when the previous audio frame came
    Uint32 m_JitterLastChange;     // when the target last grew or an underrun happened
    bool m_JitterStarted;          // playback has begun
    Uint32 m_JitterWindowStart;    // start of the current one-second window
    Uint32 m_JitterWindowMinMs;    // lowest queue level in this window
    int m_JitterTrimFrames;        // frames still to remove to come back to the target
    int m_JitterLoudSinceTrim;     // loud frames kept since the last removal
    Uint32 m_JitterLastReport;
    int m_JitterUnderruns;         // counters since the last report
    int m_JitterTrimmed;
    int m_JitterDropped;
    void* m_SilenceBuffer;
    Uint32 m_SilenceSize;
};
