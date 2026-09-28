#include "sdl.h"

#include <Limelight.h>

#include <cmath>

// Beam: the jitter buffer lets the queue grow this far above its target (a burst after a
// stall) before it drops new audio, so latency stays bounded
#define BEAM_JITTER_MAX_EXTRA_MS 100

// Beam: a frame whose peak is below this (-40 dBFS) is removed without an audible click
#define BEAM_JITTER_QUIET_PEAK 0.01f

// Beam: the cushion grows by a step after an underrun that a bigger cushion would have
// prevented (a late packet, not an outage), up to the maximum; after a calm period without
// underruns it shrinks back a step at a time
#define BEAM_JITTER_STEP_MS 20
#define BEAM_JITTER_MAX_TARGET_MS 120
#define BEAM_JITTER_CALM_MS 30000

SdlAudioRenderer::SdlAudioRenderer()
    : m_AudioDevice(0),
      m_AudioBuffer(nullptr),
      m_FrameSize(0),
      m_FrameDurationMs(0),
      m_BytesPerMs(0),
      m_JitterTargetMs(0),
      m_JitterBaseMs(0),
      m_JitterLastSubmit(0),
      m_JitterLastChange(0),
      m_JitterStarted(false),
      m_JitterWindowStart(0),
      m_JitterWindowMinMs(UINT32_MAX),
      m_JitterTrimFrames(0),
      m_JitterLoudSinceTrim(0),
      m_JitterLastReport(0),
      m_JitterUnderruns(0),
      m_JitterTrimmed(0),
      m_JitterDropped(0),
      m_SilenceBuffer(nullptr),
      m_SilenceSize(0)
{
    SDL_assert(!SDL_WasInit(SDL_INIT_AUDIO));

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s",
                     SDL_GetError());
        SDL_assert(SDL_WasInit(SDL_INIT_AUDIO));
    }
}

bool SdlAudioRenderer::prepareForPlayback(const OPUS_MULTISTREAM_CONFIGURATION* opusConfig)
{
    SDL_AudioSpec want, have;

    SDL_zero(want);
    want.freq = opusConfig->sampleRate;
    want.format = AUDIO_F32SYS;
    want.channels = opusConfig->channelCount;

    // On PulseAudio systems, setting a value too small can cause underruns for other
    // applications sharing this output device. We impose a floor of 480 samples (10 ms)
    // to mitigate this issue. Otherwise, we will buffer up to 3 frames of audio which
    // is 15 ms at regular 5 ms frames and 30 ms at 10 ms frames for slow connections.
    // The buffering helps avoid audio underruns due to network jitter.
    want.samples = SDL_max(480, opusConfig->samplesPerFrame * 3);

    m_FrameDurationMs = opusConfig->samplesPerFrame / (opusConfig->sampleRate / 1000);
    m_FrameSize = opusConfig->samplesPerFrame *
                  opusConfig->channelCount *
                  getAudioBufferSampleSize();
    m_BytesPerMs = (opusConfig->sampleRate / 1000) *
                   opusConfig->channelCount *
                   getAudioBufferSampleSize();

    m_AudioDevice = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (m_AudioDevice == 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to open audio device: %s",
                     SDL_GetError());
        return false;
    }

    m_AudioBuffer = SDL_malloc(m_FrameSize);
    if (m_AudioBuffer == nullptr) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to allocate audio buffer");
        return false;
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Desired audio buffer: %u samples (%u bytes)",
                want.samples,
                want.samples * want.channels * getAudioBufferSampleSize());

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Obtained audio buffer: %u samples (%u bytes)",
                have.samples,
                have.size);

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "SDL audio driver: %s",
                SDL_GetCurrentAudioDriver());

    // Start playback
    SDL_PauseAudioDevice(m_AudioDevice, 0);

    return true;
}

SdlAudioRenderer::~SdlAudioRenderer()
{
    if (m_AudioDevice != 0) {
        // Stop playback
        SDL_PauseAudioDevice(m_AudioDevice, 1);
        SDL_CloseAudioDevice(m_AudioDevice);
    }

    if (m_AudioBuffer != nullptr) {
        SDL_free(m_AudioBuffer);
    }

    if (m_SilenceBuffer != nullptr) {
        SDL_free(m_SilenceBuffer);
    }

    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    SDL_assert(!SDL_WasInit(SDL_INIT_AUDIO));
}

void* SdlAudioRenderer::getAudioBuffer(int*)
{
    return m_AudioBuffer;
}

bool SdlAudioRenderer::submitAudio(int bytesWritten)
{
    if (bytesWritten == 0) {
        // Nothing to do
        return true;
    }

    if (m_JitterTargetMs > 0) {
        return beamSubmitWithJitterBuffer(bytesWritten);
    }

    // Don't queue if there's already more than 30 ms of audio data waiting
    // in Moonlight's audio queue.
    if (LiGetPendingAudioDuration() > 30) {
        return true;
    }

    // Provide backpressure on the queue to ensure too many frames don't build up
    // in SDL's audio queue, but don't wait forever to avoid a deadlock if the
    // audio device fails.
    for (int i = 0; i < 100; i++) {
        // Our device may enter a permanent error status upon removal, so we need
        // to recreate the audio device to pick up the new default audio device.
        if (SDL_GetAudioDeviceStatus(m_AudioDevice) == SDL_AUDIO_STOPPED) {
            return false;
        }

        // Only queue more samples where there is 50 ms or less in SDL's queue
        if (SDL_GetQueuedAudioSize(m_AudioDevice) / m_FrameSize * m_FrameDurationMs <= 50) {
            break;
        }

        SDL_Delay(1);
    }

    if (SDL_QueueAudio(m_AudioDevice, m_AudioBuffer, bytesWritten) < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to queue audio sample: %s",
                     SDL_GetError());
    }

    return true;
}

IAudioRenderer::AudioFormat SdlAudioRenderer::getAudioBufferFormat()
{
    return AudioFormat::Float32NE;
}

void SdlAudioRenderer::beamSetJitterBuffer(int targetMs)
{
    SDL_assert(m_BytesPerMs != 0);

    m_JitterTargetMs = SDL_max(targetMs, 0);
    m_JitterBaseMs = m_JitterTargetMs;
    if (m_JitterTargetMs == 0) {
        return;
    }

    // Room for the largest cushion the target can grow to
    m_SilenceSize = SDL_max(m_JitterTargetMs, BEAM_JITTER_MAX_TARGET_MS) * m_BytesPerMs;
    m_SilenceBuffer = SDL_calloc(1, m_SilenceSize);
    if (m_SilenceBuffer == nullptr) {
        m_SilenceSize = 0;
    }
    m_JitterLastReport = SDL_GetTicks();
    m_JitterLastChange = m_JitterLastReport;

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Audio jitter buffer: %d ms (adapts up to %d ms)",
                m_JitterTargetMs,
                SDL_max(m_JitterTargetMs, BEAM_JITTER_MAX_TARGET_MS));
}

// Beam: the right cushion depends on the network, so it follows the underruns:
// - an underrun after a gap the maximum cushion could have covered: the packets come later
//   than the cushion allows, grow it a step;
// - an underrun after a longer gap is an outage, no cushion helps: leave it;
// - no underrun for BEAM_JITTER_CALM_MS: shrink a step towards the base (the trimming then
//   brings the latency down).
void SdlAudioRenderer::beamAdaptJitterTarget(Uint32 now, Uint32 gapMs, bool underrun)
{
    if (underrun) {
        if (gapMs <= BEAM_JITTER_MAX_TARGET_MS + m_FrameDurationMs && m_JitterTargetMs < BEAM_JITTER_MAX_TARGET_MS) {
            m_JitterTargetMs = SDL_min(m_JitterTargetMs + BEAM_JITTER_STEP_MS, BEAM_JITTER_MAX_TARGET_MS);
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Audio jitter buffer: %d ms (audio came %u ms apart)",
                        m_JitterTargetMs,
                        gapMs);
        }
        m_JitterLastChange = now;
    }
    else if (m_JitterTargetMs > m_JitterBaseMs && SDL_TICKS_PASSED(now, m_JitterLastChange + BEAM_JITTER_CALM_MS)) {
        m_JitterTargetMs = SDL_max(m_JitterTargetMs - BEAM_JITTER_STEP_MS / 2, m_JitterBaseMs);
        m_JitterLastChange = now;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Audio jitter buffer: %d ms (network calm)",
                    m_JitterTargetMs);
    }
}

// Beam: over a VPN audio packets come late, then several at once. Instead of queueing
// as little as possible (and dropping whole bursts), keep a cushion of m_JitterTargetMs:
// - the device ran dry: start again with the full cushion (silence), so the next late
//   packets find audio queued instead of running dry again;
// - the queue never went below the cushion for a second: that part was not needed;
//   remove it a frame at a time, quiet frames first, so latency comes back down;
// - a burst after a long stall: drop what goes past the cushion + 100 ms.
// Called from the audio receive thread, so it never waits.
bool SdlAudioRenderer::beamSubmitWithJitterBuffer(int bytesWritten)
{
    // Our device may enter a permanent error status upon removal, so we need
    // to recreate the audio device to pick up the new default audio device.
    if (SDL_GetAudioDeviceStatus(m_AudioDevice) == SDL_AUDIO_STOPPED) {
        return false;
    }

    const Uint32 now = SDL_GetTicks();
    const Uint32 queuedMs = SDL_GetQueuedAudioSize(m_AudioDevice) / m_BytesPerMs;
    const Uint32 gapMs = m_JitterLastSubmit != 0 ? now - m_JitterLastSubmit : 0;
    m_JitterLastSubmit = now;

    if (m_JitterStarted) {
        beamAdaptJitterTarget(now, gapMs, queuedMs == 0);
    }

    if (queuedMs == 0) {
        if (m_JitterStarted) {
            m_JitterUnderruns++;
        }
        m_JitterStarted = true;

        const int padMs = m_JitterTargetMs - (int)m_FrameDurationMs;
        if (padMs > 0 && m_SilenceBuffer != nullptr) {
            SDL_QueueAudio(m_AudioDevice, m_SilenceBuffer, SDL_min((Uint32)padMs * m_BytesPerMs, m_SilenceSize));
        }

        m_JitterWindowStart = now;
        m_JitterWindowMinMs = UINT32_MAX;
        m_JitterTrimFrames = 0;
        m_JitterLoudSinceTrim = 0;
    }
    else {
        m_JitterWindowMinMs = SDL_min(m_JitterWindowMinMs, queuedMs);
        if (SDL_TICKS_PASSED(now, m_JitterWindowStart + 1000)) {
            const Uint32 keepMs = (Uint32)m_JitterTargetMs + m_FrameDurationMs;
            m_JitterTrimFrames = m_JitterWindowMinMs > keepMs ?
                                     (int)((m_JitterWindowMinMs - (Uint32)m_JitterTargetMs) / m_FrameDurationMs) : 0;
            m_JitterWindowStart = now;
            m_JitterWindowMinMs = UINT32_MAX;
        }

        if (queuedMs > (Uint32)m_JitterTargetMs + BEAM_JITTER_MAX_EXTRA_MS) {
            m_JitterDropped++;
            beamReportJitterBuffer(now, queuedMs);
            return true;
        }

        if (m_JitterTrimFrames > 0) {
            // Loud frames go at most one in four, so the music only skips briefly
            if (beamFrameIsQuiet(bytesWritten) || m_JitterLoudSinceTrim >= 3) {
                m_JitterTrimFrames--;
                m_JitterTrimmed++;
                m_JitterLoudSinceTrim = 0;
                beamReportJitterBuffer(now, queuedMs);
                return true;
            }
            m_JitterLoudSinceTrim++;
        }
    }

    if (SDL_QueueAudio(m_AudioDevice, m_AudioBuffer, bytesWritten) < 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to queue audio sample: %s",
                     SDL_GetError());
    }

    beamReportJitterBuffer(now, queuedMs);
    return true;
}

bool SdlAudioRenderer::beamFrameIsQuiet(int bytesWritten)
{
    const float* samples = (const float*)m_AudioBuffer;
    const int count = bytesWritten / (int)sizeof(float);
    for (int i = 0; i < count; i++) {
        if (std::fabs(samples[i]) >= BEAM_JITTER_QUIET_PEAK) {
            return false;
        }
    }
    return true;
}

void SdlAudioRenderer::beamReportJitterBuffer(Uint32 now, Uint32 queuedMs)
{
    // Every 10 seconds, when something happened
    if (!SDL_TICKS_PASSED(now, m_JitterLastReport + 10000)) {
        return;
    }
    if (m_JitterUnderruns > 0 || m_JitterTrimmed > 0 || m_JitterDropped > 0) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Audio jitter buffer: %d underruns, %d frames trimmed, %d frames dropped in %u s, %u ms queued, target %d ms",
                    m_JitterUnderruns,
                    m_JitterTrimmed,
                    m_JitterDropped,
                    (now - m_JitterLastReport) / 1000,
                    queuedMs,
                    m_JitterTargetMs);
    }
    m_JitterUnderruns = 0;
    m_JitterTrimmed = 0;
    m_JitterDropped = 0;
    m_JitterLastReport = now;
}
