#include "session.h"
#include "beamdecodercachestore.h"
#include "beamcompactlayout.h"
#include "settings/streamingpreferences.h"
#include "streaming/streamutils.h"
#include "backend/richpresencemanager.h"

#include <Limelight.h>
#include "SDL_compat.h"
#include "utils.h"

#ifdef HAVE_FFMPEG
#include "video/ffmpeg.h"
#endif

#ifdef HAVE_SLVIDEO
#include "video/slvid.h"
#endif

#ifdef Q_OS_WIN32
// Scaling the icon down on Win32 looks dreadful, so render at lower res
#define ICON_SIZE 32
#else
#define ICON_SIZE 64
#endif

#define SDL_CODE_FLUSH_WINDOW_EVENT_BARRIER 100
#define SDL_CODE_GAMECONTROLLER_RUMBLE 101
#define SDL_CODE_GAMECONTROLLER_RUMBLE_TRIGGERS 102
#define SDL_CODE_GAMECONTROLLER_SET_MOTION_EVENT_STATE 103
#define SDL_CODE_GAMECONTROLLER_SET_CONTROLLER_LED 104
#define SDL_CODE_GAMECONTROLLER_SET_ADAPTIVE_TRIGGERS 105
#define SDL_CODE_BEAM_DISPLAY_CHANGED 200
#define SDL_CODE_BEAM_HINT 202
#define SDL_CODE_BEAM_RESTREAM_DONE 204
#define SDL_CODE_BEAM_CLIPBOARD 206
#define SDL_CODE_BEAM_SWITCH_DONE 208
#define SDL_CODE_BEAM_SWITCH_NEXT 210
#define SDL_CODE_BEAM_MESSAGE 212
#define SDL_CODE_BEAM_HIDE_MESSAGE 214

static std::atomic<uint32_t> beamSessionGeneration {0};

struct BeamClipboardReply
{
    BeamClipboardSync<QString>::Serial serial;
    QString text;
    bool sent;
};

static void pushBeamClipboardReply(uint32_t generation, BeamClipboardSync<QString>::Serial serial,
                                   const QString& text, bool sent)
{
    SDL_Event event = {};
    event.type = SDL_USEREVENT;
    event.user.code = SDL_CODE_BEAM_CLIPBOARD;
    event.user.data1 = new BeamClipboardReply{serial, text, sent};
    event.user.data2 = (void*)(uintptr_t)generation;
    if (SDL_PushEvent(&event) != 1) delete static_cast<BeamClipboardReply*>(event.user.data1);
}


#include <openssl/rand.h>

#include <QtEndian>
#include <functional>
#include <cmath>
#include <QCoreApplication>
#include <QProcess>
#include <QProcessEnvironment>
#include <QDir>
#include <QUuid>
#include <QSettings>
#include <QDataStream>
#include <QThreadPool>
#include <QElapsedTimer>
#include <QSvgRenderer>
#include <QPainter>
#include <QImage>
#include <QGuiApplication>
#include <QCursor>
#include <QScreen>
#include <QHostAddress>
#include <QJsonArray>
#include "beamdrawing.h"
#include "beamdrawinggeometry.h"
#include "beamcompactlayout.h"

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QQuickOpenGLUtils>
#endif

#define CONN_TEST_SERVER "qt.conntest.moonlight-stream.org"

CONNECTION_LISTENER_CALLBACKS Session::k_ConnCallbacks = {
    Session::clStageStarting,
    nullptr,
    Session::clStageFailed,
    nullptr,
    Session::clConnectionTerminated,
    Session::clLogMessage,
    Session::clRumble,
    Session::clConnectionStatusUpdate,
    Session::clSetHdrMode,
    Session::clRumbleTriggers,
    Session::clSetMotionEventState,
    Session::clSetControllerLED,
    Session::clSetAdaptiveTriggers,
    nullptr
};

Session* Session::s_ActiveSession;
QSemaphore Session::s_ActiveSessionSemaphore(1);

void Session::clStageStarting(int stage)
{
    // We know this is called on the same thread as LiStartConnection()
    // which happens to be the main thread, so it's cool to interact
    // with the GUI in these callbacks.
    emit s_ActiveSession->stageStarting(QString::fromLocal8Bit(LiGetStageName(stage)));
}

void Session::clStageFailed(int stage, int errorCode)
{
    // Beam: the library tears the stream down after this; stop polling its frame queue first.
    s_ActiveSession->beamStopPreDecoderDrain();

    // Perform the port test now, while we're on the async connection thread and not blocking the UI.
    unsigned int portFlags = LiGetPortFlagsFromStage(stage);
    s_ActiveSession->m_PortTestResults = LiTestClientConnectivity(CONN_TEST_SERVER, 443, portFlags);

    char failingPorts[128];
    LiStringifyPortFlags(portFlags, ", ", failingPorts, sizeof(failingPorts));
    emit s_ActiveSession->stageFailed(QString::fromLocal8Bit(LiGetStageName(stage)), errorCode, QString(failingPorts));
}

void Session::clConnectionTerminated(int errorCode)
{
    unsigned int portFlags = LiGetPortFlagsFromTerminationErrorCode(errorCode);
    s_ActiveSession->m_PortTestResults = LiTestClientConnectivity(CONN_TEST_SERVER, 443, portFlags);

    // Display the termination dialog if this was not intended
    switch (errorCode) {
    case ML_ERROR_GRACEFUL_TERMINATION:
        break;

    case ML_ERROR_NO_VIDEO_TRAFFIC:
        s_ActiveSession->m_UnexpectedTermination = true;

        char ports[128];
        SDL_assert(portFlags != 0);
        LiStringifyPortFlags(portFlags, ", ", ports, sizeof(ports));
        emit s_ActiveSession->displayLaunchError(tr("No video received from host.") + "\n\n"+
                                                 tr("Check your firewall and port forwarding rules for port(s): %1").arg(ports));
        break;

    case ML_ERROR_NO_VIDEO_FRAME:
        s_ActiveSession->m_UnexpectedTermination = true;
        emit s_ActiveSession->displayLaunchError(tr("Your network connection isn't performing well. Reduce your video bitrate setting or try a faster connection."));
        break;

    case ML_ERROR_PROTECTED_CONTENT:
    case ML_ERROR_UNEXPECTED_EARLY_TERMINATION:
        s_ActiveSession->m_UnexpectedTermination = true;
        emit s_ActiveSession->displayLaunchError(tr("Something went wrong on your host PC when starting the stream.") + "\n\n" +
                                                 tr("Make sure you don't have any DRM-protected content open on your host PC. You can also try restarting your host PC."));
        break;

    case ML_ERROR_FRAME_CONVERSION:
        s_ActiveSession->m_UnexpectedTermination = true;
        emit s_ActiveSession->displayLaunchError(tr("The host PC reported a fatal video encoding error.") + "\n\n" +
                                                 tr("Try disabling HDR mode, changing the streaming resolution, or changing your host PC's display resolution."));
        break;

    default:
        s_ActiveSession->m_UnexpectedTermination = true;

        // We'll assume large errors are hex values
        bool hexError = qAbs(errorCode) > 1000;
        emit s_ActiveSession->displayLaunchError(tr("Connection terminated") + "\n\n" +
                                                 tr("Error code: %1").arg(errorCode, hexError ? 8 : 0, hexError ? 16 : 10, QChar('0')));
        break;
    }

    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "Connection terminated: %d",
                 errorCode);

    // Push a quit event to the main loop
    SDL_Event event;
    event.type = SDL_QUIT;
    event.quit.timestamp = SDL_GetTicks();
    SDL_PushEvent(&event);
}

void Session::clLogMessage(const char* format, ...)
{
    va_list ap;

    va_start(ap, format);
    SDL_LogMessageV(SDL_LOG_CATEGORY_APPLICATION,
                    SDL_LOG_PRIORITY_INFO,
                    format,
                    ap);
    va_end(ap);
}

void Session::clRumble(unsigned short controllerNumber, unsigned short lowFreqMotor, unsigned short highFreqMotor)
{
    // We push an event for the main thread to handle in order to properly synchronize
    // with the removal of game controllers that could result in our game controller
    // going away during this callback.
    SDL_Event rumbleEvent = {};
    rumbleEvent.type = SDL_USEREVENT;
    rumbleEvent.user.code = SDL_CODE_GAMECONTROLLER_RUMBLE;
    rumbleEvent.user.data1 = (void*)(uintptr_t)controllerNumber;
    rumbleEvent.user.data2 = (void*)(uintptr_t)((lowFreqMotor << 16) | highFreqMotor);
    SDL_PushEvent(&rumbleEvent);
}

void Session::clConnectionStatusUpdate(int connectionStatus)
{
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Connection status update: %d",
                connectionStatus);

    s_ActiveSession->m_BeamNetwork->poor = connectionStatus == CONN_STATUS_POOR;
    if (!s_ActiveSession->m_Preferences->connectionWarnings) {
        return;
    }

    if (s_ActiveSession->m_MouseEmulationRefCount > 0) {
        // Don't display the overlay if mouse emulation is already using it
        return;
    }

    switch (connectionStatus)
    {
    case CONN_STATUS_POOR:
        s_ActiveSession->m_OverlayManager.updateOverlayText(Overlay::OverlayStatusUpdate,
                                                            s_ActiveSession->m_StreamConfig.bitrate > 5000 ?
                                                                "Slow connection to PC\nReduce your bitrate" : "Poor connection to PC");
        s_ActiveSession->m_OverlayManager.setOverlayState(Overlay::OverlayStatusUpdate, true);
        break;
    case CONN_STATUS_OKAY:
        s_ActiveSession->m_OverlayManager.setOverlayState(Overlay::OverlayStatusUpdate, false);
        break;
    }
}

void Session::clBeamVideoFrame(uint32_t frameIndex, bool complete)
{
    // Called by the original RTP receive thread, independently of decoding.
    s_ActiveSession->m_BeamNetwork->observeFrame(frameIndex, complete);
}

void Session::clSetHdrMode(bool enabled)
{
    // If we're in the process of recreating our decoder when we get
    // this callback, we'll drop it. The main thread will make the
    // callback when it finishes creating the new decoder.
    if (SDL_TryLockMutex(s_ActiveSession->m_DecoderLock) == 0) {
        IVideoDecoder* decoder = s_ActiveSession->m_VideoDecoder;
        if (decoder != nullptr) {
            decoder->setHdrMode(enabled);
        }
        SDL_UnlockMutex(s_ActiveSession->m_DecoderLock);
    }
}

void Session::clRumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger)
{
    // We push an event for the main thread to handle in order to properly synchronize
    // with the removal of game controllers that could result in our game controller
    // going away during this callback.
    SDL_Event rumbleEvent = {};
    rumbleEvent.type = SDL_USEREVENT;
    rumbleEvent.user.code = SDL_CODE_GAMECONTROLLER_RUMBLE_TRIGGERS;
    rumbleEvent.user.data1 = (void*)(uintptr_t)controllerNumber;
    rumbleEvent.user.data2 = (void*)(uintptr_t)((leftTrigger << 16) | rightTrigger);
    SDL_PushEvent(&rumbleEvent);
}

void Session::clSetMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz)
{
    // We push an event for the main thread to handle in order to properly synchronize
    // with the removal of game controllers that could result in our game controller
    // going away during this callback.
    SDL_Event setMotionEventStateEvent = {};
    setMotionEventStateEvent.type = SDL_USEREVENT;
    setMotionEventStateEvent.user.code = SDL_CODE_GAMECONTROLLER_SET_MOTION_EVENT_STATE;
    setMotionEventStateEvent.user.data1 = (void*)(uintptr_t)controllerNumber;
    setMotionEventStateEvent.user.data2 = (void*)(uintptr_t)((motionType << 16) | reportRateHz);
    SDL_PushEvent(&setMotionEventStateEvent);
}

void Session::clSetControllerLED(uint16_t controllerNumber, uint8_t r, uint8_t g, uint8_t b)
{
    // We push an event for the main thread to handle in order to properly synchronize
    // with the removal of game controllers that could result in our game controller
    // going away during this callback.
    SDL_Event setControllerLEDEvent = {};
    setControllerLEDEvent.type = SDL_USEREVENT;
    setControllerLEDEvent.user.code = SDL_CODE_GAMECONTROLLER_SET_CONTROLLER_LED;
    setControllerLEDEvent.user.data1 = (void*)(uintptr_t)controllerNumber;
    setControllerLEDEvent.user.data2 = (void*)(uintptr_t)(r << 16 | g << 8 | b);
    SDL_PushEvent(&setControllerLEDEvent);
}

void Session::clSetAdaptiveTriggers(uint16_t controllerNumber, uint8_t eventFlags, uint8_t typeLeft, uint8_t typeRight, uint8_t *left, uint8_t *right){
    // We push an event for the main thread to handle in order to properly synchronize
    // with the removal of game controllers that could result in our game controller
    // going away during this callback.
    SDL_Event setControllerLEDEvent = {};
    setControllerLEDEvent.type = SDL_USEREVENT;
    setControllerLEDEvent.user.code = SDL_CODE_GAMECONTROLLER_SET_ADAPTIVE_TRIGGERS;
    setControllerLEDEvent.user.data1 = (void*)(uintptr_t)controllerNumber;

    // Based on the following SDL code:
    // https://github.com/libsdl-org/SDL/blob/120c76c84bbce4c1bfed4e9eb74e10678bd83120/test/testgamecontroller.c#L286-L307
    DualSenseOutputReport *state = (DualSenseOutputReport *) SDL_malloc(sizeof(DualSenseOutputReport));
    SDL_zero(*state);
    state->validFlag0 = (eventFlags & DS_EFFECT_RIGHT_TRIGGER) | (eventFlags & DS_EFFECT_LEFT_TRIGGER);
    state->rightTriggerEffectType = typeRight;
    SDL_memcpy(state->rightTriggerEffect, right, sizeof(state->rightTriggerEffect));
    state->leftTriggerEffectType = typeLeft;
    SDL_memcpy(state->leftTriggerEffect, left, sizeof(state->leftTriggerEffect));

    setControllerLEDEvent.user.data2 = (void *) state;
    SDL_PushEvent(&setControllerLEDEvent);
}


bool Session::chooseDecoder(StreamingPreferences::VideoDecoderSelection vds,
                            StreamingPreferences::RendererSelection renderer,
                            SDL_Window* window, int videoFormat, int width, int height,
                            int frameRate, bool enableVsync, bool enableFramePacing, bool testOnly, IVideoDecoder*& chosenDecoder)
{
    DECODER_PARAMETERS params;

    // We should never have vsync enabled for test-mode.
    // It introduces unnecessary delay for renderers that may
    // block while waiting for a backbuffer swap.
    SDL_assert(!enableVsync || !testOnly);

    params.width = width;
    params.height = height;
    params.frameRate = frameRate;
    params.videoFormat = videoFormat;
    params.window = window;
    params.enableVsync = enableVsync;
    params.enableFramePacing = enableFramePacing;
    params.testOnly = testOnly;
    params.vds = vds;
    params.renderer = renderer;

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "V-sync %s",
                enableVsync ? "enabled" : "disabled");

#ifdef HAVE_SLVIDEO
    chosenDecoder = new SLVideoDecoder(testOnly);
    if (chosenDecoder->initialize(&params)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "SLVideo video decoder chosen");
        return true;
    }
    else {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Unable to load SLVideo decoder");
        delete chosenDecoder;
        chosenDecoder = nullptr;
    }
#endif

#ifdef HAVE_FFMPEG
    chosenDecoder = new FFmpegVideoDecoder(testOnly);
    if (chosenDecoder->initialize(&params)) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "FFmpeg-based video decoder chosen");
        return true;
    }
    else {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Unable to load FFmpeg decoder");
        delete chosenDecoder;
        chosenDecoder = nullptr;
    }
#endif

#if !defined(HAVE_FFMPEG) && !defined(HAVE_SLVIDEO)
#error No video decoding libraries available!
#endif

    // If we reach this, we didn't initialize any decoders successfully
    return false;
}

int Session::drSetup(int videoFormat, int width, int height, int frameRate, void *, int)
{
    s_ActiveSession->m_ActiveVideoFormat = videoFormat;
    s_ActiveSession->m_ActiveVideoWidth = width;
    s_ActiveSession->m_ActiveVideoHeight = height;
    s_ActiveSession->m_ActiveVideoFrameRate = frameRate;

    // Defer decoder setup until we've started streaming so we
    // don't have to hide and show the SDL window (which seems to
    // cause pointer hiding to break on Windows).

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Video stream is %dx%dx%d (format 0x%x)",
                width, height, frameRate, videoFormat);

    if (s_ActiveSession->m_VideoCallbacks.capabilities & CAPABILITY_PULL_RENDERER) {
        s_ActiveSession->beamStartPreDecoderDrain();
    }

    return 0;
}

void Session::beamStartPreDecoderDrain()
{
    std::lock_guard<std::mutex> lock(m_BeamDrainLock);
    if (m_BeamDrainThread.joinable()) {
        return;
    }
    m_BeamDrainStop = false;
    m_BeamDrained = 0;
    m_BeamDrainThread = std::thread([this] {
        // Only consumer of the queue until the decoder starts; polling keeps the stop simple.
        while (!m_BeamDrainStop.load()) {
            VIDEO_FRAME_HANDLE handle;
            PDECODE_UNIT unit;
            if (LiPollNextVideoFrame(&handle, &unit)) {
                LiCompleteVideoFrame(handle, DR_OK);
                ++m_BeamDrained;
            }
            else {
                SDL_Delay(2);
            }
        }
    });
}

void Session::beamStopPreDecoderDrain()
{
    std::lock_guard<std::mutex> lock(m_BeamDrainLock);
    if (!m_BeamDrainThread.joinable()) {
        return;
    }
    m_BeamDrainStop = true;
    m_BeamDrainThread.join();
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Beam: %d frames arrived before the decoder was ready; released without IDR requests",
                m_BeamDrained.exchange(0));
}

int Session::drSubmitDecodeUnit(PDECODE_UNIT du)
{
    // Use a lock since we'll be yanking this decoder out
    // from underneath the session when we initiate destruction.
    // We need to destroy the decoder on the main thread to satisfy
    // some API constraints (like DXVA2). If we can't acquire it,
    // that means the decoder is about to be destroyed, so we can
    // safely return DR_OK and wait for the IDR frame request by
    // the decoder reinitialization code.

    if (SDL_TryLockMutex(s_ActiveSession->m_DecoderLock) == 0) {
        IVideoDecoder* decoder = s_ActiveSession->m_VideoDecoder;
        if (decoder != nullptr) {
            int ret = decoder->submitDecodeUnit(du);
            SDL_UnlockMutex(s_ActiveSession->m_DecoderLock);
            return ret;
        }
        else {
            SDL_UnlockMutex(s_ActiveSession->m_DecoderLock);
            return DR_OK;
        }
    }
    else {
        // Decoder is going away. Ignore anything coming in until
        // the lock is released.
        return DR_OK;
    }
}

void Session::getDecoderInfo(SDL_Window* window,
                             bool& isHardwareAccelerated, bool& isFullScreenOnly,
                             bool& isHdrSupported, QSize& maxResolution)
{
    IVideoDecoder* decoder;

    // Since AV1 support on the host side is in its infancy, let's not consider
    // _only_ a working AV1 decoder to be acceptable and still show the warning
    // dialog indicating lack of hardware decoding support.

    // Try an HEVC Main10 decoder first to see if we have HDR support
    if (chooseDecoder(StreamingPreferences::VDS_FORCE_HARDWARE,
                      StreamingPreferences::RS_PROBE_ONLY,
                      window, VIDEO_FORMAT_H265_MAIN10, 1920, 1080, 60,
                      false, false, true, decoder)) {
        isHardwareAccelerated = decoder->isHardwareAccelerated();
        isFullScreenOnly = decoder->isAlwaysFullScreen();
        isHdrSupported = decoder->isHdrSupported();
        maxResolution = decoder->getDecoderMaxResolution();
        delete decoder;

        return;
    }

    // Try an AV1 Main10 decoder next to see if we have HDR support
    if (chooseDecoder(StreamingPreferences::VDS_FORCE_HARDWARE,
                      StreamingPreferences::RS_PROBE_ONLY,
                      window, VIDEO_FORMAT_AV1_MAIN10, 1920, 1080, 60,
                      false, false, true, decoder)) {
        // If we've got a working AV1 Main 10-bit decoder, we'll enable the HDR checkbox
        // but we will still continue probing to get other attributes for HEVC or H.264
        // decoders. See the AV1 comment at the top of the function for more info.
        isHdrSupported = decoder->isHdrSupported();
        delete decoder;
    }
    else {
        // If we found no hardware decoders with HDR, check for a renderer
        // that supports HDR rendering with software decoded frames.
        if (chooseDecoder(StreamingPreferences::VDS_FORCE_SOFTWARE,
                          StreamingPreferences::RS_PROBE_ONLY,
                          window, VIDEO_FORMAT_H265_MAIN10, 1920, 1080, 60,
                          false, false, true, decoder) ||
            chooseDecoder(StreamingPreferences::VDS_FORCE_SOFTWARE,
                          StreamingPreferences::RS_PROBE_ONLY,
                          window, VIDEO_FORMAT_AV1_MAIN10, 1920, 1080, 60,
                          false, false, true, decoder)) {
            isHdrSupported = decoder->isHdrSupported();
            delete decoder;
        }
        else {
            // We weren't compiled with an HDR-capable renderer or we don't
            // have the required GPU driver support for any HDR renderers.
            isHdrSupported = false;
        }
    }

    // Try a regular hardware accelerated HEVC decoder now
    if (chooseDecoder(StreamingPreferences::VDS_FORCE_HARDWARE,
                      StreamingPreferences::RS_PROBE_ONLY,
                      window, VIDEO_FORMAT_H265, 1920, 1080, 60,
                      false, false, true, decoder)) {
        isHardwareAccelerated = decoder->isHardwareAccelerated();
        isFullScreenOnly = decoder->isAlwaysFullScreen();
        maxResolution = decoder->getDecoderMaxResolution();
        delete decoder;

        return;
    }


#if 0 // See AV1 comment at the top of this function
    if (chooseDecoder(StreamingPreferences::VDS_FORCE_HARDWARE,
                      StreamingPreferences::RS_PROBE_ONLY,
                      window, VIDEO_FORMAT_AV1_MAIN8, 1920, 1080, 60,
                      false, false, true, decoder)) {
        isHardwareAccelerated = decoder->isHardwareAccelerated();
        isFullScreenOnly = decoder->isAlwaysFullScreen();
        maxResolution = decoder->getDecoderMaxResolution();
        delete decoder;

        return;
    }
#endif

    // If we still didn't find a hardware decoder, try H.264 now.
    // This will fall back to software decoding, so it should always work.
    if (chooseDecoder(StreamingPreferences::VDS_AUTO,
                      StreamingPreferences::RS_PROBE_ONLY,
                      window, VIDEO_FORMAT_H264, 1920, 1080, 60,
                      false, false, true, decoder)) {
        isHardwareAccelerated = decoder->isHardwareAccelerated();
        isFullScreenOnly = decoder->isAlwaysFullScreen();
        maxResolution = decoder->getDecoderMaxResolution();
        delete decoder;

        return;
    }

    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                 "Failed to find ANY working H.264 or HEVC decoder!");
}

Session::DecoderAvailability
Session::getDecoderAvailability(SDL_Window* window,
                                StreamingPreferences::VideoDecoderSelection vds,
                                int videoFormat, int width, int height, int frameRate)
{
    // Beam: the same system and parameters already produced a working test decoder
    const std::string cacheKey = BeamDecoderCache::key("availability", vds, StreamingPreferences::RS_PROBE_ONLY,
                                                       videoFormat, width, height, frameRate);
    BeamDecoderProbe cached;
    if (m_BeamDecoderCache && m_BeamDecoderCache->find(cacheKey, cached)) {
        m_BeamDecoderCacheUsed = true;
        return cached.availability == 2 ? DecoderAvailability::Hardware : DecoderAvailability::Software;
    }
    if (window == nullptr && (window = beamProbeWindow()) == nullptr) {
        return DecoderAvailability::None;
    }

    IVideoDecoder* decoder;

    if (!chooseDecoder(vds,
                       StreamingPreferences::RS_PROBE_ONLY,
                       window, videoFormat, width, height, frameRate,
                       false, false, true, decoder)) {
        return DecoderAvailability::None;
    }

    bool hw = decoder->isHardwareAccelerated();

    delete decoder;

    if (m_BeamDecoderCache) {
        BeamDecoderProbe probe;
        probe.availability = hw ? 2 : 1;
        m_BeamDecoderCache->store(cacheKey, probe);
    }

    return hw ? DecoderAvailability::Hardware : DecoderAvailability::Software;
}

bool Session::populateDecoderProperties(SDL_Window* window)
{
    // Beam: properties of this exact decoder configuration may already be known
    const std::string cacheKey = BeamDecoderCache::key("properties", m_Preferences->videoDecoderSelection,
                                                       m_Preferences->rendererSelection, m_SupportedVideoFormats.first(),
                                                       m_StreamConfig.width, m_StreamConfig.height, m_StreamConfig.fps);
    BeamDecoderProbe probe;
    if (m_BeamDecoderCache && m_BeamDecoderCache->find(cacheKey, probe)) {
        m_BeamDecoderCacheUsed = true;
    }
    else {
        IVideoDecoder* decoder;
        if (window == nullptr && (window = beamProbeWindow()) == nullptr) {
            return false;
        }

        // NB: We pass the real renderer selection rather than RS_PROBE_ONLY
        // here because this is operating on the real streaming window, and
        // instantiating Metal or AVSBDL renderers can interfere with MoltenVK's
        // attempt to change the window's colorspace, causing washed out colors.
        if (!chooseDecoder(m_Preferences->videoDecoderSelection,
                           m_Preferences->rendererSelection,
                           window,
                           m_SupportedVideoFormats.first(),
                           m_StreamConfig.width,
                           m_StreamConfig.height,
                           m_StreamConfig.fps,
                           false, false, true, decoder)) {
            return false;
        }

        probe.availability = decoder->isHardwareAccelerated() ? 2 : 1;
        probe.capabilities = decoder->getDecoderCapabilities();
        probe.colorspace = decoder->getDecoderColorspace();
        probe.colorRange = decoder->getDecoderColorRange();
        probe.alwaysFullScreen = decoder->isAlwaysFullScreen();
        delete decoder;

        if (m_BeamDecoderCache) {
            m_BeamDecoderCache->store(cacheKey, probe);
        }
    }
    m_BeamDecoderExpectedHardware = probe.availability == 2;

    m_VideoCallbacks.capabilities = probe.capabilities;
    if (m_VideoCallbacks.capabilities & CAPABILITY_PULL_RENDERER) {
        // It is an error to pass a push callback when in pull mode
        m_VideoCallbacks.submitDecodeUnit = nullptr;
    }
    else {
        m_VideoCallbacks.submitDecodeUnit = drSubmitDecodeUnit;
    }

    if (Utils::getEnvironmentVariableOverride("COLOR_SPACE_OVERRIDE", &m_StreamConfig.colorSpace)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Using colorspace override: %d",
                    m_StreamConfig.colorSpace);
    }
    else {
        m_StreamConfig.colorSpace = probe.colorspace;
    }

    if (Utils::getEnvironmentVariableOverride("COLOR_RANGE_OVERRIDE", &m_StreamConfig.colorRange)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Using color range override: %d",
                    m_StreamConfig.colorRange);
    }
    else {
        m_StreamConfig.colorRange = probe.colorRange;
    }

    if (probe.alwaysFullScreen) {
        m_IsFullScreen = true;
    }

    return true;
}

SDL_Window* Session::beamProbeWindow()
{
    if (m_BeamProbeWindow == nullptr && !m_BeamProbeWindowFailed) {
        m_BeamProbeWindow = StreamUtils::createTestWindow();
        if (m_BeamProbeWindow == nullptr) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to create window for hardware decode test: %s",
                         SDL_GetError());
            m_BeamProbeWindowFailed = true;
        }
    }
    return m_BeamProbeWindow;
}

void Session::beamVerifyDecoderCache(bool created)
{
    if (!m_BeamDecoderCache || !m_BeamDecoderCacheUsed || m_BeamDecoderVerified) {
        return;
    }
    m_BeamDecoderVerified = true;
    if (created && m_VideoDecoder != nullptr && m_VideoDecoder->isHardwareAccelerated() == m_BeamDecoderExpectedHardware) {
        return;
    }
    // A driver or GPU change the fingerprint did not reveal: probe everything next time.
    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                "Beam: remembered decoder probes do not match the stream decoder; they are cleared");
    m_BeamDecoderCache->clear();
    BeamDecoderCacheStore::save(*m_BeamDecoderCache);
}

Session::Session(NvComputer* computer, NvApp& app, StreamingPreferences *preferences)
    : m_Preferences(preferences ? preferences : StreamingPreferences::get()),
      m_IsFullScreen(m_Preferences->windowMode != StreamingPreferences::WM_WINDOWED || !WMUtils::isRunningDesktopEnvironment()),
      m_Computer(computer),
      m_App(app),
      m_Window(nullptr),
      m_VideoDecoder(nullptr),
      m_DecoderLock(SDL_CreateMutex()),
      m_AudioMuted(false),
      m_QtWindow(nullptr),
      m_UnexpectedTermination(true), // Failure prior to streaming is unexpected
      m_InputHandler(nullptr),
      m_MouseEmulationRefCount(0),
      m_FlushingWindowEventsRef(0),
      m_ShouldExit(false),
      m_AsyncConnectionSuccess(false),
      m_PortTestResults(0),
      m_OpusDecoder(nullptr),
      m_AudioRenderer(nullptr),
      m_AudioSampleCount(0),
      m_DropAudioEndTime(0),
      m_BeamViewOnly(!computer->beamControl || m_Preferences->beamViewOnly),
      m_BeamMessageTimer(0),
      m_BeamBar(nullptr),
      m_BeamBarRect({}),
      m_BeamBarShown(false),
      m_BeamBarRestoreCapture(false),
      m_BeamBarHover(-1),
      m_BeamDisplayAppId(app.id),
      m_BeamGeneration(++beamSessionGeneration),
      m_BeamRestreamThread(nullptr)
{
    m_BeamLauncherHidden = !m_Preferences->beamOverlayButton;
    m_BeamStretch = m_Preferences->beamStretch;
    m_BeamAudioMuted.store(!m_Preferences->beamStartAudio);
    beamSetTarget(app);
    m_BeamAuxiliaryWindow = qEnvironmentVariableIntValue("BEAM_AUXILIARY_WINDOW") == 1 ||
                           !qEnvironmentVariableIsEmpty("BEAM_PIP_TOKEN");
    if (m_BeamAuxiliaryWindow) {
        m_BeamAudioMuted.store(true);
        m_BeamDisconnectOnly = true;
        m_BeamParentChannel = qEnvironmentVariable("BEAM_PARENT_CHANNEL");
    }
    m_BeamPipMode.arm(m_Preferences->beamPip, BeamPipWindow::supported(),
                      qEnvironmentVariableIntValue("BEAM_AUXILIARY_WINDOW") == 1);
    m_BeamPipToken = qEnvironmentVariable("BEAM_PIP_TOKEN");
    if (!m_BeamPipToken.isEmpty()) {
        m_BeamViewOnly = true;
        m_BeamLauncherHidden = true;
        m_BeamAudioMuted.store(true);
        m_BeamDisconnectOnly = true;
    }
    m_BeamDrawingColor = m_Preferences->beamDrawingColor;
    m_BeamDrawingWidth = m_Preferences->beamDrawingWidth;
    // The compact panel is called up and put away with Ctrl+Alt+Shift+B; it starts hidden.
    m_BeamCompactHidden = true;
    m_BeamCompactLastActive = SDL_GetTicks();
}

// Beam: every screen is streamed at the settings of the mode in use; the host creates
// the virtual screen at exactly that resolution and frame rate (1:1)
void Session::beamApplyStreamSize()
{
    m_StreamConfig.width = m_Preferences->width;
    m_StreamConfig.height = m_Preferences->height;
    m_StreamConfig.fps = m_Preferences->fps;
    m_StreamConfig.bitrate = m_Preferences->bitrateKbps;
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: stream %dx%d, %d fps, bitrate %d kbps",
                m_StreamConfig.width, m_StreamConfig.height, m_StreamConfig.fps, m_StreamConfig.bitrate);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: selected screen refresh %d Hz, virtual %d, requested %d FPS",
                m_App.beamRefresh, m_App.beamVirtual, m_StreamConfig.fps);
}

void Session::beamRecordVideoStats(const VIDEO_STATS& s, int fps, uint32_t rtt, uint32_t variance)
{
    BeamDiagnostics::VideoWindow window;
    const uint64_t now = LiGetMicroseconds();
    if (!s.measurementStartUs || now <= s.measurementStartUs) return;
    window.durationMs = double(now - s.measurementStartUs) / 1000.0;
    const double seconds = window.durationMs / 1000.0;
    window.receivedFps = s.receivedFrames / seconds;
    window.receivedFrames = s.receivedFrames;
    window.receivedVideoMbps = double(s.receivedVideoBytes) * 8.0 / 1000000.0 / seconds;
    if (s.receivedFrames) window.reassemblyMs = double(s.totalReassemblyTimeUs) / 1000.0 / s.receivedFrames;
    window.decodedFps = s.decodedFrames / seconds;
    window.renderedFps = s.renderedFrames / seconds;
    window.targetFps = fps > 0 ? uint32_t(fps) : 0;
    window.decodedFrames = s.decodedFrames;
    window.renderedFrames = s.renderedFrames;
    if (s.totalFrames) window.networkDropPercent = 100.0 * s.networkDroppedFrames / s.totalFrames;
    if (s.decodedFrames) {
        window.pacingDropPercent = 100.0 * s.pacerDroppedFrames / s.decodedFrames;
        window.decodeMs = double(s.totalDecodeTimeUs) / 1000.0 / s.decodedFrames;
    }
    if (s.renderedFrames) {
        window.queueMs = double(s.totalPacerTimeUs) / 1000.0 / s.renderedFrames;
        window.renderMs = double(s.totalRenderTimeUs) / 1000.0 / s.renderedFrames;
    }
    window.hostLatencyFrames = s.framesWithHostProcessingLatency;
    if (s.framesWithHostProcessingLatency) window.hostMeanMs = double(s.totalHostProcessingLatency) / 10.0 / s.framesWithHostProcessingLatency;
    window.hostMaxMs = double(s.maxHostProcessingLatency) / 10.0;
    window.rttMs = rtt; window.rttVarianceMs = variance;
    m_BeamNetwork->publish(s.receivedFrames, s.networkDroppedFrames,
                          int(std::min(1000000.0, window.decodeMs * 1000.0)), rtt);
    window.networkAdaptationRequested = m_BeamNetwork->requested.load();
    window.networkAdaptationSupported = m_BeamNetwork->supported.load();
    window.networkAdaptationActive = m_BeamNetwork->reporting.load();
    window.networkBudgetKbps = m_BeamNetwork->budgetKbps.load();
    window.networkVideoKbps = m_BeamNetwork->encoderKbps.load();
    window.networkFrameLimitFps = m_BeamNetwork->frameLimitFps.load();
    window.networkFeedbackRetryCount = m_BeamNetwork->retryCount.load();
    window.networkPolicyRevision = m_BeamNetwork->policyRevision.load();
    m_BeamDiagnostics.publish(window, SDL_GetTicks());
}

void Session::beamPollStatistics(uint32_t now)
{
    if (!m_OverlayManager.isOverlayEnabled(Overlay::OverlayDebug)) {
        m_BeamStatsUpdatedAt = 0;
        return;
    }
    if (m_BeamStatsUpdatedAt && uint32_t(now - m_BeamStatsUpdatedAt) < 1000) return;
    m_BeamStatsUpdatedAt = now;

    QString codec = m_ActiveVideoFormat & VIDEO_FORMAT_MASK_AV1 ? QStringLiteral("AV1") :
        m_ActiveVideoFormat & VIDEO_FORMAT_MASK_H265 ? QStringLiteral("HEVC") : QStringLiteral("H.264");
    if (m_ActiveVideoFormat & VIDEO_FORMAT_MASK_10BIT) codec += QStringLiteral(" · 10 бит");
    if (m_ActiveVideoFormat & VIDEO_FORMAT_MASK_YUV444) codec += QStringLiteral(" · 4:4:4");
    if (LiGetCurrentHostDisplayHdrMode()) codec += QStringLiteral(" · HDR");
    QString text = QStringLiteral("%1×%2 · %3 FPS · %4\n")
        .arg(m_ActiveVideoWidth).arg(m_ActiveVideoHeight).arg(m_ActiveVideoFrameRate).arg(codec);

    uint32_t rtt = 0, spread = 0;
    text += LiGetRecentRttInfo(&rtt, &spread, 2500)
        ? QStringLiteral("Сеть   RTT %1 мс · разброс %2 мс").arg(rtt).arg(spread)
        : QStringLiteral("Сеть   нет свежего замера RTT");

    BeamDiagnostics::VideoWindow video;
    if (m_BeamDiagnostics.recentVideo(video, now)) {
        text += QStringLiteral("\nВидео  %1 Мбит/с · пропуски кадров %2%\nКадры  %3 получено · %4 показано")
            .arg(video.receivedVideoMbps, 0, 'f', 1).arg(video.networkDropPercent, 0, 'f', 2)
            .arg(video.receivedFps, 0, 'f', 1).arg(video.renderedFps, 0, 'f', 1);
        const auto time = [](bool available, double value) {
            return available ? QStringLiteral("%1 мс").arg(value, 0, 'f', 1) : QStringLiteral("—");
        };
        text += QStringLiteral("\nХост   %1 · декодирование %2 · очередь %3")
            .arg(time(video.hostLatencyFrames != 0, video.hostMeanMs),
                 time(video.decodedFrames != 0, video.decodeMs),
                 time(video.renderedFrames != 0, video.queueMs));
    } else {
        text += QStringLiteral("\nВидео  нет свежих данных о кадрах");
    }
    m_OverlayManager.updateOverlayText(Overlay::OverlayDebug, text.toUtf8().constData());
}

// Beam: this screen is streamed from now on; its stream size is in m_StreamConfig
void Session::beamSetTarget(const NvApp& display)
{
    m_App = display;
    m_BeamDisplayAppId = display.id;
    bool independent;
    { QReadLocker lock(&m_Computer->lock); independent = m_Computer->beamIndependentDisplays; }
    if (independent && !display.beamVirtual) {
        if (m_BeamChannel.isEmpty()) {
            m_BeamChannel = QUuid::createUuid().toRfc4122().toHex();
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: independent display channel %s", qPrintable(m_BeamChannel));
        }
        m_BeamDisconnectOnly = true;
    } else m_BeamChannel.clear();
}

// Beam: "Экран 2" once the picture of another screen is up
static void pushBeamSwitchHint(uint32_t generation)
{
    SDL_AddTimer(1000, [](Uint32, void* generation) -> Uint32 {
        SDL_Event hint = {};
        hint.type = SDL_USEREVENT;
        hint.user.code = SDL_CODE_BEAM_HINT;
        hint.user.data1 = (void*)1;
        hint.user.data2 = generation;
        SDL_PushEvent(&hint);
        return 0;
    }, (void*)(uintptr_t)generation);
}

// Beam: stops the stream and starts it again for another screen, off the main
// thread so the window keeps responding meanwhile
class BeamRestreamThread : public QThread
{
public:
    BeamRestreamThread(Session* session) :
        QThread(nullptr),
        m_Session(session)
    {
        setObjectName("Beam Restream");
    }

    void run() override
    {
        m_Session->beamStopPreDecoderDrain();
        LiStopConnection();
        m_Session->m_VideoCallbacks = m_Session->m_BeamVideoCallbacks;
        m_Session->m_AudioCallbacks = m_Session->m_BeamAudioCallbacks;
        const bool success = m_Session->startConnectionAsync();

        SDL_Event done = {};
        done.type = SDL_USEREVENT;
        done.user.code = SDL_CODE_BEAM_RESTREAM_DONE;
        done.user.data1 = success ? (void*)1 : nullptr;
        done.user.data2 = (void*)(uintptr_t)m_Session->beamGeneration();
        SDL_PushEvent(&done);
    }

    Session* m_Session;
};

void Session::beamRestream(const NvApp& display, const QString& label)
{
    // The other screen streams at another size or frame rate (the virtual screen). The
    // window stays: only the stream is started again, like after a lost render device.
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: reconnecting for %s", label.toUtf8().constData());

    // Nothing stays held on the host from the old stream
    m_InputHandler->raiseAllKeys();

    // The decoder goes before the connection it takes frames from
    SDL_LockMutex(m_DecoderLock);
    delete m_VideoDecoder;
    m_VideoDecoder = nullptr;
    SDL_UnlockMutex(m_DecoderLock);

    m_BeamSwitchLabel = label;
    beamSetTarget(display);

    m_BeamRestreamThread = new BeamRestreamThread(this);
    m_BeamRestreamThread->start();
}

bool Session::beamRestreamFinished(bool success)
{
    m_BeamRestreamThread->wait();
    delete m_BeamRestreamThread;
    m_BeamRestreamThread = nullptr;

    if (!success) {
        // The reason is already on its way to the UI; the session ends there
        m_UnexpectedTermination = true;
        return false;
    }

    // Create the decoder for the new stream, as after a render device reset
    SDL_Event reset = {};
    reset.type = SDL_RENDER_DEVICE_RESET;
    SDL_PushEvent(&reset);

    pushBeamSwitchHint(m_BeamGeneration);
    // Let the queued decoder reset complete before starting another size change.
    SDL_Event next = {}; next.type = SDL_USEREVENT; next.user.code = SDL_CODE_BEAM_SWITCH_NEXT;
    next.user.data2 = (void*)(uintptr_t)m_BeamGeneration; SDL_PushEvent(&next);
    return true;
}

void Session::beamStopRestream()
{
    if (m_BeamRestreamThread == nullptr) {
        return;
    }

    // The window closes while reconnecting: cut the attempt short
    LiInterruptConnection();
    m_BeamRestreamThread->wait();
    delete m_BeamRestreamThread;
    m_BeamRestreamThread = nullptr;
}

// Beam: one request to the server's /beam/* endpoints, off the streaming thread.
// The result is shown briefly over the video.
class BeamControlTask : public QRunnable
{
public:
    // An empty successText shows nothing on success; quiet also hides errors
    BeamControlTask(NvComputer* computer, std::function<void(NvHTTP&)> action, QString successText, bool quiet = false)
        : m_Computer(computer),
          m_Action(std::move(action)),
          m_SuccessText(std::move(successText)),
          m_Quiet(quiet),
          m_Generation(Session::get()->beamGeneration()),
          m_Channel(Session::get()->beamChannel())
    {
    }

    void run() override
    {
        QString text = m_SuccessText;
        try {
            NvHTTP http(m_Computer);
            http.setBeamChannel(m_Channel);
            m_Action(http);
        } catch (const GfeHttpResponseException& e) {
            text = QString::fromUtf8(e.getStatusMessage());
            if (text.isEmpty()) {
                text = QString("Сервер отказал (код %1)").arg(e.getStatusCode());
            }
        } catch (const QtNetworkReplyException& e) {
            text = e.toQString();
        }

        if (m_Quiet && text != m_SuccessText) {
            // Not shown over the video, but worth a line in the log
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Beam: request failed: %s", text.toUtf8().constData());
        }
        if (!m_Quiet && !text.isEmpty()) {
            SDL_Event event = {}; event.type = SDL_USEREVENT; event.user.code = SDL_CODE_BEAM_MESSAGE;
            event.user.data1 = new QString(text); event.user.data2 = (void*)(uintptr_t)m_Generation;
            if (SDL_PushEvent(&event) != 1) delete (QString*)event.user.data1;
        }
    }

private:
    NvComputer* m_Computer;
    std::function<void(NvHTTP&)> m_Action;
    QString m_SuccessText;
    bool m_Quiet;
    uint32_t m_Generation;
    QString m_Channel;
};

bool Session::beamClipboardEnabled() const
{
    // Tests over loopback stream view only (input would loop back to the same desktop)
    // and turn the server's input on by hand; BEAM_TEST_CLIPBOARD=1 lets them through
    static const bool test = qEnvironmentVariableIntValue("BEAM_TEST_CLIPBOARD") == 1;

    // Only a Beam server has it, and only for a user with control (the server checks too)
    return m_Preferences->beamClipboard && m_Computer->isBeamServer && m_Computer->beamControl && (!m_BeamViewOnly || test);
}

// Called on the main thread when the stream window gets the focus
void Session::beamClipboardToHost()
{
    if (!beamClipboardEnabled()) {
        return;
    }
    // Focus returned even if the local clipboard is empty: discard the older GET.
    m_BeamClipboard.cancel();
    if (!SDL_HasClipboardText()) return;
    m_BeamClipboard.requestLocal(SDL_GetTicks());
}

// Called on the main thread when the stream window loses the focus
void Session::beamClipboardFromHost()
{
    if (!beamClipboardEnabled()) {
        return;
    }
    const auto serial = m_BeamClipboard.requestRemote();
    QThreadPool::globalInstance()->start(new BeamControlTask(m_Computer, [generation=m_BeamGeneration, serial](NvHTTP& http) {
        QString text;
        if (!http.beamGetClipboard(text)) {
            return;
        }
        pushBeamClipboardReply(generation, serial, text, false);
    }, QString(), true));
}

// SDL clipboard calls stay on the main thread; retry waits return to the event loop.
void Session::beamPollClipboard()
{
    if (!beamClipboardEnabled()) {
        m_BeamClipboard.cancel();
        return;
    }
    const auto result = m_BeamClipboard.poll(SDL_GetTicks(), [] {
        char* raw = SDL_GetClipboardText();
        QString text = QString::fromUtf8(raw != nullptr ? raw : "");
        SDL_free(raw);
        return text;
    }, [](const QString& text) {
        return SDL_SetClipboardText(text.toUtf8().constData()) == 0;
    }, [this](BeamClipboardSync<QString>::Serial serial, const QString& text) {
        // An oversized value is rejected once, rather than read again on each retry.
        if (text.size() > 2 * 1024 * 1024) return;
        QThreadPool::globalInstance()->start(new BeamControlTask(m_Computer, [generation=m_BeamGeneration, serial, text](NvHTTP& http) {
            http.beamSetClipboard(text);
            pushBeamClipboardReply(generation, serial, text, true);
        }, QString(), true));
    });
    if (result == BeamClipboardSync<QString>::Result::Written) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: clipboard from the host set");
    }
    else if (result == BeamClipboardSync<QString>::Result::WriteFailed) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Beam: clipboard from the host not set: %s", SDL_GetError());
    }
}

// Beam: tell the event loop which display is streamed now
static void pushBeamDisplayChanged(int appId, uint32_t generation)
{
    SDL_Event event = {};
    event.type = SDL_USEREVENT;
    event.user.code = SDL_CODE_BEAM_DISPLAY_CHANGED;
    event.user.data1 = (void*)(intptr_t)appId;
    event.user.data2 = (void*)(uintptr_t)generation;
    SDL_PushEvent(&event);
}

bool Session::beamGamepadAllowed() const
{
    if (!m_BeamPipToken.isEmpty()) return false;
    QReadLocker lock(&m_Computer->lock);
    return m_Computer->isBeamServer ? m_Computer->beamGamepad : !m_BeamViewOnly;
}

bool Session::beamDrawingAllowed() const
{
    QReadLocker lock(&m_Computer->lock);
    return m_BeamDesktopProfile && !m_BeamAuxiliaryWindow && m_BeamPipToken.isEmpty() &&
           m_Computer->isBeamServer && m_Computer->beamDrawing;
}

void Session::beamSetDrawing(bool enabled, bool restoreCapture)
{
    if (enabled && !beamDrawingAllowed()) return;
    if (enabled == m_BeamDrawingActive) return;
    if (!enabled && m_BeamDrawingPressed) {
        SDL_Event owned {}; owned.type = SDL_MOUSEBUTTONDOWN; owned.button.button = SDL_BUTTON_LEFT;
        m_BeamOverlayInput.remember(owned); // Swallow a release after Esc/focus loss ended the stroke.
    }
    m_BeamDrawingActive = enabled; m_BeamDrawingPressed = false; m_BeamDrawingPoints.clear();
    if (enabled) {
        m_BeamDrawingRestoreCapture = m_InputHandler->isCaptureActive();
        m_InputHandler->raiseAllInputs(); m_InputHandler->setCaptureActive(false);
        if (!m_BeamDrawing) { m_BeamDrawing.reset(new BeamDrawing(m_Computer, m_BeamChannel)); m_BeamDrawing->start(); }
        m_BeamDrawingCursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_CROSSHAIR);
        if (m_BeamDrawingCursor) SDL_SetCursor(m_BeamDrawingCursor);
        SDL_ShowCursor(SDL_ENABLE);
        if (beamCompactMode()) {
            // The panel must not take clicks that belong to the drawing canvas.
            m_BeamCompactHiddenBeforeDrawing = m_BeamCompactHidden;
            m_BeamCompactHidden = true; m_BeamMenu = BeamMenu::Root; m_BeamBarHover = -1;
            beamRenderBar(true);
        }
        beamShowMessage("Рисование · экспериментально. ЛКМ — рисовать, Esc — закончить", 6000);
    } else {
        SDL_SetCursor(SDL_GetDefaultCursor());
        if (m_BeamDrawingCursor) { SDL_FreeCursor(m_BeamDrawingCursor); m_BeamDrawingCursor = nullptr; }
        if (restoreCapture && m_BeamDrawingRestoreCapture) m_InputHandler->setCaptureActive(true);
        if (beamCompactMode()) {
            m_BeamCompactHidden = m_BeamCompactHiddenBeforeDrawing; m_BeamCompactLastActive = SDL_GetTicks();
            beamRenderBar(true);
        }
    }
}

void Session::beamFlushDrawing()
{
    if (!m_BeamDrawing || m_BeamDrawingPoints.isEmpty()) return;
    QJsonArray points;
    for (const auto &p : m_BeamDrawingPoints) points.append(QJsonArray {p.x(), p.y()});
    QJsonObject batch {{"stroke", m_BeamDrawingStroke}, {"appid", m_BeamDisplayAppId},
                       {"color", m_BeamDrawingColor}, {"size", m_BeamDrawingWidth}, {"points", points},
                       {"protocol", 2}, {"seconds", qBound(1, m_Preferences->beamDrawingLifetime, 60)},
                       {"opacity", qBound(20, m_Preferences->beamDrawingOpacity, 100)},
                       {"tool", m_Preferences->beamDrawingTool == 1 ? "eraser" : "pen"}};
    m_BeamDrawing->enqueue(batch); m_BeamDrawingPoints.clear(); m_BeamDrawingLastFlush = SDL_GetTicks();
}

void Session::beamPollDrawing()
{
    if (m_BeamDrawing && m_BeamDrawing->failed()) {
        beamSetDrawing(false); m_BeamDrawing.reset();
        beamShowMessage("Рисование остановлено: проверьте право пользователя и соединение");
    }
    if (m_BeamDrawingActive && !beamDrawingAllowed()) beamSetDrawing(false);
    if (m_BeamDrawingActive && SDL_GetTicks() - m_BeamDrawingLastFlush >= 35) beamFlushDrawing();
}

bool Session::beamDrawingHandleEvent(const SDL_Event& event)
{
    if (!m_BeamDrawingActive) return false;
    if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
        beamFlushDrawing(); beamSetDrawing(false, false); return false;
    }
    if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP || event.type == SDL_TEXTINPUT) {
        m_BeamOverlayInput.remember(event);
        if (event.type == SDL_KEYDOWN && !event.key.repeat && event.key.keysym.scancode == SDL_SCANCODE_B &&
            (event.key.keysym.mod & KMOD_CTRL) && (event.key.keysym.mod & KMOD_ALT) && (event.key.keysym.mod & KMOD_SHIFT)) {
            m_BeamDrawingPressed = false; beamFlushDrawing(); beamShowBar(true); return true;
        }
        if (event.type == SDL_KEYDOWN && event.key.keysym.scancode == SDL_SCANCODE_ESCAPE) {
            beamFlushDrawing(); beamSetDrawing(false);
        }
        return true;
    }
    auto point = [&](int x, int y, bool force) {
        const auto now = SDL_GetTicks();
        if (!force && now - m_BeamDrawingLastSample < 16) return;
        int w, h; SDL_GetWindowSize(m_Window, &w, &h);
        int mw = m_StreamConfig.width, mh = m_StreamConfig.height;
        for (const auto &display : beamDisplays()) if (display.id == m_BeamDisplayAppId && display.beamWidth > 0 && display.beamHeight > 0) {
            mw = display.beamWidth; mh = display.beamHeight; break;
        }
        const auto normalized = BeamDrawingGeometry::normalize(x,y,w,h,m_StreamConfig.width,m_StreamConfig.height,mw,mh,m_BeamStretch);
        if (!normalized) {
            m_BeamDrawingPressed = false; beamFlushDrawing(); return;
        }
        const QPoint p(normalized->x, normalized->y);
        if (!m_BeamDrawingPoints.isEmpty() && m_BeamDrawingPoints.last() == p) return;
        m_BeamDrawingPoints.append(p); m_BeamDrawingLastSample = now;
        if (++m_BeamDrawingPointCount >= 480) {
            beamFlushDrawing(); m_BeamDrawingStroke = QUuid::createUuid().toString(QUuid::WithoutBraces);
            m_BeamDrawingPointCount = 1; m_BeamDrawingPoints.append(p);
        } else if (m_BeamDrawingPoints.size() >= 32) beamFlushDrawing();
    };
    if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) {
        if (event.button.which != SDL_TOUCH_MOUSEID && event.button.button == SDL_BUTTON_LEFT) {
            if (event.type == SDL_MOUSEBUTTONDOWN) {
                m_BeamDrawingStroke = QUuid::createUuid().toString(QUuid::WithoutBraces);
                m_BeamDrawingPointCount = 0; m_BeamDrawingPressed = true;
                point(event.button.x, event.button.y, true);
            } else {
                if (m_BeamDrawingPressed) point(event.button.x, event.button.y, true);
                m_BeamDrawingPressed = false; beamFlushDrawing();
            }
        }
        return true;
    }
    if (event.type == SDL_MOUSEMOTION) {
        if (m_BeamDrawingPressed && !(event.motion.state & SDL_BUTTON_LMASK)) {
            m_BeamDrawingPressed = false; beamFlushDrawing();
        }
        if (m_BeamDrawingPressed && event.motion.which != SDL_TOUCH_MOUSEID) point(event.motion.x, event.motion.y, false);
        return true;
    }
    if (event.type == SDL_FINGERDOWN) m_BeamOverlayInput.remember(event);
    return event.type == SDL_MOUSEWHEEL || event.type == SDL_FINGERDOWN || event.type == SDL_FINGERMOTION || event.type == SDL_FINGERUP;
}

void Session::setBeamViewOnly(bool viewOnly)
{
    m_BeamViewOnly = viewOnly || !m_BeamPipToken.isEmpty();
}

void Session::beamShowMessage(const QString& text, int durationMs)
{
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: %s", text.toUtf8().constData());
    if (!m_BeamPipToken.isEmpty()) return; // Keep small preview video clear of full session hints.

    // Beam messages are information, not the red connection warnings
    m_OverlayManager.setOverlayColor(Overlay::OverlayStatusUpdate, {0xF2, 0xF4, 0xF7, 0xFF});
    m_OverlayManager.updateOverlayText(Overlay::OverlayStatusUpdate, text.toUtf8().constData());
    m_OverlayManager.setOverlayState(Overlay::OverlayStatusUpdate, true);

    // Hide the message after a few seconds
    if (m_BeamMessageTimer != 0) {
        SDL_RemoveTimer(m_BeamMessageTimer);
    }
    m_BeamMessageUntil = SDL_GetTicks() + durationMs;
    m_BeamMessageTimer = SDL_AddTimer(durationMs, [](Uint32, void* generation) -> Uint32 {
        SDL_Event event = {}; event.type = SDL_USEREVENT; event.user.code = SDL_CODE_BEAM_HIDE_MESSAGE;
        event.user.data2 = generation; SDL_PushEvent(&event);
        return 0;
    }, (void*)(uintptr_t)m_BeamGeneration);
}

QVector<NvApp> Session::beamDisplays()
{
    QReadLocker lock(&m_Computer->lock);
    return m_Computer->appList;
}

void Session::beamSwitchDisplay(int number)
{
    const QVector<NvApp> displays = beamDisplays();

    for (int i = 0; i < displays.size(); i++) {
        const NvApp& display = displays.at(i);
        // Servers that send no numbers: the list order
        const int displayNumber = display.beamNumber > 0 ? display.beamNumber : i + 1;
        if (!display.beamVirtual && displayNumber == number) {
            beamSwitchToApp(display.id, QString("Экран %1").arg(number));
            return;
        }
    }

    beamShowMessage(QString("Экрана %1 нет").arg(number));
}

void Session::beamSwitchToApp(int appId, const QString& label, bool pipInternal)
{
    if (m_BeamPipSwap.busy() && !pipInternal) { beamShowMessage("Дождитесь обмена экранов"); return; }
    m_BeamPendingSwitchLabel = label;
    if (const int next = m_BeamScreenSwitch.request(appId, m_BeamDisplayAppId)) beamStartDisplaySwitch(next, label);
}

class BeamDisplaySwitchThread : public QThread {
public:
    BeamDisplaySwitchThread(NvComputer* computer, int id, uint32_t generation, QString title, QString channel, bool restart = false)
        : appId(id), restream(restart), label(std::move(title)), m_Computer(computer), m_Generation(generation), m_Channel(std::move(channel)) { setObjectName("Beam Display Switch"); }
    int appId;
    bool restream;
    QString label, error;
    qint64 elapsed = 0;
    void run() override {
        QElapsedTimer timer; timer.start();
        try {
            NvHTTP http(m_Computer); http.setBeamChannel(m_Channel); http.setCancelableRequests(true);
            if (restream) {
                // Check before tearing down this window's decoder and connection.
                const QString info = http.getServerInfo(NvHTTP::NVLL_NONE, true);
                if (NvHTTP::getXmlString(info, "BeamActiveSessions").toInt() > 1)
                    error = "Для перехода на виртуальный экран сначала закройте остальные окна сеанса";
            } else http.beamSwitchDisplay(appId);
        } catch (const GfeHttpResponseException& e) { error = e.toQString(); }
          catch (const QtNetworkReplyException& e) { error = e.toQString(); }
        elapsed = timer.elapsed();
        SDL_Event event = {}; event.type = SDL_USEREVENT; event.user.code = SDL_CODE_BEAM_SWITCH_DONE;
        event.user.data2 = (void*)(uintptr_t)m_Generation; SDL_PushEvent(&event);
    }
private:
    NvComputer* m_Computer;
    uint32_t m_Generation;
    QString m_Channel;
};

void Session::beamStartDisplaySwitch(int appId, const QString& label)
{
    beamSetDrawing(false);
    m_BeamDrawing.reset();

    // The virtual screen streams at its own size and refresh rate: going to or from it
    // starts the stream again in this window. Between ordinary screens the capture just
    // switches (a screen of another size is scaled into the stream).
    const QVector<NvApp> displays = beamDisplays();
    const NvApp* target = nullptr;
    bool currentVirtual = false;
    for (const NvApp& app : displays) {
        if (app.id == appId) {
            target = &app;
        }
        if (app.id == m_BeamDisplayAppId) {
            currentVirtual = app.beamVirtual;
        }
    }
    if (target == nullptr) { beamShowMessage("Экран больше недоступен"); beamPipSwitchFinished(appId, false); beamFinishDisplaySwitch(); return; }
    m_BeamDisplaySwitchThread = new BeamDisplaySwitchThread(m_Computer, appId, m_BeamGeneration, label, m_BeamChannel,
                                                          target->beamVirtual || currentVirtual);
    m_BeamDisplaySwitchThread->start();
}

void Session::beamDisplaySwitchFinished()
{
    auto task = static_cast<BeamDisplaySwitchThread*>(m_BeamDisplaySwitchThread);
    if (!task) return;
    task->wait();
    if (task->restream && task->error.isEmpty()) {
        const int appId = task->appId;
        const QString label = task->label;
        delete task; m_BeamDisplaySwitchThread = nullptr;
        for (const NvApp& display : beamDisplays()) {
            if (display.id == appId) { beamRestream(display, label); return; }
        }
        beamShowMessage("Экран больше недоступен"); beamFinishDisplaySwitch(); return;
    }
    if (task->error.isEmpty()) {
        m_BeamDisplayAppId = task->appId;
        beamRenderBar(); beamShowMessage(task->label);
    } else beamShowMessage(task->error);
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: display switch acknowledgement %lld ms, success %d", (long long)task->elapsed, task->error.isEmpty());
    const int completedApp = task->appId;
    const bool success = task->error.isEmpty();
    delete task; m_BeamDisplaySwitchThread = nullptr;
    beamFinishDisplaySwitch();
    beamPipSwitchFinished(completedApp, success);
}

void Session::beamFinishDisplaySwitch()
{
    if (const int next = m_BeamScreenSwitch.finish(m_BeamDisplayAppId)) beamStartDisplaySwitch(next, m_BeamPendingSwitchLabel);
}

void Session::beamStopDisplaySwitch()
{
    m_BeamScreenSwitch.close();
    if (!m_BeamDisplaySwitchThread) return;
    m_BeamDisplaySwitchThread->requestInterruption(); m_BeamDisplaySwitchThread->wait();
    delete m_BeamDisplaySwitchThread; m_BeamDisplaySwitchThread = nullptr;
}

void Session::beamRefreshCurrentDisplay()
{
    // New servers report this window's channel; legacy servers report shared capture.
    QThreadPool::globalInstance()->start(new BeamControlTask(m_Computer, [generation=m_BeamGeneration](NvHTTP& http) {
        const QString serverInfo = http.getServerInfo(NvHTTP::NVLL_NONE, true);
        const int appId = NvHTTP::getXmlString(serverInfo, "BeamDisplay").toInt();
        if (appId != 0) {
            pushBeamDisplayChanged(appId, generation);
        }
    }, QString(), true));
}

float Session::beamUiScale()
{
    float dpi = 0;
    const int display = SDL_GetWindowDisplayIndex(m_Window);
    if (display >= 0 && SDL_GetDisplayDPI(display, nullptr, &dpi, nullptr) == 0 && dpi > 0) {
        return SDL_clamp(dpi / 96.0f, 1.0f, 3.0f);
    }
    return 1.0f;
}

void Session::beamToggleBar()
{
    if (beamCompactMode()) {
        if (m_BeamCompactHidden) {
            m_BeamCompactHidden = false;
            m_BeamCompactLastActive = SDL_GetTicks();
            // Relative game input hides/locks the local pointer. Release it
            // while the panel is open, just as the classic menu does.
            if (SDL_GetRelativeMouseMode()) {
                m_InputHandler->raiseAllInputs();
                m_InputHandler->setCaptureActive(false);
                m_BeamCompactRestoreCapture = true;
            }
            SDL_ShowCursor(SDL_ENABLE);
        } else {
            m_BeamCompactHidden = true;
            m_BeamMenu = BeamMenu::Root;
            m_BeamBarHover = -1;
            if (m_BeamCompactRestoreCapture) {
                if (!m_BeamViewOnly && !m_BeamDrawingActive && (SDL_GetWindowFlags(m_Window) & SDL_WINDOW_INPUT_FOCUS))
                    m_InputHandler->setCaptureActive(true);
                m_BeamCompactRestoreCapture = false;
            }
        }
        beamRenderBar(true);
        return;
    }
    if (m_BeamBarShown) {
        beamHideBar();
    }
    else {
        beamShowBar(true);
    }
}

void Session::beamShowBar(bool pinned)
{
    Q_UNUSED(pinned);
    if (beamCompactMode()) {
        if (m_BeamCompactHidden) { beamToggleBar(); beamRefreshCurrentDisplay(); return; }
        m_BeamCompactHidden = false;
        m_BeamCompactLastActive = SDL_GetTicks();
        beamRenderBar(true);
        beamRefreshCurrentDisplay();
        return;
    }
    if (m_BeamBarShown) return;
    // Release keys/buttons already held at the host before switching to local UI.
    m_InputHandler->raiseAllInputs();
    m_BeamBarRestoreCapture = m_InputHandler->isCaptureActive();
    m_InputHandler->setCaptureActive(false);
    SDL_ShowCursor(SDL_ENABLE);
    m_BeamBarShown = true;
    if (m_BeamPip) m_BeamPip->setVisible(false); // Native video must not cover session controls.
    m_BeamBarHover = -1;
    m_BeamBarScrollRow = 0;
    beamRenderBar();
    beamRefreshCurrentDisplay();
}

void Session::beamHideBar(bool restoreCapture)
{
    if (beamCompactMode()) {
        // The compact panel stays on screen; only its popup is a menu.
        m_BeamMenu = BeamMenu::Root;
        m_BeamBarHover = -1;
        m_BeamBarScrollRow = 0;
        beamRenderBar(true);
        return;
    }
    m_BeamBarShown = false;
    if (m_BeamPip) m_BeamPip->setVisible(true);
    m_BeamMenu = BeamMenu::Root;
    m_BeamBarHover = -1;
    if (m_BeamBarRestoreCapture) {
        m_BeamBarRestoreCapture = false;
        if (restoreCapture && !m_BeamViewOnly) m_InputHandler->setCaptureActive(true);
    }
    if (restoreCapture) beamRenderBar();
    else m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamBar, nullptr);
}

QVector<BeamBar::Button> Session::beamSubmenuRows()
{
    auto make = [](int action, const QString& label, int icon, int panel = 0) {
        BeamBar::Button b;
        b.action = action; b.label = label; b.icon = icon; b.panel = panel;
        return b;
    };
    QVector<BeamBar::Button> sub;
    if (m_BeamMenu == BeamMenu::Audio) {
        sub.append(make(BeamBar::ActionVolume, QString("Громкость: %1%").arg(m_BeamAudioVolume.load()), BeamBar::IconSound));
        sub.last().sliderValue = m_BeamAudioVolume.load();
        sub.last().enabled = !m_BeamAuxiliaryWindow;
        sub.append(make(BeamBar::ActionAudio, m_BeamAudioMuted.load() ? "Включить звук" : "Выключить звук",
                        m_BeamAudioMuted.load() ? BeamBar::IconSoundOff : BeamBar::IconSound));
        sub.last().enabled = !m_BeamAuxiliaryWindow;
    }
    if (m_BeamMenu == BeamMenu::Diagnostics) {
        sub.append(make(BeamBar::ActionStats, "Статистика на экране", BeamBar::IconStats));
        sub.last().active = m_OverlayManager.isOverlayEnabled(Overlay::OverlayDebug);
        sub.last().shortcut = "Ctrl+Alt+Shift+S";
        sub.append(make(BeamBar::ActionSaveDiagnostics, "Сохранить отчёт", BeamBar::IconStats));
    }
    if (m_BeamMenu == BeamMenu::Drawing) {
        sub.append(make(BeamBar::ActionDrawingToggle, m_BeamDrawingActive ? "Закончить рисование" : "Рисовать", BeamBar::IconPen));
        sub.last().active = m_BeamDrawingActive;
        sub.append(make(BeamBar::ActionDrawingTool,
                        QString("Инструмент: %1").arg(m_Preferences->beamDrawingTool == 1 ? "Ластик" : "Перо"),
                        m_Preferences->beamDrawingTool == 1 ? BeamBar::IconEraser : BeamBar::IconPen));
        sub.last().active = m_Preferences->beamDrawingTool == 1;
        sub.append(make(BeamBar::ActionDrawingYellow, "Жёлтый", BeamBar::IconPen)); sub.last().active = m_BeamDrawingColor == 0xffca28;
        sub.append(make(BeamBar::ActionDrawingRed, "Красный", BeamBar::IconPen)); sub.last().active = m_BeamDrawingColor == 0xff5252;
        sub.append(make(BeamBar::ActionDrawingBlue, "Синий", BeamBar::IconPen)); sub.last().active = m_BeamDrawingColor == 0x40c4ff;
        sub.append(make(BeamBar::ActionDrawingGreen, "Зелёный", BeamBar::IconPen)); sub.last().active = m_BeamDrawingColor == 0x69f0ae;
        sub.append(make(BeamBar::ActionDrawingWidth, QString("Толщина: %1 пикс.").arg(m_BeamDrawingWidth), BeamBar::IconPen));
        sub.append(make(BeamBar::ActionDrawingOpacity,
                        QString("Непрозрачность: %1%").arg(m_Preferences->beamDrawingOpacity), BeamBar::IconPen));
        sub.append(make(BeamBar::ActionDrawingLifetime,
                        QString("Исчезают через %1 с").arg(m_Preferences->beamDrawingLifetime), BeamBar::IconStats));
        sub.append(make(BeamBar::ActionDrawingClear, "Очистить мои рисунки", BeamBar::IconClose));
    }
    if (m_BeamMenu == BeamMenu::Overlay) {
        const bool compact = m_Preferences->beamOverlayMode == 1;
        sub.append(make(BeamBar::ActionOverlayMode,
                        compact ? "Классическая кнопка" : "Компактная панель", BeamBar::IconSettings));
        sub.append(make(BeamBar::ActionHide, compact ? "Скрыть панель" : "Скрыть кнопку Beam", BeamBar::IconHide));
        sub.last().separator = true;
    }
    if (m_BeamMenu == BeamMenu::Displays || m_BeamMenu == BeamMenu::Windows || m_BeamMenu == BeamMenu::Pip) {
        const QVector<NvApp> displays = beamDisplays();
        int physicalCount = 0;
        for (const auto& display : displays) if (!display.beamVirtual) ++physicalCount;
        const bool independent = !m_BeamChannel.isEmpty() && physicalCount > 1;
        const bool pip = m_BeamMenu == BeamMenu::Pip;
        if (m_BeamMenu == BeamMenu::Windows) sub.append(make(BeamBar::ActionMenuBack, "Экраны", BeamBar::IconBack));
        if (pip && m_BeamPip) {
            const bool ready = m_BeamPip->ready() && !m_BeamPipSwap.busy();
            sub.append(make(BeamBar::ActionSwapPip, "Обменять экран и миниатюру", BeamBar::IconSwap));
            sub.last().enabled = ready;
            sub.append(make(BeamBar::ActionDetachPip, "Миниатюру — отдельным окном", BeamBar::IconDetach));
            sub.last().enabled = ready;
            sub.append(make(BeamBar::ActionClosePip, "Выключить BeamPiP", BeamBar::IconClose));
            sub.last().separator = true;
        } else {
            for (int i = 0; i < displays.size(); ++i) {
                const auto& display = displays[i];
                const int number = display.beamNumber > 0 ? display.beamNumber : i + 1;
                const QString label = display.beamVirtual ? QString("Виртуальный экран") : QString("Экран %1").arg(number);
                if (m_BeamMenu == BeamMenu::Displays) {
                    sub.append(make(display.id, label, display.beamVirtual ? BeamBar::IconVirtualScreen : BeamBar::IconScreen));
                    sub.last().active = display.id == m_BeamDisplayAppId;
                    // Ctrl+Alt+Shift+F1..F12 switch screens in this window (see beamHandleBarEvent).
                    if (!display.beamVirtual && !m_BeamChannel.isEmpty() && number >= 1 && number <= 12)
                        sub.last().shortcut = QString("Ctrl+Alt+Shift+F%1").arg(number);
                }
                else if (!display.beamVirtual && display.id != m_BeamDisplayAppId) {
                    sub.append(make(pip ? BeamBar::ActionOpenPip : BeamBar::ActionOpenWindow,
                                    label + (pip ? " · миниатюра" : " · отдельное окно"),
                                    pip ? BeamBar::IconPip : BeamBar::IconWindow));
                    sub.last().targetAppId = display.id;
                }
            }
        }
        if (m_BeamMenu == BeamMenu::Displays && independent) {
            sub.append(make(BeamBar::ActionWindowMenu, "Открыть в отдельном окне", BeamBar::IconWindow));
            sub.last().submenu = true; sub.last().separator = true;
        }
    }
    return sub;
}

void Session::beamRenderBar(bool force)
{
    if (beamCompactMode()) {
        beamRenderCompact(force);
        return;
    }
    if (!m_BeamBarShown && m_BeamLauncherHidden) {
        m_BeamBarRect = {};
        m_BeamBarButtons.clear();
        if (m_OverlayManager.isOverlayEnabled(Overlay::OverlayBeamBar))
            m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamBar, nullptr);
        return;
    }
    int windowWidth, windowHeight;
    SDL_GetWindowSize(m_Window, &windowWidth, &windowHeight);
    if (windowWidth < 64 || windowHeight < 64) return;
    const float scale = beamUiScale();
    // Size and margin come from the "Кнопка Beam" settings; the corner is the session's own.
    const int buttonSize = BeamBar::launcherSize(scale, windowWidth, windowHeight, m_Preferences->beamOverlaySize);
    m_BeamOverlayDrag.marginPercent = m_Preferences->beamOverlayMargin;
    if (m_BeamOverlayLegacyPosition) {
        // Saved by an older client in pixels: attach it to the nearest corner once.
        m_BeamOverlayLegacyPosition = false;
        m_BeamOverlayDrag.snap(windowWidth, windowHeight, buttonSize);
        QSettings().setValue("beamoverlay/corner", (int)m_BeamOverlayDrag.corner);
    }
    // The launcher keeps its corner and margin; only a drag in progress moves freely.
    if (m_BeamOverlayDrag.pressed && m_BeamOverlayDrag.moved) m_BeamOverlayDrag.constrain(windowWidth, windowHeight, buttonSize);
    else m_BeamOverlayDrag.anchor(windowWidth, windowHeight, buttonSize);
    if (!force && !m_BeamBarShown && m_BeamBar != nullptr &&
        m_BeamBar->launcherUnchanged(buttonSize, m_BeamBarHover) &&
        m_OverlayManager.isOverlayEnabled(Overlay::OverlayBeamBar)) {
        m_BeamBarRect = {m_BeamOverlayDrag.position.x, m_BeamOverlayDrag.position.y, buttonSize, buttonSize};
        m_OverlayManager.setBeamPosition(m_BeamOverlayDrag.position);
        return;
    }
    if (m_BeamBar == nullptr) m_BeamBar = new BeamBar();
    if (!m_BeamBarShown) {
        SDL_Surface* surface = m_BeamBar->renderLauncher(buttonSize, m_BeamBarHover == 0);
        if (surface == nullptr) return;
        QVector<BeamBar::Button> launcher(1);
        launcher[0].action = BeamBar::ActionOpen; launcher[0].label = "Beam";
        launcher[0].rect = {0, 0, buttonSize, buttonSize};
        m_BeamBarRect = {m_BeamOverlayDrag.position.x, m_BeamOverlayDrag.position.y, buttonSize, buttonSize};
        m_BeamBarTile = m_BeamBarRect;
        m_OverlayManager.setBeamPosition(m_BeamOverlayDrag.position);
        m_BeamBarButtons = launcher;
        m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamBar, surface);
        return;
    }

    auto make = [](int action, const QString& label, int icon, int panel = 0) {
        BeamBar::Button b;
        b.action = action; b.label = label; b.icon = icon; b.panel = panel;
        return b;
    };
    const QVector<NvApp> displays = beamDisplays();
    int physicalCount = 0;
    for (const auto& display : displays) if (!display.beamVirtual) ++physicalCount;
    const bool independent = !m_BeamChannel.isEmpty() && physicalCount > 1;

    // Rows of the open submenu: a side panel next to its row, or (in small windows)
    // the whole menu with a back row.
    QVector<BeamBar::Button> sub = beamSubmenuRows();
    const SDL_Point launcher = m_BeamOverlayDrag.position;
    // Hovering a row opens its side panel only where the largest one fits beside the menu.
    m_BeamBarHoverOpens = BeamBar::sidePanelFits(scale, windowWidth, windowHeight, launcher, buttonSize,
                                                 SDL_max(beamDrawingAllowed() ? 9 : 3, (int)displays.size() + 2));
    const bool side = !sub.isEmpty() &&
        BeamBar::sidePanelFits(scale, windowWidth, windowHeight, launcher, buttonSize, sub.size());

    QVector<BeamBar::Button> buttons;
    if (sub.isEmpty() || side) {
        const bool fullscreen = SDL_GetWindowFlags(m_Window) & m_FullScreenFlag;
        bool control;
        { QReadLocker lock(&m_Computer->lock); control = m_Computer->beamControl; }
        buttons.append(make(BeamBar::ActionHide, m_BeamLauncherHidden ? "Показывать кнопку Beam" : "Скрыть кнопку",
                            m_BeamLauncherHidden ? BeamBar::IconShow : BeamBar::IconHide));
        buttons.append(make(BeamBar::ActionFullscreen, fullscreen ? "Оконный режим" : "На весь экран",
                            fullscreen ? BeamBar::IconWindowed : BeamBar::IconFullscreen));
        buttons.last().shortcut = "Ctrl+Alt+Shift+X";
        if (m_BeamAuxiliaryWindow) {
            buttons.append(make(BeamBar::ActionAudio, "Звук — в основном окне", BeamBar::IconSoundOff));
            buttons.last().enabled = false;
        } else {
            const bool muted = m_BeamAudioMuted.load();
            buttons.append(make(BeamBar::ActionAudio, muted ? "Звук [выкл]" : "Звук [вкл]",
                                muted ? BeamBar::IconSoundOff : BeamBar::IconSound));
        }
        buttons.append(make(BeamBar::ActionDisplaysMenu, "Экраны", BeamBar::IconScreens));
        buttons.last().submenu = true;
        buttons.last().open = side && (m_BeamMenu == BeamMenu::Displays || m_BeamMenu == BeamMenu::Windows);
        buttons.append(make(BeamBar::ActionPipMenu, "BeamPiP", BeamBar::IconPip));
        buttons.last().submenu = true; buttons.last().active = bool(m_BeamPip);
        buttons.last().enabled = BeamPipWindow::supported() && independent;
        buttons.last().open = side && m_BeamMenu == BeamMenu::Pip;
        buttons.append(make(BeamBar::ActionToggleMode, control ? "Только просмотр" : "Только просмотр · право пользователя",
                            m_BeamViewOnly ? BeamBar::IconViewOnly : BeamBar::IconControl));
        buttons.last().active = m_BeamViewOnly; buttons.last().enabled = control;
        buttons.last().shortcut = "Ctrl+Alt+Shift+O";
        buttons.append(make(BeamBar::ActionDiagnosticsMenu, "Диагностика", BeamBar::IconStats));
        buttons.last().submenu = true;
        buttons.last().open = side && m_BeamMenu == BeamMenu::Diagnostics;
        buttons.append(make(BeamBar::ActionOverlayMenu, "Оверлей", BeamBar::IconSettings));
        buttons.last().submenu = true;
        buttons.last().open = side && m_BeamMenu == BeamMenu::Overlay;
        if (beamDrawingAllowed()) {
            buttons.append(make(BeamBar::ActionDrawingMenu, "Рисование · экспериментально", BeamBar::IconPen));
            buttons.last().active = m_BeamDrawingActive;
            buttons.last().submenu = true; buttons.last().open = side && m_BeamMenu == BeamMenu::Drawing;
        }
        buttons.append(make(BeamBar::ActionDisconnect, "Отключиться", BeamBar::IconDisconnect));
        buttons.last().danger = true; buttons.last().separator = true;
        for (auto row : sub) { row.panel = 1; buttons.append(row); }
    } else {
        if (m_BeamMenu != BeamMenu::Windows) buttons.append(make(BeamBar::ActionMenuBack, "Назад", BeamBar::IconBack));
        buttons += sub;
    }
    // Keyboard: put the selection on the panel that was just opened or closed.
    if (m_BeamBarFocusAction != 0) {
        for (int i = 0; i < buttons.size(); ++i) {
            const bool match = m_BeamBarFocusAction == BeamBarFocusSide
                ? (buttons[i].panel == 1 || !side) && buttons[i].action != BeamBar::ActionMenuBack
                : buttons[i].action == m_BeamBarFocusAction;
            if (match && buttons[i].enabled) { m_BeamBarHover = i; break; }
        }
        m_BeamBarFocusAction = 0;
    }

    const QString caption = QString("%1 × %2 · %3 FPS").arg(m_StreamConfig.width)
                                .arg(m_StreamConfig.height).arg(m_StreamConfig.fps);
    SDL_Point origin = {};
    SDL_Rect tile = {};
    SDL_Surface* surface = m_BeamBar->renderMenu(buttons, m_BeamBarHover, scale, windowWidth, windowHeight,
        launcher, buttonSize, caption, "Ctrl+Alt+Shift+B", m_BeamBarScrollRow, origin, tile);
    if (surface == nullptr) return;
    m_BeamBarRect = {origin.x, origin.y, surface->w, surface->h};
    m_BeamBarTile = {origin.x + tile.x, origin.y + tile.y, tile.w, tile.h};
    m_OverlayManager.setBeamPosition(origin);
    m_BeamBarButtons = buttons;
    m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamBar, surface);
}

bool Session::beamCompactMode() const
{
    return m_Preferences->beamOverlayMode == 1;
}

void Session::beamRenderCompact(bool force)
{
    if (m_BeamCompactHidden) {
        m_BeamVolumeDragging = false;
        m_BeamCompactCloseAt = 0;
        m_BeamCompactSignature.clear();
        m_BeamBarRect = {};
        m_BeamBarButtons.clear();
        m_BeamCompactBody = {};
        m_BeamCompactPopup = {};
        m_BeamCompactHovered = false;
        m_BeamCompactPrimaryCount = 0;
        m_BeamCompactPopupOwner = -1;
        if (m_OverlayManager.isOverlayEnabled(Overlay::OverlayBeamBar))
            m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamBar, nullptr);
        return;
    }
    int windowWidth, windowHeight;
    SDL_GetWindowSize(m_Window, &windowWidth, &windowHeight);
    if (windowWidth < 64 || windowHeight < 64) return;
    const float scale = beamUiScale();
    const bool fullscreen = SDL_GetWindowFlags(m_Window) & m_FullScreenFlag;
    bool control;
    { QReadLocker lock(&m_Computer->lock); control = m_Computer->beamControl; }
    const QVector<NvApp> displays = beamDisplays();
    int physicalCount = 0;
    for (const auto& display : displays) if (!display.beamVirtual) ++physicalCount;
    const bool independent = !m_BeamChannel.isEmpty() && physicalCount > 1;

    auto make = [](int action, const QString& label, int icon) {
        BeamBar::Button b;
        b.action = action; b.label = label; b.icon = icon;
        return b;
    };
    QVector<BeamBar::Button> primary;
    primary.append(make(BeamBar::ActionDisplaysMenu, "Экраны", BeamBar::IconScreens));
    primary.last().submenu = true;
    primary.append(make(BeamBar::ActionPipMenu, "BeamPiP", BeamBar::IconPip));
    primary.last().submenu = true; primary.last().active = bool(m_BeamPip);
    primary.last().enabled = BeamPipWindow::supported() && independent;
    primary.append(make(BeamBar::ActionFullscreen, fullscreen ? "Оконный режим" : "На весь экран",
                        fullscreen ? BeamBar::IconWindowed : BeamBar::IconFullscreen));
    if (m_BeamAuxiliaryWindow) {
        primary.append(make(BeamBar::ActionAudio, "Звук — в основном окне", BeamBar::IconSoundOff));
        primary.last().enabled = false;
    } else {
        const bool muted = m_BeamAudioMuted.load();
        primary.append(make(BeamBar::ActionAudio, muted ? "Звук [выкл]" : "Звук [вкл]",
                            muted ? BeamBar::IconSoundOff : BeamBar::IconSound));
        primary.last().active = !muted && m_BeamAudioVolume.load() > 0;
    }
    primary.append(make(BeamBar::ActionToggleMode, control ? "Только просмотр" : "Только просмотр · право пользователя",
                        m_BeamViewOnly ? BeamBar::IconViewOnly : BeamBar::IconControl));
    primary.last().active = m_BeamViewOnly; primary.last().enabled = control;
    primary.append(make(BeamBar::ActionDiagnosticsMenu, "Диагностика", BeamBar::IconStats));
    primary.last().submenu = true;
    if (beamDrawingAllowed()) {
        primary.append(make(BeamBar::ActionDrawingMenu, "Рисование · экспериментально", BeamBar::IconPen));
        primary.last().active = m_BeamDrawingActive;
        primary.last().submenu = true;
    }
    primary.append(make(BeamBar::ActionOverlayMenu, "Оверлей", BeamBar::IconSettings));
    primary.last().submenu = true;
    primary.append(make(BeamBar::ActionDisconnect, "Отключиться", BeamBar::IconDisconnect));
    primary.last().danger = true; primary.last().separator = true;

    auto menuForAction = [](int action) {
        switch (action) {
        case BeamBar::ActionAudio: return BeamMenu::Audio;
        case BeamBar::ActionDisplaysMenu: return BeamMenu::Displays;
        case BeamBar::ActionPipMenu: return BeamMenu::Pip;
        case BeamBar::ActionDiagnosticsMenu: return BeamMenu::Diagnostics;
        case BeamBar::ActionDrawingMenu: return BeamMenu::Drawing;
        case BeamBar::ActionOverlayMenu: return BeamMenu::Overlay;
        default: return BeamMenu::Root;
        }
    };
    int owner = -1;
    if (m_BeamMenu != BeamMenu::Root) {
        const BeamMenu wanted = m_BeamMenu == BeamMenu::Windows ? BeamMenu::Displays : m_BeamMenu;
        for (int i = 0; i < primary.size(); ++i) {
            if (menuForAction(primary[i].action) == wanted) { owner = i; break; }
        }
    }
    if (owner < 0) m_BeamMenu = BeamMenu::Root;
    QVector<BeamBar::Button> buttons = primary;
    if (owner >= 0) buttons += beamSubmenuRows();
    m_BeamCompactPrimaryCount = primary.size();
    m_BeamCompactPopupOwner = owner;

    // Reuse the surface only while everything it shows is the same: rows and their state
    // (labels, sound, view-only, drawing tool...), hover, popup, scroll, placement and window.
    QByteArray signature;
    {
        QDataStream out(&signature, QIODevice::WriteOnly);
        out << windowWidth << windowHeight << fullscreen << scale << m_BeamBarHover << owner << m_BeamBarScrollRow
            << m_Preferences->beamCompactOpacity << m_Preferences->beamCompactPosition
            << m_Preferences->beamCompactAutoSize << m_Preferences->beamCompactSize << m_Preferences->beamCompactMargin;
        for (const auto& b : buttons)
            out << b.action << b.targetAppId << b.label << b.shortcut << b.icon << b.active << b.enabled
                << b.submenu << b.danger << b.separator << b.panel << b.sliderValue;
    }
    if (!force && signature == m_BeamCompactSignature && m_BeamBar != nullptr &&
        m_OverlayManager.isOverlayEnabled(Overlay::OverlayBeamBar)) return;

    SDL_Point origin = {};
    SDL_Rect body = {};
    SDL_Rect popup = {};
    int scroll = m_BeamBarScrollRow;
    if (m_BeamBar == nullptr) m_BeamBar = new BeamBar();
    SDL_Surface* surface = m_BeamBar->renderCompact(buttons, primary.size(), m_BeamBarHover, owner,
        scale, windowWidth, windowHeight, m_Preferences->beamCompactPosition == 1, scroll, origin, body, popup,
        m_Preferences->beamCompactOpacity / 100.0f, m_Preferences->beamCompactPosition,
        m_Preferences->beamCompactAutoSize, m_Preferences->beamCompactSize, m_Preferences->beamCompactMargin);
    if (surface == nullptr) return;
    m_BeamCompactSignature = signature;
    m_BeamBarScrollRow = scroll;
    m_BeamBarRect = {origin.x, origin.y, surface->w, surface->h};
    m_BeamCompactBody = {origin.x + body.x, origin.y + body.y, body.w, body.h};
    m_BeamCompactPopup = {origin.x + popup.x, origin.y + popup.y, popup.w, popup.h};
    m_BeamBarTile = {};
    m_OverlayManager.setBeamPosition(origin);
    m_BeamBarButtons = buttons;
    m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamBar, surface);
}

void Session::beamSetVolume(int percent)
{
    if (m_BeamAuxiliaryWindow) return;
    percent = SDL_clamp(percent, 0, 100);
    if (m_BeamAudioVolume.load(std::memory_order_relaxed) == percent &&
        m_BeamAudioMuted.load(std::memory_order_relaxed) == (percent == 0)) return;
    m_BeamAudioVolume.store(percent, std::memory_order_relaxed);
    m_BeamAudioMuted.store(percent == 0, std::memory_order_relaxed);
    beamRenderBar();
}

void Session::beamPollCompact()
{
    if (m_BeamCompactCloseAt && SDL_TICKS_PASSED(SDL_GetTicks(), m_BeamCompactCloseAt)) {
        m_BeamCompactCloseAt = 0;
        if (beamCompactMode() && !m_BeamCompactHidden && !m_BeamVolumeDragging) {
            m_BeamMenu = BeamMenu::Root; m_BeamBarHover = -1; m_BeamBarScrollRow = 0;
            beamRenderBar();
        }
    }
}

bool Session::beamCompactHandleEvent(const SDL_Event& event)
{
    if (!beamCompactMode()) return false;
    const Uint32 now = SDL_GetTicks();
    // A hidden panel takes no input; only Ctrl+Alt+Shift+B (or the menu) brings it back.
    if (m_BeamCompactHidden) return m_BeamOverlayInput.consumeTail(event);
    auto inRect = [](const SDL_Rect& r, int x, int y) {
        return r.w > 0 && r.h > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
    };
    auto inSurface = [&](int x, int y) { return inRect(m_BeamBarRect, x, y); };
    auto inControls = [&](int x, int y) {
        return inRect(m_BeamCompactBody, x, y) || inRect(m_BeamCompactPopup, x, y);
    };
    auto menuForAction = [](int action) {
        switch (action) {
        case BeamBar::ActionAudio: return BeamMenu::Audio;
        case BeamBar::ActionDisplaysMenu: return BeamMenu::Displays;
        case BeamBar::ActionPipMenu: return BeamMenu::Pip;
        case BeamBar::ActionDiagnosticsMenu: return BeamMenu::Diagnostics;
        case BeamBar::ActionDrawingMenu: return BeamMenu::Drawing;
        case BeamBar::ActionOverlayMenu: return BeamMenu::Overlay;
        default: return BeamMenu::Root;
        }
    };
    auto closePopup = [&]() {
        m_BeamMenu = BeamMenu::Root; m_BeamBarHover = -1; m_BeamBarScrollRow = 0;
        beamRenderBar(true);
    };
    auto press = [&](int x, int y, bool activate) {
        // Claim the whole gesture, including its release after the overlay closes.
        m_BeamOverlayInput.remember(event);
        if (!inControls(x, y)) {
            beamToggleBar();
            return true;
        }
        if (activate) {
            m_BeamCompactCloseAt = 0;
            m_BeamCompactLastActive = now;
            const int hit = BeamBar::hitTest(m_BeamBarButtons, x - m_BeamBarRect.x, y - m_BeamBarRect.y);
            if (hit >= 0 && m_BeamBarButtons[hit].action == BeamBar::ActionVolume && m_BeamBarButtons[hit].enabled) {
                const auto& r = m_BeamBarButtons[hit].rect;
                m_BeamVolumeRect = {m_BeamBarRect.x+r.x, m_BeamBarRect.y+r.y, r.w, r.h};
                m_BeamVolumeDragging = true;
                m_BeamVolumeTouch = event.type == SDL_FINGERDOWN;
                m_BeamVolumeFinger = m_BeamVolumeTouch ? event.tfinger.fingerId : 0;
                beamSetVolume(BeamCompactLayout::sliderValue(x, m_BeamVolumeRect.x, m_BeamVolumeRect.w));
                return true;
            }
            if (hit >= 0 && hit < m_BeamCompactPrimaryCount && m_BeamBarButtons[hit].submenu) {
                if (!m_BeamBarButtons[hit].enabled) return true;
                const BeamMenu target = menuForAction(m_BeamBarButtons[hit].action);
                const bool open = m_BeamMenu == target || (target == BeamMenu::Displays && m_BeamMenu == BeamMenu::Windows);
                m_BeamMenu = open ? BeamMenu::Root : target;
                m_BeamBarHover = hit; m_BeamBarScrollRow = 0;
                beamRenderBar(true);
            }
            else if (hit >= 0) beamBarActivate(hit);
            else if (m_BeamMenu != BeamMenu::Root) closePopup();
        }
        return true;
    };
    // Keep a slider drag local even outside the popup; its release must not
    // reach the remote desktop. No renderer/device is reopened for a gain change.
    if (m_BeamVolumeDragging) {
        if (!m_BeamVolumeTouch && event.type == SDL_MOUSEMOTION) {
            beamSetVolume(BeamCompactLayout::sliderValue(event.motion.x, m_BeamVolumeRect.x, m_BeamVolumeRect.w));
            return true;
        }
        if (m_BeamVolumeTouch && event.type == SDL_FINGERMOTION && event.tfinger.fingerId == m_BeamVolumeFinger) {
            int width, height; SDL_GetWindowSize(m_Window, &width, &height);
            beamSetVolume(BeamCompactLayout::sliderValue(int(event.tfinger.x*width), m_BeamVolumeRect.x, m_BeamVolumeRect.w));
            return true;
        }
        if ((!m_BeamVolumeTouch && event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT) ||
            (m_BeamVolumeTouch && event.type == SDL_FINGERUP && event.tfinger.fingerId == m_BeamVolumeFinger)) {
            m_BeamVolumeDragging = false;
            int x = m_BeamVolumeTouch ? 0 : event.button.x;
            int y = m_BeamVolumeTouch ? 0 : event.button.y;
            if (m_BeamVolumeTouch) {
                int width, height; SDL_GetWindowSize(m_Window, &width, &height);
                x = int(event.tfinger.x*width); y = int(event.tfinger.y*height);
            }
            if (!inSurface(x, y)) {
                m_BeamCompactHovered = false;
                m_BeamCompactCloseAt = now+300;
            }
        }
    }
    if (m_BeamOverlayInput.consumeTail(event)) return true;
    switch (event.type) {
    case SDL_MOUSEMOTION:
    {
        if (event.motion.which == SDL_TOUCH_MOUSEID || SDL_GetRelativeMouseMode()) return false;
        if (inSurface(event.motion.x, event.motion.y)) {
            m_BeamCompactCloseAt = 0;
            m_BeamCompactHovered = true; m_BeamCompactLastActive = now;
            const int hover = BeamBar::hitTest(m_BeamBarButtons, event.motion.x - m_BeamBarRect.x,
                                               event.motion.y - m_BeamBarRect.y);
            // Only a change of the hovered button redraws; skipping one would leave a stale highlight.
            if (hover != m_BeamBarHover) {
                m_BeamBarHover = hover;
                if (hover >= 0 && hover < m_BeamCompactPrimaryCount && m_BeamBarButtons[hover].enabled &&
                    (m_BeamBarButtons[hover].submenu || m_BeamBarButtons[hover].action == BeamBar::ActionAudio)) {
                    m_BeamMenu = menuForAction(m_BeamBarButtons[hover].action);
                    m_BeamBarScrollRow = 0;
                }
                beamRenderBar();
            }
            SDL_ShowCursor(SDL_ENABLE);
            return true;
        }
        if (m_BeamCompactHovered) {
            m_BeamCompactHovered = false; m_BeamCompactLastActive = now;
            if (m_BeamMenu != BeamMenu::Root) m_BeamCompactCloseAt = now + 300;
            if (m_BeamBarHover != -1) { m_BeamBarHover = -1; beamRenderBar(); }
        }
        return false;
    }
    case SDL_MOUSEBUTTONDOWN:
        if (event.button.which == SDL_TOUCH_MOUSEID || SDL_GetRelativeMouseMode()) return false;
        return press(event.button.x, event.button.y, event.button.button == SDL_BUTTON_LEFT);
    case SDL_MOUSEBUTTONUP:
        if (event.button.which == SDL_TOUCH_MOUSEID) return false;
        return inSurface(event.button.x, event.button.y) || m_BeamMenu != BeamMenu::Root;
    case SDL_FINGERDOWN:
    {
        int width, height;
        SDL_GetWindowSize(m_Window, &width, &height);
        return press((int)(event.tfinger.x * width), (int)(event.tfinger.y * height), true);
    }
    case SDL_MOUSEWHEEL:
        if (m_BeamMenu != BeamMenu::Root) {
            int mouseX, mouseY;
            SDL_GetMouseState(&mouseX, &mouseY);
            if (inSurface(mouseX, mouseY)) {
                const int direction = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1;
                if (m_BeamMenu == BeamMenu::Audio) {
                    beamSetVolume(m_BeamAudioVolume.load() + 5*event.wheel.y*direction);
                    return true;
                }
                m_BeamBarScrollRow = SDL_max(0, m_BeamBarScrollRow - event.wheel.y * direction);
                m_BeamBarHover = -1; m_BeamCompactLastActive = now; beamRenderBar(); return true;
            }
        }
        return false;
    case SDL_KEYDOWN:
    {
        // Keys belong to the panel only while its popup is open or the pointer rests on it;
        // otherwise they go to the remote desktop. A consumed press keeps its release here.
        int mouseX, mouseY;
        SDL_GetMouseState(&mouseX, &mouseY);
        if (m_BeamMenu == BeamMenu::Root && !inSurface(mouseX, mouseY)) return false;
        // Ctrl+Alt+Shift combinations, such as the one that puts the panel away, reach the input handler.
        if ((event.key.keysym.mod & KMOD_CTRL) && (event.key.keysym.mod & KMOD_ALT) &&
            (event.key.keysym.mod & KMOD_SHIFT)) return false;
        const SDL_Scancode key = event.key.keysym.scancode;
        m_BeamCompactCloseAt = 0;
        if (m_BeamMenu == BeamMenu::Audio && (key == SDL_SCANCODE_LEFT || key == SDL_SCANCODE_RIGHT ||
                                             key == SDL_SCANCODE_UP || key == SDL_SCANCODE_DOWN)) {
            m_BeamOverlayInput.remember(event);
            beamSetVolume(m_BeamAudioVolume.load() + ((key == SDL_SCANCODE_LEFT || key == SDL_SCANCODE_DOWN) ? -5 : 5));
            return true;
        }
        if (key == SDL_SCANCODE_ESCAPE) {
            m_BeamOverlayInput.remember(event);
            if (m_BeamMenu != BeamMenu::Root) closePopup();
            else beamToggleBar();
            return true;
        }
        if (key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_SPACE) {
            m_BeamOverlayInput.remember(event);
            if (m_BeamBarHover >= 0 && m_BeamBarHover < m_BeamBarButtons.size()) beamBarActivate(m_BeamBarHover);
            return true;
        }
        if (key == SDL_SCANCODE_LEFT || key == SDL_SCANCODE_RIGHT || key == SDL_SCANCODE_TAB ||
            key == SDL_SCANCODE_UP || key == SDL_SCANCODE_DOWN) {
            m_BeamOverlayInput.remember(event);
            const int count = m_BeamBarButtons.size();
            if (count > 0) {
                const int direction = key == SDL_SCANCODE_LEFT || key == SDL_SCANCODE_UP ||
                    (key == SDL_SCANCODE_TAB && (event.key.keysym.mod & KMOD_SHIFT)) ? -1 : 1;
                int next = m_BeamBarHover < 0 ? (direction > 0 ? -1 : 0) : m_BeamBarHover;
                const int first = (m_BeamMenu != BeamMenu::Root) ? m_BeamCompactPrimaryCount : 0;
                const int last = (m_BeamMenu != BeamMenu::Root) ? count : m_BeamCompactPrimaryCount;
                if (last <= first) next = 0;
                else {
                    for (int i = 0; i < count; ++i) {
                        next = first + ((next - first + direction + (last - first)) % (last - first));
                        if (m_BeamBarButtons[next].enabled && m_BeamBarButtons[next].rect.h > 0) break;
                    }
                }
                m_BeamBarHover = next; m_BeamCompactLastActive = now; beamRenderBar();
            }
            return true;
        }
        // Other keys go to the remote desktop unless a popup, like a menu, holds the keyboard.
        if (m_BeamMenu == BeamMenu::Root) return false;
        m_BeamOverlayInput.remember(event);
        return true;
    }
    case SDL_TEXTINPUT:
        return m_BeamMenu != BeamMenu::Root;
    case SDL_WINDOWEVENT:
        if (event.window.windowID != SDL_GetWindowID(m_Window)) return false;
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) beamToggleBar();
        else if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) beamRenderBar(true);
        else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) beamRenderBar();
        return false;
    }
    return false;
}

bool Session::beamDisplayShortcut(const SDL_Event& event)
{
    // F-key display shortcuts must stay in this window, rather than switching
    // the legacy shared capture used by a different Moonlight connection.
    if (m_BeamChannel.isEmpty() || event.type != SDL_KEYDOWN || event.key.repeat ||
        !((event.key.keysym.scancode >= SDL_SCANCODE_F1 && event.key.keysym.scancode <= SDL_SCANCODE_F12) ||
          event.key.keysym.scancode == SDL_SCANCODE_F13) ||
        !(event.key.keysym.mod & KMOD_CTRL) || !(event.key.keysym.mod & KMOD_ALT) || !(event.key.keysym.mod & KMOD_SHIFT)) {
        return false;
    }
    m_BeamOverlayInput.remember(event);
    m_InputHandler->raiseAllKeys();
    beamSwitchDisplay(event.key.keysym.scancode == SDL_SCANCODE_F13 ? 13 : event.key.keysym.scancode - SDL_SCANCODE_F1 + 1);
    return true;
}

/** Opens the side panel of a submenu row the pointer rests on (desktop menu behaviour). */
void Session::beamHoverSubmenu(int index)
{
    if (m_BeamBarHoverOpens && index >= 0 && index < m_BeamBarButtons.size()) {
        const BeamBar::Button& row = m_BeamBarButtons[index];
        if (row.submenu && row.panel == 0 && row.enabled && !row.open) {
            if (row.action == BeamBar::ActionDisplaysMenu) m_BeamMenu = BeamMenu::Displays;
            else if (row.action == BeamBar::ActionPipMenu) m_BeamMenu = BeamMenu::Pip;
            else if (row.action == BeamBar::ActionDiagnosticsMenu) m_BeamMenu = BeamMenu::Diagnostics;
            else if (row.action == BeamBar::ActionDrawingMenu) m_BeamMenu = BeamMenu::Drawing;
            else if (row.action == BeamBar::ActionOverlayMenu) m_BeamMenu = BeamMenu::Overlay;
        }
    }
    beamRenderBar(); // also redraws the hover highlight
}

void Session::beamBarActivate(int index)
{
    if (index < 0 || index >= m_BeamBarButtons.size() || !m_BeamBarButtons[index].enabled) return;
    const BeamBar::Button button = m_BeamBarButtons[index];
    switch (button.action) {
    case BeamBar::ActionOpen: beamShowBar(true); return;
    case BeamBar::ActionMenuBack:
        m_BeamMenu = m_BeamMenu == BeamMenu::Windows ? BeamMenu::Displays : BeamMenu::Root;
        m_BeamBarHover = -1; m_BeamBarScrollRow = 0; beamRenderBar(); return;
    case BeamBar::ActionDisplaysMenu: m_BeamMenu = BeamMenu::Displays; break;
    case BeamBar::ActionWindowMenu: m_BeamMenu = BeamMenu::Windows; break;
    case BeamBar::ActionPipMenu: m_BeamMenu = BeamMenu::Pip; break;
    case BeamBar::ActionDiagnosticsMenu: m_BeamMenu = BeamMenu::Diagnostics; break;
    case BeamBar::ActionDrawingMenu: m_BeamMenu = BeamMenu::Drawing; break;
    case BeamBar::ActionOverlayMenu: m_BeamMenu = BeamMenu::Overlay; break;
    case BeamBar::ActionOverlayMode:
    {
        if (beamCompactMode() && !m_BeamCompactHidden) beamToggleBar();
        m_Preferences->beamOverlayMode = m_Preferences->beamOverlayMode == 1 ? 0 : 1;
        QSettings().setValue("beamoverlay/mode", m_Preferences->beamOverlayMode);
        m_BeamMenu = BeamMenu::Root; m_BeamBarHover = -1; m_BeamBarScrollRow = 0;
        m_BeamBarShown = false;
        m_BeamVolumeDragging = false; m_BeamCompactCloseAt = 0;
        if (beamCompactMode()) {
            // Chosen from the open menu: show the panel now; the shortcut puts it away.
            m_BeamCompactHidden = false;
            m_BeamCompactLastActive = SDL_GetTicks();
            m_BeamCompactRestoreCapture = m_BeamBarRestoreCapture;
            m_BeamBarRestoreCapture = false;
        }
        beamRenderBar(true); return;
    }
    case BeamBar::ActionDrawingToggle:
        beamSetDrawing(!m_BeamDrawingActive); beamHideBar(false); beamRenderBar(true); return;
    case BeamBar::ActionDrawingClear:
        if (beamDrawingAllowed()) {
            if (!m_BeamDrawing) { m_BeamDrawing.reset(new BeamDrawing(m_Computer, m_BeamChannel)); m_BeamDrawing->start(); }
            m_BeamDrawing->enqueue(QJsonObject {{"clear", true}}); m_BeamDrawingPoints.clear(); m_BeamDrawingPressed = false;
        }
        beamRenderBar(); return;
    case BeamBar::ActionDrawingTool:
        m_Preferences->beamDrawingTool = m_Preferences->beamDrawingTool == 1 ? 0 : 1;
        QSettings().setValue("beamdrawing/tool", m_Preferences->beamDrawingTool);
        beamRenderBar(); return;
    case BeamBar::ActionDrawingOpacity:
    {
        const int values[] = {20, 40, 60, 80, 100};
        int next = 100;
        for (int value : values) if (value > m_Preferences->beamDrawingOpacity) { next = value; break; }
        m_Preferences->beamDrawingOpacity = next;
        QSettings().setValue("beamdrawing/opacity", next);
        beamRenderBar(); return;
    }
    case BeamBar::ActionDrawingLifetime:
    {
        const int values[] = {1, 2, 5, 10, 30, 60};
        int next = 1;
        for (int value : values) if (value > m_Preferences->beamDrawingLifetime) { next = value; break; }
        m_Preferences->beamDrawingLifetime = next;
        QSettings().setValue("beamdrawing/lifetime", next);
        beamRenderBar(); return;
    }
    case BeamBar::ActionDrawingYellow:
        m_BeamDrawingColor = 0xffca28; m_Preferences->beamDrawingColor = m_BeamDrawingColor;
        QSettings().setValue("beamdrawing/color", m_BeamDrawingColor); beamRenderBar(); return;
    case BeamBar::ActionDrawingRed:
        m_BeamDrawingColor = 0xff5252; m_Preferences->beamDrawingColor = m_BeamDrawingColor;
        QSettings().setValue("beamdrawing/color", m_BeamDrawingColor); beamRenderBar(); return;
    case BeamBar::ActionDrawingBlue:
        m_BeamDrawingColor = 0x40c4ff; m_Preferences->beamDrawingColor = m_BeamDrawingColor;
        QSettings().setValue("beamdrawing/color", m_BeamDrawingColor); beamRenderBar(); return;
    case BeamBar::ActionDrawingGreen:
        m_BeamDrawingColor = 0x69f0ae; m_Preferences->beamDrawingColor = m_BeamDrawingColor;
        QSettings().setValue("beamdrawing/color", m_BeamDrawingColor); beamRenderBar(); return;
    case BeamBar::ActionDrawingWidth:
        m_BeamDrawingWidth = m_BeamDrawingWidth == 2 ? 4 : m_BeamDrawingWidth == 4 ? 8 : 2;
        m_Preferences->beamDrawingWidth = m_BeamDrawingWidth;
        QSettings().setValue("beamdrawing/width", m_BeamDrawingWidth);
        beamRenderBar(); return;
    case BeamBar::ActionSaveDiagnostics:
        beamShowMessage(m_BeamDiagnostics.save("manual") ? QString("Отчёт сохраняется: %1").arg(BeamDiagnosticReport::directory()) : QString("Отчёт пока недоступен. Попробуйте через несколько секунд"), 7000);
        beamHideBar(); return;
    case BeamBar::ActionSwapPip:
        if (m_BeamPip) m_BeamPip->requestSwap(); beamHideBar(false); return;
    case BeamBar::ActionOpenPip:
        beamOpenDisplayWindow(button.targetAppId, true); return;
    case BeamBar::ActionClosePip:
        if (m_BeamPip) m_BeamPip->close(); beamHideBar(); return;
    case BeamBar::ActionDetachPip:
        if (m_BeamPip && !m_BeamPipSwap.busy()) m_BeamPip->detach(); beamHideBar(); return;
    case BeamBar::ActionOpenWindow:
        beamOpenDisplayWindow(button.targetAppId); return;
    case BeamBar::ActionToggleMode: beamToggleViewOnly(); beamRenderBar(); return;
    case BeamBar::ActionClose: beamHideBar(); return;
    case BeamBar::ActionStats:
        m_OverlayManager.setOverlayState(Overlay::OverlayDebug,
            !m_OverlayManager.isOverlayEnabled(Overlay::OverlayDebug));
        beamRenderBar(); return;
    case BeamBar::ActionAudio:
        if (!m_BeamAuxiliaryWindow) {
            if (m_BeamAudioMuted.load() && m_BeamAudioVolume.load() == 0) m_BeamAudioVolume.store(100);
            m_BeamAudioMuted.store(!m_BeamAudioMuted.load());
        }
        beamRenderBar(); return;
    case BeamBar::ActionVolume: return; // Slider input is handled locally, never as a display/app ID.
    case BeamBar::ActionFullscreen:
        beamHideBar(); toggleFullscreen(); return;
    case BeamBar::ActionHide:
        if (beamCompactMode()) {
            beamToggleBar(); return;
        }
        m_BeamLauncherHidden = !m_BeamLauncherHidden;
        beamHideBar(); return;
    case BeamBar::ActionDisconnect:
    {
        // Disconnect this connection only; do not quit the shared host desktop.
        m_BeamDisconnectOnly = true;
        SDL_Event quit = {}; quit.type = SDL_QUIT;
        SDL_PushEvent(&quit); return;
    }
    default: beamHideBar(); beamSwitchToApp(button.action, button.label); return;
    }
    m_BeamBarHover = -1; m_BeamBarScrollRow = 0; beamRenderBar();
}

void Session::beamOpenDisplayWindow(int appId, bool pip)
{
    if (m_BeamChannel.isEmpty()) { beamShowMessage("Обновите сервер для независимых окон"); return; }
    if (pip && (m_BeamPip || !BeamPipWindow::supported())) return;
    const auto displays = beamDisplays();
    const auto it = std::find_if(displays.begin(), displays.end(), [appId](const NvApp& app) { return app.id == appId && !app.beamVirtual; });
    if (it == displays.end()) { beamShowMessage("Экран больше недоступен"); return; }
    QProcess worker;
    worker.setProgram(QCoreApplication::applicationFilePath());
    worker.setWorkingDirectory(QDir::currentPath()); // Preserve the same portable profile, if used.
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove("BEAM_PIP_TOKEN"); // A detached PiP must not pass its old mailbox to a new window.
    environment.insert("BEAM_AUXILIARY_WINDOW", "1");
    environment.insert("BEAM_PARENT_CHANNEL", m_BeamParentChannel.isEmpty() ? m_BeamChannel : m_BeamParentChannel);
    QString host;
    { QReadLocker lock(&m_Computer->lock); host = m_Computer->uuid; }
    environment.insert("BEAM_AUXILIARY_HOST", host);
    if (pip) {
        // Native preview windows require composited fullscreen, never exclusive scanout.
        if (m_FullScreenFlag == SDL_WINDOW_FULLSCREEN) {
            const bool fullscreen = SDL_GetWindowFlags(m_Window) & SDL_WINDOW_FULLSCREEN;
            if (fullscreen) toggleFullscreen();
            m_BeamPipFullscreenFlag = m_FullScreenFlag;
            m_FullScreenFlag = SDL_WINDOW_FULLSCREEN_DESKTOP;
            if (fullscreen) toggleFullscreen();
        }
        const QString token = QUuid::createUuid().toRfc4122().toHex();
        m_BeamPip = BeamPipWindow::create(m_Window, token.toStdString());
        if (!m_BeamPip) { beamPipEnded(); beamShowMessage("Не удалось создать мини-экран"); return; }
        environment.insert("BEAM_PIP_TOKEN", token);
    }
    worker.setProcessEnvironment(environment);
    QStringList args {"stream", host, it->name,
        "--display-mode", "windowed", "--no-quit-after", "--no-background-gamepad",
        "--resolution", pip ? "960x540" : QString("%1x%2").arg(m_StreamConfig.width).arg(m_StreamConfig.height),
        "--fps", QString::number(pip ? 30 : m_StreamConfig.fps),
        "--bitrate", QString::number(pip ? 3000 : m_StreamConfig.bitrate)};
    args << (!pip && m_Preferences->enableVsync ? "--vsync" : "--no-vsync")
         << (!pip && m_Preferences->framePacing ? "--frame-pacing" : "--no-frame-pacing")
         << (!pip && m_Preferences->enableHdr ? "--hdr" : "--no-hdr")
         << (!pip && m_Preferences->enableYUV444 ? "--yuv444" : "--no-yuv444");
    if (m_BeamViewOnly || pip) args << "--view-only";
    worker.setArguments(args);
    qint64 pid = 0;
    if (!worker.startDetached(&pid)) {
        if (pip) beamPipEnded();
        beamShowMessage("Не удалось открыть окно экрана"); return;
    }
    if (pip) m_BeamPip->setProcessId(static_cast<uint32_t>(pid));
    beamHideBar(!pip);
    beamShowMessage(pip ? "BeamPiP: нажмите для обмена · потяните за пределы сеанса для отдельного окна"
                       : "Открываю второй экран · звук в новом окне выключен", 6000);
}

void Session::beamPipEnded()
{
    m_BeamPip.reset(); m_BeamPipSwap.cancel(); m_BeamPipChildSerial = 0;
    if (m_BeamPipFullscreenFlag) {
        const bool fullscreen = SDL_GetWindowFlags(m_Window) & SDL_WINDOW_FULLSCREEN;
        if (fullscreen) toggleFullscreen();
        m_FullScreenFlag = m_BeamPipFullscreenFlag; m_BeamPipFullscreenFlag = 0;
        if (fullscreen) toggleFullscreen();
    }
    beamRenderBar();
}

void Session::beamPipSwitchFinished(int appId, bool success)
{
    if (!m_BeamPip) return;
    if (!m_BeamPip->isOwner() && m_BeamPipChildSerial) {
        m_BeamPip->publishScreen(m_BeamDisplayAppId);
        m_BeamPip->acknowledge(m_BeamPipChildSerial, success);
        m_BeamPipChildSerial = 0;
    } else if (const int miniTarget = m_BeamPipSwap.mainFinished(appId, success)) {
        m_BeamPipSwap.command(m_BeamPip->switchScreen(miniTarget));
    }
}

void Session::beamPollPip()
{
    if (m_BeamPipMode.awaiting() && !m_BeamPip && m_BeamPipToken.isEmpty()) {
        const auto displays = beamDisplays();
        if (const int target = m_BeamPipMode.take(m_VideoDecoder && !m_BeamRestreamThread && !m_BeamScreenSwitch.busy(),
                                                !m_BeamChannel.isEmpty(), m_App.beamVirtual, m_BeamDisplayAppId, displays))
            beamOpenDisplayWindow(target, true);
    }
    if (!m_BeamPipToken.isEmpty() && !m_BeamPipAttachAttempted && m_VideoDecoder) {
        m_BeamPipAttachAttempted = true;
        m_BeamPip = BeamPipWindow::attach(m_Window, m_BeamPipToken.toStdString());
        if (!m_BeamPip) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Beam PiP: parent unavailable or attach failed");
            SDL_Event quit{}; quit.type = SDL_QUIT; SDL_PushEvent(&quit); return;
        }
    }
    if (!m_BeamPip) return;
    if (!m_BeamPip->isOwner()) m_BeamPip->publishScreen(m_BeamDisplayAppId);
    const bool detachingPreview = m_BeamPip->detachPending();
    if (detachingPreview) {
        // Window style/size changes must not race a transparent-source Present.
        // Stop only this helper's renderer before restoring its ordinary window.
        SDL_LockMutex(m_DecoderLock);
        delete m_VideoDecoder; m_VideoDecoder = nullptr;
        SDL_UnlockMutex(m_DecoderLock);
    }
    const auto update = m_BeamPip->poll();
    if (update.ended || update.detached) {
        const bool child = !m_BeamPip->isOwner();
        if (child && !update.detached) {
            SDL_Event quit{}; quit.type = SDL_QUIT; SDL_PushEvent(&quit);
        }
        if (child && update.detached) {
            m_BeamPipToken.clear(); m_BeamLauncherHidden = !m_Preferences->beamOverlayButton;
            flushWindowEvents();
            SDL_Event reset{}; reset.type = SDL_RENDER_DEVICE_RESET; SDL_PushEvent(&reset);
        }
        beamPipEnded(); return;
    }
    if (!m_BeamPip->isOwner()) {
        if (update.commandSerial) {
            bool allowed = false;
            for (const auto& app : beamDisplays()) if (app.id == update.commandApp && !app.beamVirtual) allowed = true;
            if (!allowed || m_BeamScreenSwitch.busy()) m_BeamPip->acknowledge(update.commandSerial, false);
            else if (update.commandApp == m_BeamDisplayAppId) m_BeamPip->acknowledge(update.commandSerial, true);
            else {
                m_BeamPipChildSerial = update.commandSerial;
                beamSwitchToApp(update.commandApp, "Мини-экран", true);
            }
        }
        return;
    }
    if (update.drop && !m_BeamPipSwap.busy()) {
        m_BeamPip->detach(update.drop);
        return;
    }
    const auto swapped = m_BeamPipSwap.miniFinished(update.ackSerial, update.ackSuccess);
    if (swapped.completed) {
        if (swapped.rollback) {
            beamSwitchToApp(swapped.rollback, "Возврат основного экрана", true);
            beamShowMessage("Не удалось обменять экраны: проверьте доступ к монитору");
        } else beamShowMessage("Экраны поменялись местами");
    } else if (m_BeamPipSwap.expired(SDL_GetTicks())) {
        // A stalled helper must never lock the main session's controls indefinitely.
        m_BeamPipSwap.cancel(); m_BeamPip->close();
        beamShowMessage("Мини-экран не ответил; основной сеанс продолжает работу");
    }
    if (update.swap && !m_BeamPipSwap.busy() && m_BeamPip->ready() && !m_BeamScreenSwitch.busy() && !m_BeamRestreamThread) {
        const int mini = m_BeamPip->screen();
        bool mainAllowed = false, miniAllowed = false;
        for (const auto& app : beamDisplays()) if (!app.beamVirtual) {
            mainAllowed |= app.id == m_BeamDisplayAppId; miniAllowed |= app.id == mini;
        }
        if (mainAllowed && miniAllowed && m_BeamPipSwap.begin(m_BeamDisplayAppId, mini, SDL_GetTicks())) {
            beamSwitchToApp(mini, "Основной экран", true);
        }
    }
}

bool Session::beamBarHandleEvent(const SDL_Event& event)
{
    // The compact panel has its own handling; it shares only the display shortcuts.
    if (beamCompactMode()) return beamDisplayShortcut(event) || beamCompactHandleEvent(event);
    // Dragging keeps all movement and its closing release in this window.
    if (m_BeamOverlayDrag.pressed && event.type == SDL_MOUSEMOTION) {
        m_BeamOverlayDrag.move(event.motion.x, event.motion.y, SDL_max(4, (int)(6 * beamUiScale())));
        if (m_BeamOverlayDrag.moved) {
            int width, height;
            SDL_GetWindowSize(m_Window, &width, &height);
            m_BeamOverlayDrag.constrain(width, height, m_BeamBarRect.w);
            m_BeamBarRect.x = m_BeamOverlayDrag.position.x;
            m_BeamBarRect.y = m_BeamOverlayDrag.position.y;
            // Renderers sample the latest position at frame time. Keep the
            // existing image/texture while dragging, even with a 1000 Hz mouse.
            m_OverlayManager.setBeamPosition(m_BeamOverlayDrag.position);
        }
        return true;
    }
    if (m_BeamOverlayDrag.pressed && event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT) {
        const bool click = m_BeamOverlayDrag.finish();
        m_BeamOverlayInput.consumeTail(event);
        SDL_CaptureMouse(SDL_FALSE);
        if (click && event.button.x >= m_BeamBarRect.x && event.button.x < m_BeamBarRect.x + m_BeamBarRect.w &&
            event.button.y >= m_BeamBarRect.y && event.button.y < m_BeamBarRect.y + m_BeamBarRect.h) {
            beamShowBar(true);
        }
        else if (m_BeamOverlayDrag.moved) {
            // A drag ends at the nearest window corner.
            int width, height;
            SDL_GetWindowSize(m_Window, &width, &height);
            m_BeamOverlayDrag.snap(width, height, m_BeamBarRect.w);
            m_BeamBarRect.x = m_BeamOverlayDrag.position.x;
            m_BeamBarRect.y = m_BeamOverlayDrag.position.y;
            m_OverlayManager.setBeamPosition(m_BeamOverlayDrag.position);
            QSettings settings;
            settings.setValue("beamoverlay/corner", (int)m_BeamOverlayDrag.corner);
        }
        return true;
    }
    // Handle complete gestures locally, including releases after the menu closed.
    if (m_BeamOverlayInput.consumeTail(event)) return true;
    if (beamDisplayShortcut(event)) return true;
    auto inBar = [this](int x, int y) {
        return x >= m_BeamBarRect.x && x < m_BeamBarRect.x + m_BeamBarRect.w &&
               y >= m_BeamBarRect.y && y < m_BeamBarRect.y + m_BeamBarRect.h;
    };
    auto click = [&](int x, int y) {
        if (inBar(x, y)) {
            m_BeamOverlayInput.remember(event);
            if (!m_BeamBarShown && event.type == SDL_MOUSEBUTTONDOWN) {
                m_BeamOverlayDrag.begin(x, y);
                SDL_CaptureMouse(SDL_TRUE);
            }
            else {
                const int hit = BeamBar::hitTest(m_BeamBarButtons, x - m_BeamBarRect.x, y - m_BeamBarRect.y);
                if (m_BeamBarShown && hit < 0) beamHideBar();
                else beamBarActivate(hit);
            }
            return true;
        }
        if (m_BeamBarShown) {
            m_BeamOverlayInput.remember(event);
            beamHideBar(); return true;
        }
        return false;
    };
    switch (event.type) {
    case SDL_MOUSEMOTION:
        if (event.motion.which == SDL_TOUCH_MOUSEID || SDL_GetRelativeMouseMode()) return m_BeamBarShown;
        if (inBar(event.motion.x, event.motion.y)) {
            const int hover = BeamBar::hitTest(m_BeamBarButtons, event.motion.x - m_BeamBarRect.x, event.motion.y - m_BeamBarRect.y);
            if (hover != m_BeamBarHover) {
                m_BeamBarHover = hover;
                if (m_BeamBarShown && hover >= 0 && m_BeamBarButtons[hover].submenu) beamHoverSubmenu(hover);
                else beamRenderBar();
            }
            SDL_ShowCursor(SDL_ENABLE); return true;
        }
        if (m_BeamBarHover != -1) { m_BeamBarHover = -1; beamRenderBar(); }
        return m_BeamBarShown;
    case SDL_MOUSEBUTTONDOWN:
        if (event.button.which == SDL_TOUCH_MOUSEID || SDL_GetRelativeMouseMode()) return m_BeamBarShown;
        if (event.button.button == SDL_BUTTON_LEFT) return click(event.button.x, event.button.y);
        if (m_BeamBarShown || inBar(event.button.x, event.button.y)) {
            m_BeamOverlayInput.remember(event); return true;
        }
        return false;
    case SDL_MOUSEBUTTONUP: return m_BeamBarShown;
    case SDL_MOUSEWHEEL:
        if (m_BeamBarShown) {
            const int direction = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1;
            m_BeamBarScrollRow = SDL_max(0, m_BeamBarScrollRow - event.wheel.y * direction);
            m_BeamBarHover = -1; beamRenderBar(); return true;
        }
        return false;
    case SDL_FINGERDOWN:
    {
        int w, h; SDL_GetWindowSize(m_Window, &w, &h);
        return click((int)(event.tfinger.x * w), (int)(event.tfinger.y * h));
    }
    case SDL_FINGERMOTION:
    case SDL_FINGERUP: return m_BeamBarShown;
    case SDL_KEYDOWN:
    case SDL_KEYUP:
        if (!m_BeamBarShown) return false;
        m_BeamOverlayInput.remember(event);
        if (event.type == SDL_KEYDOWN && !event.key.repeat) {
            const SDL_Scancode key = event.key.keysym.scancode;
            const SDL_Keymod mod = (SDL_Keymod)event.key.keysym.mod;
            if ((key == SDL_SCANCODE_ESCAPE || key == SDL_SCANCODE_LEFT) && m_BeamMenu != BeamMenu::Root) {
                const bool windows = m_BeamMenu == BeamMenu::Windows;
                const int parent = windows ? BeamBar::ActionWindowMenu
                    : m_BeamMenu == BeamMenu::Pip ? BeamBar::ActionPipMenu
                    : m_BeamMenu == BeamMenu::Diagnostics ? BeamBar::ActionDiagnosticsMenu
                    : m_BeamMenu == BeamMenu::Drawing ? BeamBar::ActionDrawingMenu
                    : m_BeamMenu == BeamMenu::Overlay ? BeamBar::ActionOverlayMenu : BeamBar::ActionDisplaysMenu;
                m_BeamMenu = windows ? BeamMenu::Displays : BeamMenu::Root;
                m_BeamBarHover = -1; m_BeamBarScrollRow = 0;
                m_BeamBarFocusAction = windows ? BeamBarFocusSide : parent;
                beamRenderBar();
            }
            else if (key == SDL_SCANCODE_RIGHT || ((key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_SPACE) &&
                     m_BeamBarHover >= 0 && m_BeamBarHover < m_BeamBarButtons.size() && m_BeamBarButtons[m_BeamBarHover].submenu)) {
                if (m_BeamBarHover >= 0 && m_BeamBarHover < m_BeamBarButtons.size() && m_BeamBarButtons[m_BeamBarHover].submenu) {
                    m_BeamBarFocusAction = BeamBarFocusSide;
                    const int hover = m_BeamBarHover;
                    beamBarActivate(hover);
                }
            }
            else if (key == SDL_SCANCODE_ESCAPE || (key == SDL_SCANCODE_B &&
                (mod & KMOD_CTRL) && (mod & KMOD_ALT) && (mod & KMOD_SHIFT))) {
                beamHideBar();
            }
            else if (key >= SDL_SCANCODE_1 && key <= SDL_SCANCODE_9) {
                const int number = key - SDL_SCANCODE_1 + 1;
                if (m_BeamMenu == BeamMenu::Windows || (m_BeamMenu == BeamMenu::Pip && !m_BeamPip)) {
                    for (const auto &display : beamDisplays()) {
                        if (!display.beamVirtual && display.beamNumber == number && display.id != m_BeamDisplayAppId) {
                            beamOpenDisplayWindow(display.id, m_BeamMenu == BeamMenu::Pip); break;
                        }
                    }
                } else if (m_BeamMenu == BeamMenu::Root || m_BeamMenu == BeamMenu::Displays) { beamHideBar(); beamSwitchDisplay(number); }
            }
            else if (key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_SPACE) beamBarActivate(m_BeamBarHover);
            else if (key == SDL_SCANCODE_DOWN || key == SDL_SCANCODE_UP || key == SDL_SCANCODE_TAB) {
                const int direction = key == SDL_SCANCODE_UP || (key == SDL_SCANCODE_TAB && (mod & KMOD_SHIFT)) ? -1 : 1;
                int next = m_BeamBarHover < 0 ? (direction > 0 ? -1 : 0) : m_BeamBarHover;
                // Stay within the panel that has the selection (the side panel if it is open).
                int panel = 0;
                for (const auto& b : m_BeamBarButtons) if (b.panel == 1) panel = 1;
                if (m_BeamBarHover >= 0 && m_BeamBarHover < m_BeamBarButtons.size()) panel = m_BeamBarButtons[m_BeamBarHover].panel;
                for (int i = 0; i < m_BeamBarButtons.size(); i++) {
                    next = (next + direction + m_BeamBarButtons.size()) % m_BeamBarButtons.size();
                    if (m_BeamBarButtons[next].enabled && m_BeamBarButtons[next].panel == panel) break;
                }
                m_BeamBarHover = next;
                if (next < m_BeamBarScrollRow) m_BeamBarScrollRow = next;
                else if (m_BeamBarButtons[next].rect.h == 0) m_BeamBarScrollRow = next;
                beamRenderBar();
            }
        }
        return true;
    case SDL_TEXTINPUT: return m_BeamBarShown;
    case SDL_WINDOWEVENT:
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            m_BeamOverlayDrag.pressed = false;
            SDL_CaptureMouse(SDL_FALSE);
            beamHideBar(false);
        }
        else if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) beamRenderBar(true);
        else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) beamRenderBar();
        return false;
    }
    return false;
}

void Session::beamToggleViewOnly()
{
    if (m_BeamPip && !m_BeamPip->isOwner()) return;
    const bool viewOnly = !m_BeamViewOnly;
    if (!viewOnly && !m_Computer->beamControl) {
        beamShowMessage("У вас только просмотр: управление не разрешено");
        return;
    }

    m_BeamViewOnly = viewOnly;
    if (m_InputHandler != nullptr) {
        m_InputHandler->setGamepadAllowed(beamGamepadAllowed());
        m_InputHandler->setViewOnly(viewOnly);
    }
    QThreadPool::globalInstance()->start(new BeamControlTask(m_Computer, [viewOnly](NvHTTP& http) {
        http.beamSetViewOnly(viewOnly);
    }, viewOnly ? "Только просмотр: ввод не передаётся" : "Управление включено"));
}

Session::~Session()
{
    beamStopPreDecoderDrain();
    m_BeamNetwork->stop();
    // NB: This may not get destroyed for a long time! Don't put any non-trivial cleanup here.
    // Use Session::exec() or DeferredSessionCleanupTask instead.

    SDL_DestroyMutex(m_DecoderLock);
}

bool Session::initialize(QQuickWindow* qtWindow)
{
    m_BeamDesktopProfile = m_Preferences->getBeamMode() == StreamingPreferences::BM_WORK;
    QElapsedTimer preparationTimer;
    preparationTimer.start();
    m_QtWindow = qtWindow;
    // Beam: test decoders already proven on this exact system need not be created again
    m_BeamDecoderCache = BeamDecoderCacheStore::load();
    m_BeamDecoderCacheUsed = m_BeamDecoderVerified = false;

#ifdef Q_OS_DARWIN
    if (qEnvironmentVariableIntValue("I_WANT_BUGGY_FULLSCREEN") == 0) {
        // If we have a notch and the user specified one of the two native display modes
        // (notched or notchless), override the fullscreen mode to ensure it works as expected.
        // - SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES=0 will place the video underneath the notch
        // - SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES=1 will place the video below the notch
        bool shouldUseFullScreenSpaces = m_Preferences->windowMode != StreamingPreferences::WM_FULLSCREEN;
        SDL_DisplayMode desktopMode;
        SDL_Rect safeArea;
        for (int displayIndex = 0; StreamUtils::getNativeDesktopMode(displayIndex, &desktopMode, &safeArea); displayIndex++) {
            // Check if this display has a notch (safeArea != desktopMode)
            if (desktopMode.h != safeArea.h || desktopMode.w != safeArea.w) {
                // Check if we're trying to stream at the full native resolution (including notch)
                if (m_Preferences->width == desktopMode.w && m_Preferences->height == desktopMode.h) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Overriding default fullscreen mode for native fullscreen resolution");
                    shouldUseFullScreenSpaces = false;
                    break;
                }
                else if (m_Preferences->width == safeArea.w && m_Preferences->height == safeArea.h) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Overriding default fullscreen mode for native safe area resolution");
                    shouldUseFullScreenSpaces = true;
                    break;
                }
            }
        }

        // Using modesetting on modern versions of macOS is extremely unreliable
        // and leads to hangs, deadlocks, and other nasty stuff. The only time
        // people seem to use it is to get the full screen on notched Macs,
        // which setting SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES=1 also accomplishes
        // with much less headache.
        //
        // https://github.com/moonlight-stream/moonlight-qt/issues/973
        // https://github.com/moonlight-stream/moonlight-qt/issues/999
        // https://github.com/moonlight-stream/moonlight-qt/issues/1211
        // https://github.com/moonlight-stream/moonlight-qt/issues/1218
        SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES, shouldUseFullScreenSpaces ? "1" : "0");
    }
#endif

    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_InitSubSystem(SDL_INIT_VIDEO) failed: %s",
                     SDL_GetError());
        return false;
    }

    // Stop text input. SDL enables it by default
    // when we initialize the video subsystem, but this
    // causes an IME popup when certain keys are held down
    // on macOS.
    SDL_StopTextInput();

    LiInitializeStreamConfiguration(&m_StreamConfig);
    beamApplyStreamSize();

    int x, y, width, height;
    getWindowDimensions(x, y, width, height);

    // Create a hidden window to use for decoder initialization tests
    // Beam: with remembered probes the hidden test window is created on the first miss only
    SDL_Window* testWindow = nullptr;
    if (m_BeamDecoderCache) {
        SDL_StopTextInput(); // as createTestWindow() does before any window exists
    }
    else {
        testWindow = StreamUtils::createTestWindow();
        if (!testWindow) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to create window for hardware decode test: %s",
                         SDL_GetError());
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            return false;
        }
    }

    qInfo() << "Server GPU:" << m_Computer->gpuModel;
    qInfo() << "Server GFE version:" << m_Computer->gfeVersion;

    LiInitializeVideoCallbacks(&m_VideoCallbacks);
    m_VideoCallbacks.setup = drSetup;

#ifndef STEAM_LINK
    // Opt-in to all encryption features if we detect that the platform
    // has AES cryptography acceleration instructions and more than 2 cores.
    if (StreamUtils::hasFastAes() && SDL_GetCPUCount() > 2) {
        m_StreamConfig.encryptionFlags = ENCFLG_ALL;
    }
    else {
        // Enable audio encryption as long as we're not on Steam Link.
        // That hardware can hardly handle Opus decoding at all.
        m_StreamConfig.encryptionFlags = ENCFLG_AUDIO;
    }
#endif

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Video bitrate: %d kbps",
                m_StreamConfig.bitrate);

    RAND_bytes(reinterpret_cast<unsigned char*>(m_StreamConfig.remoteInputAesKey),
               sizeof(m_StreamConfig.remoteInputAesKey));

    // Only the first 4 bytes are populated in the RI key IV
    RAND_bytes(reinterpret_cast<unsigned char*>(m_StreamConfig.remoteInputAesIv), 4);

    switch (m_Preferences->audioConfig)
    {
    case StreamingPreferences::AC_STEREO:
        m_StreamConfig.audioConfiguration = AUDIO_CONFIGURATION_STEREO;
        break;
    case StreamingPreferences::AC_51_SURROUND:
        m_StreamConfig.audioConfiguration = AUDIO_CONFIGURATION_51_SURROUND;
        break;
    case StreamingPreferences::AC_71_SURROUND:
        m_StreamConfig.audioConfiguration = AUDIO_CONFIGURATION_71_SURROUND;
        break;
    }

    LiInitializeAudioCallbacks(&m_AudioCallbacks);
    m_AudioCallbacks.init = arInit;
    m_AudioCallbacks.cleanup = arCleanup;
    m_AudioCallbacks.decodeAndPlaySample = arDecodeAndPlaySample;
    m_AudioCallbacks.capabilities = getAudioRendererCapabilities(m_StreamConfig.audioConfiguration);
    if (m_BeamAuxiliaryWindow) {
        // Keep the original network protocol, but never open a second playback
        // endpoint or Opus decoder. This role survives PiP detach and restream.
        m_AudioCallbacks.init = [](int, const POPUS_MULTISTREAM_CONFIGURATION, void*, int) -> int { return 0; };
        m_AudioCallbacks.cleanup = []() {};
        m_AudioCallbacks.decodeAndPlaySample = [](char*, int) {};
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: auxiliary audio disabled; playback stays in the main window");
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Audio channel count: %d",
                CHANNEL_COUNT_FROM_AUDIO_CONFIGURATION(m_StreamConfig.audioConfiguration));
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Audio channel mask: %X",
                CHANNEL_MASK_FROM_AUDIO_CONFIGURATION(m_StreamConfig.audioConfiguration));

    // Start with all codecs and profiles in priority order
    m_SupportedVideoFormats.append(VIDEO_FORMAT_AV1_HIGH10_444);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_AV1_MAIN10);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H265_REXT10_444);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H265_MAIN10);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_AV1_HIGH8_444);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_AV1_MAIN8);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H265_REXT8_444);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H265);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H264_HIGH8_444);
    m_SupportedVideoFormats.append(VIDEO_FORMAT_H264);

    switch (m_Preferences->videoCodecConfig)
    {
    case StreamingPreferences::VCC_AUTO:
    {
        // Codecs are checked in order of ascending decode complexity to ensure
        // the the deprioritized list prefers lighter codecs for software decoding

        // H.264 is already the lowest priority codec, so we don't need to do
        // any probing for deprioritization for it here.

        auto hevcDA = getDecoderAvailability(testWindow,
                                             m_Preferences->videoDecoderSelection,
                                             m_Preferences->enableYUV444 ?
                                                 (m_Preferences->enableHdr ? VIDEO_FORMAT_H265_REXT10_444 : VIDEO_FORMAT_H265_REXT8_444) :
                                                 (m_Preferences->enableHdr ? VIDEO_FORMAT_H265_MAIN10 : VIDEO_FORMAT_H265),
                                             m_StreamConfig.width,
                                             m_StreamConfig.height,
                                             m_StreamConfig.fps);
        if (hevcDA == DecoderAvailability::None && m_Preferences->enableHdr) {
            // Remove all 10-bit HEVC profiles
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_H265 & VIDEO_FORMAT_MASK_10BIT);

            // Check if we have 10-bit AV1 support
            auto av1DA = getDecoderAvailability(testWindow,
                                                m_Preferences->videoDecoderSelection,
                                                m_Preferences->enableYUV444 ? VIDEO_FORMAT_AV1_HIGH10_444 : VIDEO_FORMAT_AV1_MAIN10,
                                                m_StreamConfig.width,
                                                m_StreamConfig.height,
                                                m_StreamConfig.fps);
            if (av1DA == DecoderAvailability::None) {
                // Remove all 10-bit AV1 profiles
                m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_AV1 & VIDEO_FORMAT_MASK_10BIT);

                // There are no available 10-bit profiles, so reprobe for 8-bit HEVC
                // and we'll proceed as normal for an SDR streaming scenario.
                SDL_assert(!(m_SupportedVideoFormats & VIDEO_FORMAT_MASK_10BIT));
                hevcDA = getDecoderAvailability(testWindow,
                                                m_Preferences->videoDecoderSelection,
                                                m_Preferences->enableYUV444 ? VIDEO_FORMAT_H265_REXT8_444 : VIDEO_FORMAT_H265,
                                                m_StreamConfig.width,
                                                m_StreamConfig.height,
                                                m_StreamConfig.fps);
            }
        }

        if (hevcDA != DecoderAvailability::Hardware) {
            // Deprioritize HEVC unless the user forced software decoding and enabled HDR.
            // We need HEVC in that case because we cannot support 10-bit content with H.264,
            // which would ordinarily be prioritized for software decoding performance.
            if (m_Preferences->videoDecoderSelection != StreamingPreferences::VDS_FORCE_SOFTWARE || !m_Preferences->enableHdr) {
                m_SupportedVideoFormats.deprioritizeByMask(VIDEO_FORMAT_MASK_H265);
            }
        }

        // Deprioritize AV1 unless we can't hardware decode HEVC, and have HDR enabled
        // or we're on Windows or a non-x86 Linux/BSD.
        //
        // Normally, we'd assume hardware that can't decode HEVC definitely can't decode
        // AV1 either, and we wouldn't even bother probing for AV1 support. However, some
        // Windows business systems have HEVC support disabled in firmware from the factory,
        // yet they can still decode AV1 in hardware. To avoid falling back to H.264 on
        // these systems, we don't deprioritize AV1. This firmware-based HEVC licensing
        // behavior seems to be unique to Windows, and Linux on the same system is able
        // to decode HEVC in hardware normally using VAAPI.
        // https://www.reddit.com/r/GeForceNOW/comments/1omsckt/psa_be_wary_of_purchasing_dell_computers_with/
        //
        // Some embedded Linux platforms have incomplete V4L2 decoding support which can
        // lead to unusual cases where a system might support H.264 and AV1 but not HEVC,
        // even if the underlying hardware supports all three. RK3588 is an example of
        // such a SoC. To handle this situation, we will also probe for AV1 if we're on
        // a non-x86 non-macOS UNIX system.
        //
        // We want to keep AV1 at the top of the list for HDR with software decoding
        // because dav1d is higher performance than FFmpeg's HEVC software decoder.
        if (hevcDA == DecoderAvailability::Hardware
#if !defined(Q_OS_WIN32) && (!(defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)) || defined(Q_PROCESSOR_X86))
            || !m_Preferences->enableHdr
#endif
            ) {
            m_SupportedVideoFormats.deprioritizeByMask(VIDEO_FORMAT_MASK_AV1);
        }
        else if (!m_Preferences->enableHdr &&
                   getDecoderAvailability(testWindow,
                                          m_Preferences->videoDecoderSelection,
                                          m_Preferences->enableYUV444 ? VIDEO_FORMAT_AV1_HIGH8_444 : VIDEO_FORMAT_AV1_MAIN8,
                                          m_StreamConfig.width,
                                          m_StreamConfig.height,
                                          m_StreamConfig.fps) != DecoderAvailability::Hardware) {
            m_SupportedVideoFormats.deprioritizeByMask(VIDEO_FORMAT_MASK_AV1);
        }

#ifdef Q_OS_DARWIN
        {
            // Prior to GFE 3.11, GFE did not allow us to constrain
            // the number of reference frames, so we have to fixup the SPS
            // to allow decoding via VideoToolbox on macOS. Since we don't
            // have fixup code for HEVC, just avoid it if GFE is too old.
            QVector<int> gfeVersion = NvHTTP::parseQuad(m_Computer->gfeVersion);
            if (gfeVersion.isEmpty() || // Very old versions don't have GfeVersion at all
                    gfeVersion[0] < 3 ||
                    (gfeVersion[0] == 3 && gfeVersion[1] < 11)) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Disabling HEVC on macOS due to old GFE version");
                m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_H265);
            }
        }
#endif
        break;
    }
    case StreamingPreferences::VCC_FORCE_H264:
        m_SupportedVideoFormats.removeByMask(~VIDEO_FORMAT_MASK_H264);
        break;
    case StreamingPreferences::VCC_FORCE_HEVC:
    case StreamingPreferences::VCC_FORCE_HEVC_HDR_DEPRECATED:
        m_SupportedVideoFormats.removeByMask(~VIDEO_FORMAT_MASK_H265);
        break;
    case StreamingPreferences::VCC_FORCE_AV1:
        // We'll try to fall back to HEVC first if AV1 fails. We'd rather not fall back
        // straight to H.264 if the user asked for AV1 and the host doesn't support it.
        m_SupportedVideoFormats.removeByMask(~(VIDEO_FORMAT_MASK_AV1 | VIDEO_FORMAT_MASK_H265));
        break;
    }

    // NB: Since deprioritization puts codecs in reverse order (at the bottom of the list),
    // we want to deprioritize for the most critical attributes last to ensure they are the
    // lowest priority codecs during server negotiation. Here we do that with YUV 4:4:4 and
    // HDR to ensure we never pick a codec profile that doesn't meet the user's requirement
    // if we can avoid it.

    // Mask off YUV 4:4:4 codecs if the option is not enabled
    if (!m_Preferences->enableYUV444) {
        m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_YUV444);
    }
    else {
        // Deprioritize YUV 4:2:0 codecs if the user wants YUV 4:4:4
        //
        // NB: Since this happens first before deprioritizing HDR, we will
        // pick a YUV 4:4:4 profile instead of a 10-bit profile if they
        // aren't both available together for any codec.
        m_SupportedVideoFormats.deprioritizeByMask(~VIDEO_FORMAT_MASK_YUV444);
    }

    // Mask off 10-bit codecs if HDR is not enabled
    if (!m_Preferences->enableHdr) {
        m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_10BIT);
    }
    else {
        // Deprioritize 8-bit codecs if HDR is enabled
        m_SupportedVideoFormats.deprioritizeByMask(~VIDEO_FORMAT_MASK_10BIT);
    }

    switch (m_Preferences->windowMode)
    {
    default:
        // Normally we'd default to fullscreen desktop when starting in windowed
        // mode, but in the case of a slow GPU, we want to use real fullscreen
        // to allow the display to assist with the video scaling work.
        if (WMUtils::isGpuSlow()) {
            m_FullScreenFlag = SDL_WINDOW_FULLSCREEN;
            break;
        }
        // Fall-through
    case StreamingPreferences::WM_FULLSCREEN_DESKTOP:
        // Only use full-screen desktop mode if we're running a desktop environment
        if (WMUtils::isRunningDesktopEnvironment()) {
            m_FullScreenFlag = SDL_WINDOW_FULLSCREEN_DESKTOP;
            break;
        }
        // Fall-through
    case StreamingPreferences::WM_FULLSCREEN:
#ifdef Q_OS_DARWIN
        if (qEnvironmentVariableIntValue("I_WANT_BUGGY_FULLSCREEN") == 0) {
            // Don't use "real" fullscreen on macOS by default. See comments above.
            m_FullScreenFlag = SDL_WINDOW_FULLSCREEN_DESKTOP;
        }
        else {
            m_FullScreenFlag = SDL_WINDOW_FULLSCREEN;
        }
#else
        m_FullScreenFlag = SDL_WINDOW_FULLSCREEN;
#endif
        break;
    }

#if !SDL_VERSION_ATLEAST(2, 0, 11)
    // HACK: Using a full-screen window breaks mouse capture on the Pi's LXDE
    // GUI environment. Force the session to use windowed mode (which won't
    // really matter anyway because the MMAL renderer always draws full-screen).
    if (qgetenv("DESKTOP_SESSION") == "LXDE-pi") {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Forcing windowed mode on LXDE-Pi");
        m_FullScreenFlag = 0;
    }
#endif

    // Check for validation errors/warnings and emit
    // signals for them, if appropriate
    const qint64 validationStart = preparationTimer.elapsed();
    bool ret = validateLaunch(testWindow);
    const qint64 validationEnd = preparationTimer.elapsed();

    if (ret) {
        // Video format is now locked in
        m_StreamConfig.supportedVideoFormats = m_SupportedVideoFormats.front();

        // Populate decoder-dependent properties.
        // Must be done after validateLaunch() since m_StreamConfig is finalized.
        ret = populateDecoderProperties(testWindow);
    }

    if (testWindow != nullptr) {
        SDL_DestroyWindow(testWindow);
    }
    if (m_BeamProbeWindow != nullptr) {
        SDL_DestroyWindow(m_BeamProbeWindow);
        m_BeamProbeWindow = nullptr;
    }
    if (m_BeamProbeWindowFailed) {
        // Same outcome as a failed upfront test window: no decoder can be probed.
        m_BeamProbeWindowFailed = false;
        ret = false;
    }

    if (m_BeamDecoderCache && ret) {
        BeamDecoderCacheStore::save(*m_BeamDecoderCache);
    }

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Beam: preparation %lld ms (codec selection %lld, validation %lld, decoder properties/cleanup %lld), success %d, remembered probes %d/%d",
                (long long)preparationTimer.elapsed(), (long long)validationStart,
                (long long)(validationEnd - validationStart),
                (long long)(preparationTimer.elapsed() - validationEnd), ret,
                m_BeamDecoderCache ? m_BeamDecoderCache->hits() : 0,
                m_BeamDecoderCache ? m_BeamDecoderCache->hits() + m_BeamDecoderCache->misses() : 0);

    if (!ret) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return false;
    }

    return true;
}

void Session::emitLaunchWarning(QString text)
{
    if (m_Preferences->configurationWarnings) {
        // Queue this launch warning to be displayed after validation
        m_LaunchWarnings.append(text);
        emit launchWarningsChanged();
    }
}

bool Session::validateLaunch(SDL_Window* testWindow)
{
    if (!m_Computer->isSupportedServerVersion) {
        emit displayLaunchError(tr("The version of GeForce Experience on %1 is not supported by this build of Moonlight. You must update Moonlight to stream from %1.").arg(m_Computer->name));
        return false;
    }

    if (m_Preferences->absoluteMouseMode && !m_App.isAppCollectorGame) {
        emitLaunchWarning(tr("Your selection to enable remote desktop mouse mode may cause problems in games."));
    }

    if (m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_FORCE_SOFTWARE) {
        emitLaunchWarning(tr("Your settings selection to force software decoding may cause poor streaming performance."));
    }

    if (m_SupportedVideoFormats & VIDEO_FORMAT_MASK_AV1) {
        if (m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport & SCM_MASK_AV1) == 0) {
            if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_AV1) {
                emitLaunchWarning(tr("Your host software or GPU doesn't support encoding AV1."));
            }

            // Moonlight-common-c will handle this case already, but we want
            // to set this explicitly here so we can do our hardware acceleration
            // check below.
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_AV1);
        }
        else {
            if (!m_Preferences->enableHdr && // HDR is checked below
                 m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_AUTO && // Force hardware decoding checked below
                 m_Preferences->videoCodecConfig != StreamingPreferences::VCC_AUTO && // Auto VCC is already checked in initialize()
                 getDecoderAvailability(testWindow,
                                        m_Preferences->videoDecoderSelection,
                                        VIDEO_FORMAT_AV1_MAIN8,
                                        m_StreamConfig.width,
                                        m_StreamConfig.height,
                                        m_StreamConfig.fps) != DecoderAvailability::Hardware) {
                emitLaunchWarning(tr("Using software decoding due to your selection to force AV1 without GPU support. This may cause poor streaming performance."));
            }

            if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_AV1) {
                m_SupportedVideoFormats.removeByMask(~VIDEO_FORMAT_MASK_AV1);
            }
        }
    }

    if (m_SupportedVideoFormats & VIDEO_FORMAT_MASK_H265) {
        if (m_Computer->maxLumaPixelsHEVC == 0) {
            if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_HEVC) {
                emitLaunchWarning(tr("Your host PC doesn't support encoding HEVC."));
            }

            // Moonlight-common-c will handle this case already, but we want
            // to set this explicitly here so we can do our hardware acceleration
            // check below.
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_H265);
        }
        else {
            if (!m_Preferences->enableHdr && // HDR is checked below
                 m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_AUTO && // Force hardware decoding checked below
                 m_Preferences->videoCodecConfig != StreamingPreferences::VCC_AUTO && // Auto VCC is already checked in initialize()
                 getDecoderAvailability(testWindow,
                                        m_Preferences->videoDecoderSelection,
                                        VIDEO_FORMAT_H265,
                                        m_StreamConfig.width,
                                        m_StreamConfig.height,
                                        m_StreamConfig.fps) != DecoderAvailability::Hardware) {
                emitLaunchWarning(tr("Using software decoding due to your selection to force HEVC without GPU support. This may cause poor streaming performance."));
            }

            if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_HEVC) {
                m_SupportedVideoFormats.removeByMask(~VIDEO_FORMAT_MASK_H265);
            }
        }
    }

    if (!(m_SupportedVideoFormats & ~VIDEO_FORMAT_MASK_H264) &&
            m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_AUTO &&
            getDecoderAvailability(testWindow,
                                   m_Preferences->videoDecoderSelection,
                                   VIDEO_FORMAT_H264,
                                   m_StreamConfig.width,
                                   m_StreamConfig.height,
                                   m_StreamConfig.fps) != DecoderAvailability::Hardware) {

        if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_H264) {
            emitLaunchWarning(tr("Using software decoding due to your selection to force H.264 without GPU support. This may cause poor streaming performance."));
        }
        else {
            if (m_Computer->maxLumaPixelsHEVC == 0 &&
                    getDecoderAvailability(testWindow,
                                           m_Preferences->videoDecoderSelection,
                                           VIDEO_FORMAT_H265,
                                           m_StreamConfig.width,
                                           m_StreamConfig.height,
                                           m_StreamConfig.fps) == DecoderAvailability::Hardware) {
                emitLaunchWarning(tr("Your host PC and client PC don't support the same video codecs. This may cause poor streaming performance."));
            }
            else {
                emitLaunchWarning(tr("Your client GPU doesn't support H.264 decoding. This may cause poor streaming performance."));
            }
        }
    }

    if (m_Preferences->enableHdr) {
        if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_FORCE_H264) {
            emitLaunchWarning(tr("HDR is not supported using the H.264 codec."));
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_10BIT);
        }
        else if (!(m_SupportedVideoFormats & VIDEO_FORMAT_MASK_10BIT)) {
            emitLaunchWarning(tr("This PC's GPU doesn't support 10-bit HEVC or AV1 decoding for HDR streaming."));
        }
        // Check that the server GPU supports HDR
        else if (m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport & SCM_MASK_10BIT) == 0) {
            emitLaunchWarning(tr("Your host PC doesn't support HDR streaming."));
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_10BIT);
        }
        else if (m_Preferences->videoCodecConfig != StreamingPreferences::VCC_AUTO) { // Auto was already checked during init
            bool displayedHdrSoftwareDecodeWarning = false;

            // Check that the available HDR-capable codecs on the client and server are compatible
            if (m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport & SCM_AV1_MAIN10)) {
                auto da = getDecoderAvailability(testWindow,
                                                 m_Preferences->videoDecoderSelection,
                                                 VIDEO_FORMAT_AV1_MAIN10,
                                                 m_StreamConfig.width,
                                                 m_StreamConfig.height,
                                                 m_StreamConfig.fps);
                if (da == DecoderAvailability::None) {
                    emitLaunchWarning(tr("This PC's GPU doesn't support AV1 Main10 decoding for HDR streaming."));
                    m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_AV1_MAIN10);
                }
                else if (da == DecoderAvailability::Software &&
                           m_Preferences->videoDecoderSelection != StreamingPreferences::VDS_FORCE_SOFTWARE &&
                           !displayedHdrSoftwareDecodeWarning) {
                    emitLaunchWarning(tr("Using software decoding due to your selection to force HDR without GPU support. This may cause poor streaming performance."));
                    displayedHdrSoftwareDecodeWarning = true;
                }
            }
            if (m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport & SCM_HEVC_MAIN10)) {
                auto da = getDecoderAvailability(testWindow,
                                                 m_Preferences->videoDecoderSelection,
                                                 VIDEO_FORMAT_H265_MAIN10,
                                                 m_StreamConfig.width,
                                                 m_StreamConfig.height,
                                                 m_StreamConfig.fps);
                if (da == DecoderAvailability::None) {
                    emitLaunchWarning(tr("This PC's GPU doesn't support HEVC Main10 decoding for HDR streaming."));
                    m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_H265_MAIN10);
                }
                else if (da == DecoderAvailability::Software &&
                         m_Preferences->videoDecoderSelection != StreamingPreferences::VDS_FORCE_SOFTWARE &&
                         !displayedHdrSoftwareDecodeWarning) {
                    emitLaunchWarning(tr("Using software decoding due to your selection to force HDR without GPU support. This may cause poor streaming performance."));
                    displayedHdrSoftwareDecodeWarning = true;
                }
            }
        }

        // Check for compatibility between server and client codecs
        if ((m_SupportedVideoFormats & VIDEO_FORMAT_MASK_10BIT) && // Ignore this check if we already failed one above
            !(m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport) & VIDEO_FORMAT_MASK_10BIT)) {
            emitLaunchWarning(tr("Your host PC and client PC don't support the same HDR video codecs."));
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_10BIT);
        }
    }

    if (m_Preferences->enableYUV444) {
        if (!(m_Computer->serverCodecModeSupport & SCM_MASK_YUV444)) {
            emitLaunchWarning(tr("Your host PC doesn't support YUV 4:4:4 streaming."));
            m_SupportedVideoFormats.removeByMask(VIDEO_FORMAT_MASK_YUV444);
        }
        else {
            m_SupportedVideoFormats.removeByMask(~m_SupportedVideoFormats.maskByServerCodecModes(m_Computer->serverCodecModeSupport));

            if (!m_SupportedVideoFormats.isEmpty() &&
                !(m_SupportedVideoFormats.front() & VIDEO_FORMAT_MASK_YUV444)) {
                emitLaunchWarning(tr("Your host PC doesn't support YUV 4:4:4 streaming for selected video codec."));
            }
            else if (m_Preferences->videoDecoderSelection != StreamingPreferences::VDS_FORCE_SOFTWARE) {
                while (!m_SupportedVideoFormats.isEmpty() &&
                       (m_SupportedVideoFormats.front() & VIDEO_FORMAT_MASK_YUV444) &&
                       getDecoderAvailability(testWindow,
                                              m_Preferences->videoDecoderSelection,
                                              m_SupportedVideoFormats.front(),
                                              m_StreamConfig.width,
                                              m_StreamConfig.height,
                                              m_StreamConfig.fps) != DecoderAvailability::Hardware) {
                    if (m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_FORCE_HARDWARE) {
                        m_SupportedVideoFormats.removeFirst();
                    }
                    else {
                        emitLaunchWarning(tr("Using software decoding due to your selection to force YUV 4:4:4 without GPU support. This may cause poor streaming performance."));
                        break;
                    }
                }
                if (!m_SupportedVideoFormats.isEmpty() &&
                    !(m_SupportedVideoFormats.front() & VIDEO_FORMAT_MASK_YUV444)) {
                    emitLaunchWarning(tr("This PC's GPU doesn't support YUV 4:4:4 decoding for selected video codec."));
                }
            }
        }
    }

    if (m_StreamConfig.width >= 3840) {
        // Only allow 4K on GFE 3.x+
        if (m_Computer->gfeVersion.isEmpty() || m_Computer->gfeVersion.startsWith("2.")) {
            emitLaunchWarning(tr("GeForce Experience 3.0 or higher is required for 4K streaming."));

            m_StreamConfig.width = 1920;
            m_StreamConfig.height = 1080;
        }
    }

    // Test if audio works at the specified audio configuration
    // (Beam: unless this playback endpoint and format already passed it; failures are tested every time)
    const std::string audioEndpoint = m_BeamDecoderCache ? BeamDecoderCacheStore::defaultAudioEndpoint() : std::string();
    const std::string audioKey = audioEndpoint.empty() ? std::string() :
        BeamDecoderCache::audioKey(audioEndpoint, m_StreamConfig.audioConfiguration);
    BeamDecoderProbe audioProbe;
    bool audioTestPassed = m_BeamAuxiliaryWindow || (!audioKey.empty() && m_BeamDecoderCache->find(audioKey, audioProbe));
    if (!audioTestPassed) {
        audioTestPassed = testAudio(m_StreamConfig.audioConfiguration);
        if (audioTestPassed && !audioKey.empty()) {
            audioProbe.availability = 2;
            m_BeamDecoderCache->store(audioKey, audioProbe);
        }
    }

    // Gracefully degrade to stereo if surround sound doesn't work
    if (!audioTestPassed && CHANNEL_COUNT_FROM_AUDIO_CONFIGURATION(m_StreamConfig.audioConfiguration) > 2) {
        audioTestPassed = testAudio(AUDIO_CONFIGURATION_STEREO);
        if (audioTestPassed) {
            m_StreamConfig.audioConfiguration = AUDIO_CONFIGURATION_STEREO;
            emitLaunchWarning(tr("Your selected surround sound setting is not supported by the current audio device."));
        }
    }

    // If nothing worked, warn the user that audio will not work
    if (!audioTestPassed) {
        emitLaunchWarning(tr("Failed to open audio device. Audio will be unavailable during this session."));
    }

    // Check for unmapped gamepads
    if (!SdlInputHandler::getUnmappedGamepads().isEmpty()) {
        emitLaunchWarning(tr("An attached gamepad has no mapping and won't be usable. Visit the Moonlight help to resolve this."));
    }

    // If we removed all codecs with the checks above, use H.264 as the codec of last resort.
    if (m_SupportedVideoFormats.empty()) {
        m_SupportedVideoFormats.append(VIDEO_FORMAT_H264);
    }

    // NVENC will fail to initialize when any dimension exceeds 4096 using:
    // - H.264 on all versions of NVENC
    // - HEVC prior to Pascal
    //
    // However, if we aren't using Nvidia hosting software, don't assume anything about
    // encoding capabilities by using HEVC Main 10 support. It will likely be wrong.
    if ((m_StreamConfig.width > 4096 || m_StreamConfig.height > 4096) && m_Computer->isNvidiaServerSoftware) {
        // Pascal added support for 8K HEVC encoding support. Maxwell 2 could encode HEVC but only up to 4K.
        // We can't directly identify Pascal, but we can look for HEVC Main10 which was added in the same generation.
        if (m_Computer->maxLumaPixelsHEVC == 0 || !(m_Computer->serverCodecModeSupport & SCM_HEVC_MAIN10)) {
            emit displayLaunchError(tr("Your host PC's GPU doesn't support streaming video resolutions over 4K."));
            return false;
        }
        else if ((m_SupportedVideoFormats & ~VIDEO_FORMAT_MASK_H264) == 0) {
            emit displayLaunchError(tr("Video resolutions over 4K are not supported by the H.264 codec."));
            return false;
        }
    }

    if (m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_FORCE_HARDWARE &&
            !(m_SupportedVideoFormats & VIDEO_FORMAT_MASK_10BIT) && // HDR was already checked for hardware decode support above
            getDecoderAvailability(testWindow,
                                   m_Preferences->videoDecoderSelection,
                                   m_SupportedVideoFormats.front(),
                                   m_StreamConfig.width,
                                   m_StreamConfig.height,
                                   m_StreamConfig.fps) != DecoderAvailability::Hardware) {
        if (m_Preferences->videoCodecConfig == StreamingPreferences::VCC_AUTO) {
            emit displayLaunchError(tr("Your selection to force hardware decoding cannot be satisfied due to missing hardware decoding support on this PC's GPU."));
        }
        else {
            emit displayLaunchError(tr("Your codec selection and force hardware decoding setting are not compatible. This PC's GPU lacks support for decoding your chosen codec."));
        }

        // Fail the launch, because we won't manage to get a decoder for the actual stream
        return false;
    }

    return true;
}


class DeferredSessionCleanupTask : public QRunnable
{
public:
    DeferredSessionCleanupTask(Session* session) :
        m_Session(session) {}

private:
    virtual ~DeferredSessionCleanupTask() override
    {
        // Allow another session to start now that we're cleaned up
        Session::s_ActiveSession = nullptr;
        Session::s_ActiveSessionSemaphore.release();

        // Notify that the session is ready to be cleaned up
        emit m_Session->readyForDeletion();
    }

    void run() override
    {
        // Only quit the running app if our session terminated gracefully
        bool shouldQuit =
                !m_Session->m_UnexpectedTermination &&
                !m_Session->m_BeamDisconnectOnly &&
                m_Session->m_Preferences->quitAppAfter;

        // Notify the UI
        if (shouldQuit) {
            emit m_Session->quitStarting();
        }
        else {
            emit m_Session->sessionFinished(m_Session->m_PortTestResults);
        }

        // The video decoder must already be destroyed, since it could
        // try to interact with APIs that can only be called between
        // LiStartConnection() and LiStopConnection().
        SDL_assert(m_Session->m_VideoDecoder == nullptr);

        // Finish cleanup of the connection state
        m_Session->beamStopPreDecoderDrain();
        LiStopConnection();

        // Perform a best-effort app quit
        if (shouldQuit) {
            NvHTTP http(m_Session->m_Computer);

            // Logging is already done inside NvHTTP
            try {
                http.quitApp();
            } catch (const GfeHttpResponseException&) {
            } catch (const QtNetworkReplyException&) {
            }

            // Session is finished now
            emit m_Session->sessionFinished(m_Session->m_PortTestResults);
        }

        // Exit the entire program if requested
        if (m_Session->m_ShouldExit) {
            QCoreApplication::instance()->quit();
        }
    }

    Session* m_Session;
};

void Session::getWindowDimensions(int& x, int& y,
                                  int& width, int& height)
{
    int displayIndex = 0;

    if (m_Window != nullptr) {
        displayIndex = SDL_GetWindowDisplayIndex(m_Window);
        SDL_assert(displayIndex >= 0);
    }
    // Create our window on the same display that Qt's UI
    // was being displayed on.
    else {
        Q_ASSERT(m_QtWindow != nullptr);
        if (m_QtWindow != nullptr) {
            QScreen* screen = m_QtWindow->screen();
            if (screen != nullptr) {
                QRect displayRect = screen->geometry();

                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Qt UI screen is at (%d,%d)",
                            displayRect.x(), displayRect.y());
                for (int i = 0; i < SDL_GetNumVideoDisplays(); i++) {
                    SDL_Rect displayBounds;

                    if (SDL_GetDisplayBounds(i, &displayBounds) == 0) {
                        if (displayBounds.x == displayRect.x() &&
                            displayBounds.y == displayRect.y()) {
                            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                        "SDL found matching display %d",
                                        i);
                            displayIndex = i;
                            break;
                        }
                    }
                    else {
                        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                    "SDL_GetDisplayBounds(%d) failed: %s",
                                    i, SDL_GetError());
                    }
                }
            }
            else {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Qt window is not associated with a QScreen!");
            }
        }
    }

    const int baseWidth = m_StreamConfig.width;
    const int baseHeight = m_StreamConfig.height;

    SDL_Rect usableBounds;
    if (SDL_GetDisplayUsableBounds(displayIndex, &usableBounds) == 0) {
        // If the stream resolution fits within the usable display area, use it directly
        if (baseWidth <= usableBounds.w &&
            baseHeight <= usableBounds.h) {
            width = baseWidth;
            height = baseHeight;
        } else {
            // Otherwise, use 80% of usable bounds and preserve aspect ratio
            SDL_Rect src, dst;
            src.x = src.y = dst.x = dst.y = 0;
            src.w = baseWidth;
            src.h = baseHeight;

            dst.w = ((int)(usableBounds.w * 0.80f)) & ~0x1;  // even width
            dst.h = ((int)(usableBounds.h * 0.80f)) & ~0x1;  // even height

            StreamUtils::scaleSourceToDestinationSurface(&src, &dst);

            width = dst.w;
            height = dst.h;
        }
    }
    else {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "SDL_GetDisplayUsableBounds() failed: %s",
                     SDL_GetError());

        width = baseWidth;
        height = baseHeight;
    }

    x = y = SDL_WINDOWPOS_CENTERED_DISPLAY(displayIndex);
}

void Session::updateOptimalWindowDisplayMode()
{
    SDL_DisplayMode desktopMode, bestMode, mode;
    int displayIndex = SDL_GetWindowDisplayIndex(m_Window);

    // Try the current display mode first. On macOS, this will be the normal
    // scaled desktop resolution setting.
    if (SDL_GetDesktopDisplayMode(displayIndex, &desktopMode) == 0) {
        // If this doesn't fit the selected resolution, use the native
        // resolution of the panel (unscaled).
        if (desktopMode.w < m_ActiveVideoWidth || desktopMode.h < m_ActiveVideoHeight) {
            SDL_Rect safeArea;
            if (!StreamUtils::getNativeDesktopMode(displayIndex, &desktopMode, &safeArea)) {
                return;
            }
        }
    }
    else {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "SDL_GetDesktopDisplayMode() failed: %s",
                    SDL_GetError());
        return;
    }

    // On devices with slow GPUs, we will try to match the display mode
    // to the video stream to offload the scaling work to the display.
    //
    // We also try to match the video resolution if we're using KMSDRM,
    // because scaling on the display is generally higher quality than
    // scaling performed by drmModeSetPlane().
    bool matchVideo;
    if (!Utils::getEnvironmentVariableOverride("MATCH_DISPLAY_MODE_TO_VIDEO", &matchVideo)) {
        matchVideo = WMUtils::isGpuSlow() || QString(SDL_GetCurrentVideoDriver()) == "KMSDRM";
    }

    bestMode = desktopMode;
    bestMode.refresh_rate = 0;
    if (!matchVideo) {
        // Start with the native desktop resolution and try to find
        // the highest refresh rate that our stream FPS evenly divides.
        int numDisplayModes = SDL_GetNumDisplayModes(displayIndex);
        for (int i = 0; i < numDisplayModes; i++) {
            if (SDL_GetDisplayMode(displayIndex, i, &mode) == 0) {
                if (mode.w == desktopMode.w && mode.h == desktopMode.h &&
                    mode.refresh_rate % m_StreamConfig.fps == 0) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Found display mode with desktop resolution: %dx%dx%d",
                                mode.w, mode.h, mode.refresh_rate);
                    if (mode.refresh_rate > bestMode.refresh_rate) {
                        bestMode = mode;
                    }
                }
            }
        }
    }

    // If we didn't find a mode that matched the current resolution and
    // had a high enough refresh rate, start looking for lower resolution
    // modes that can meet the required refresh rate and minimum video
    // resolution. We will also try to pick a display mode that matches
    // aspect ratio closest to the video stream.
    if (bestMode.refresh_rate == 0) {
        float bestModeAspectRatio = 0;
        float videoAspectRatio = (float)m_ActiveVideoWidth / (float)m_ActiveVideoHeight;
        int numDisplayModes = SDL_GetNumDisplayModes(displayIndex);
        for (int i = 0; i < numDisplayModes; i++) {
            if (SDL_GetDisplayMode(displayIndex, i, &mode) == 0) {
                float modeAspectRatio = (float)mode.w / (float)mode.h;
                if (mode.w >= m_ActiveVideoWidth && mode.h >= m_ActiveVideoHeight &&
                        mode.refresh_rate % m_StreamConfig.fps == 0) {
                    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                "Found display mode with video resolution: %dx%dx%d",
                                mode.w, mode.h, mode.refresh_rate);
                    if (mode.refresh_rate >= bestMode.refresh_rate &&
                            (bestModeAspectRatio == 0 || fabs(videoAspectRatio - modeAspectRatio) <= fabs(videoAspectRatio - bestModeAspectRatio))) {
                        bestMode = mode;
                        bestModeAspectRatio = modeAspectRatio;
                    }
                }
            }
        }
    }

    if (bestMode.refresh_rate == 0) {
        // We may find no match if the user has moved a 120 FPS
        // stream onto a 60 Hz monitor (since no refresh rate can
        // divide our FPS setting). We'll stick to the default in
        // this case.
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "No matching display mode found; using desktop mode");
        bestMode = desktopMode;
    }

    if ((SDL_GetWindowFlags(m_Window) & SDL_WINDOW_FULLSCREEN_DESKTOP) == SDL_WINDOW_FULLSCREEN) {
        // Only print when the window is actually in full-screen exclusive mode,
        // otherwise we're not actually using the mode we've set here
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Chosen best display mode: %dx%dx%d",
                    bestMode.w, bestMode.h, bestMode.refresh_rate);
    }

    SDL_SetWindowDisplayMode(m_Window, &bestMode);
}

void Session::toggleFullscreen()
{
    bool fullScreen = !(SDL_GetWindowFlags(m_Window) & m_FullScreenFlag);

#if defined(Q_OS_WIN32) || defined(Q_OS_DARWIN)
    // Destroy the video decoder before toggling full-screen because D3D9 can try
    // to put the window back into full-screen before we've managed to destroy
    // the renderer. This leads to excessive flickering and can cause the window
    // decorations to get messed up as SDL and D3D9 fight over the window style.
    //
    // On Apple Silicon Macs, the AVSampleBufferDisplayLayer may cause WindowServer
    // to deadlock when transitioning out of fullscreen. Destroy the decoder before
    // exiting fullscreen as a workaround. See issue #973.
    SDL_LockMutex(m_DecoderLock);
    delete m_VideoDecoder;
    m_VideoDecoder = nullptr;
    SDL_UnlockMutex(m_DecoderLock);
#endif

    // Actually enter/leave fullscreen
    SDL_SetWindowFullscreen(m_Window, fullScreen ? m_FullScreenFlag : 0);

#ifdef Q_OS_DARWIN
    // SDL on macOS has a bug that causes the window size to be reset to crazy
    // large dimensions when exiting out of true fullscreen mode. We can work
    // around the issue by manually resetting the position and size here.
    if (!fullScreen && m_FullScreenFlag == SDL_WINDOW_FULLSCREEN) {
        int x, y, width, height;
        getWindowDimensions(x, y, width, height);
        SDL_SetWindowSize(m_Window, width, height);
        SDL_SetWindowPosition(m_Window, x, y);
    }
#endif

    // Input handler might need to start/stop keyboard grab after changing modes
    m_InputHandler->updateKeyboardGrabState();

    // Input handler might need stop/stop mouse grab after changing modes
    m_InputHandler->updatePointerRegionLock();
}

void Session::notifyMouseEmulationMode(bool enabled)
{
    m_MouseEmulationRefCount += enabled ? 1 : -1;
    SDL_assert(m_MouseEmulationRefCount >= 0);

    // We re-use the status update overlay for mouse mode notification
    if (m_MouseEmulationRefCount > 0) {
        m_OverlayManager.updateOverlayText(Overlay::OverlayStatusUpdate, "Gamepad mouse mode active\nLong press Start to deactivate");
        m_OverlayManager.setOverlayState(Overlay::OverlayStatusUpdate, true);
    }
    else {
        m_OverlayManager.setOverlayState(Overlay::OverlayStatusUpdate, false);
    }
}

class AsyncConnectionStartThread : public QThread
{
public:
    AsyncConnectionStartThread(Session* session) :
        QThread(nullptr),
        m_Session(session)
    {
        setObjectName("Async Conn Start");
    }

    void run() override
    {
        m_Session->m_AsyncConnectionSuccess = m_Session->startConnectionAsync();
    }

    Session* m_Session;
};

// Called in a non-main thread
bool Session::startConnectionAsync()
{
    const unsigned networkStream = m_BeamNetwork->beginStream(m_Preferences->beamAdaptiveNetwork);
    QElapsedTimer connectionTimer; connectionTimer.start();
    // The UI should have ensured the old game was already quit
    // if we decide to stream a different game.
    Q_ASSERT(m_Computer->isBeamServer || m_Computer->currentGameId == 0 ||
             m_Computer->currentGameId == m_App.id);

    bool enableGameOptimizations;
    if (m_Computer->isNvidiaServerSoftware) {
        // GFE will set all settings to 720p60 if it doesn't recognize
        // the chosen resolution. Avoid that by disabling SOPS when it
        // is not streaming a supported resolution.
        enableGameOptimizations = false;
        for (const NvDisplayMode &mode : std::as_const(m_Computer->displayModes)) {
            if (mode.width == m_StreamConfig.width &&
                    mode.height == m_StreamConfig.height) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Found host supported resolution: %dx%d",
                            mode.width, mode.height);
                enableGameOptimizations = m_Preferences->gameOptimizations;
                break;
            }
        }
    }
    else {
        // Always send SOPS to Sunshine because we may repurpose the
        // option to control whether the display mode is adjusted
        enableGameOptimizations = m_Preferences->gameOptimizations;
    }

    QString rtspSessionUrl;

    try {
        NvHTTP http(m_Computer);
        http.setBeamChannel(m_BeamChannel);
        http.setBeamParentChannel(m_BeamParentChannel);
        http.setBeamWorkMode(m_BeamDesktopProfile && !m_BeamAuxiliaryWindow);
        http.startApp(m_Computer->isBeamServer || m_Computer->currentGameId == 0 ? "launch" : "resume",
                      m_Computer->isNvidiaServerSoftware,
                      m_App.id, &m_StreamConfig,
                      enableGameOptimizations,
                      m_Preferences->playAudioOnHost,
                      m_InputHandler->getAttachedGamepadMask(),
                      !m_Preferences->multiController,
                      rtspSessionUrl,
                      m_BeamViewOnly, !m_BeamPipToken.isEmpty());
    } catch (const GfeHttpResponseException& e) {
        emit displayLaunchError(tr("Host returned error: %1").arg(e.toQString()));
        return false;
    } catch (const QtNetworkReplyException& e) {
        emit displayLaunchError(e.toQString());
        return false;
    }

    QByteArray hostnameStr = m_Computer->activeAddress.address().toUtf8();
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: launch acknowledged in %lld ms", (long long)connectionTimer.elapsed());
    QByteArray siAppVersion = m_Computer->appVersion.toUtf8();

    SERVER_INFORMATION hostInfo;
    hostInfo.address = hostnameStr.data();
    hostInfo.serverInfoAppVersion = siAppVersion.data();
    hostInfo.serverCodecModeSupport = m_Computer->serverCodecModeSupport;

    // Older GFE versions didn't have this field
    QByteArray siGfeVersion;
    if (!m_Computer->gfeVersion.isEmpty()) {
        siGfeVersion = m_Computer->gfeVersion.toUtf8();
    }
    if (!siGfeVersion.isEmpty()) {
        hostInfo.serverInfoGfeVersion = siGfeVersion.data();
    }

    // Older GFE and Sunshine versions didn't have this field
    QByteArray rtspSessionUrlStr;
    if (!rtspSessionUrl.isEmpty()) {
        rtspSessionUrlStr = rtspSessionUrl.toUtf8();
        hostInfo.rtspSessionUrl = rtspSessionUrlStr.data();
    }

    // Use the original Moonlight route/MTU policy without Beam-specific overrides.
    const auto reachability = m_Computer->getActiveAddressReachability();
    if (m_Preferences->packetSize != 0) {
        // Override default packet size and remote streaming detection
        // NB: Using STREAM_CFG_AUTO will cap our packet size at 1024 for remote hosts.
        m_StreamConfig.streamingRemotely = STREAM_CFG_LOCAL;
        m_StreamConfig.packetSize = m_Preferences->packetSize;
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Using custom packet size: %d bytes",
                    m_Preferences->packetSize);
    }
    else {
        // Use 1392 byte video packets by default
        m_StreamConfig.packetSize = 1392;

        switch (reachability) {
        case NvComputer::RI_LAN:
            // This address is on-link, so treat it as a local address
            // even if it's not in RFC 1918 space or it's an IPv6 address.
            m_StreamConfig.streamingRemotely = STREAM_CFG_LOCAL;
            break;
        case NvComputer::RI_VPN:
            // It looks like our route to this PC is over a VPN, so cap at 1024 bytes.
            // Treat it as remote even if the target address is in RFC 1918 address space.
            m_StreamConfig.streamingRemotely = STREAM_CFG_REMOTE;
            m_StreamConfig.packetSize = 1024;
            break;
        default:
            // If we don't have reachability info, let moonlight-common-c decide.
            m_StreamConfig.streamingRemotely = STREAM_CFG_AUTO;
            break;
        }
    }

    // If the user has chosen YUV444 without adjusting the bitrate but the host doesn't
    // support YUV444 streaming, use the default non-444 bitrate for the stream instead.
    // This should provide equivalent image quality for YUV420 as the stream would have
    // had if the host supported YUV444 (though obviously with 4:2:0 subsampling).
    // If the user has adjusted the bitrate from default, we'll assume they really wanted
    // that value and not second guess them.
    if (m_Preferences->enableYUV444 &&
        !(m_StreamConfig.supportedVideoFormats & VIDEO_FORMAT_MASK_YUV444) &&
        m_StreamConfig.bitrate == StreamingPreferences::getDefaultBitrate(m_StreamConfig.width,
                                                                          m_StreamConfig.height,
                                                                          m_StreamConfig.fps,
                                                                          true)) {
        m_StreamConfig.bitrate = StreamingPreferences::getDefaultBitrate(m_StreamConfig.width,
                                                                         m_StreamConfig.height,
                                                                         m_StreamConfig.fps,
                                                                         false);
    }

    // Diagnostics only: buffering and recovery use the unmodified Moonlight library.
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Beam: Moonlight transport, decode queue limit 15 frames; %dx%d at %d FPS, %d Kbit/s; V-sync %s, frame pacing %s",
                m_StreamConfig.width, m_StreamConfig.height, m_StreamConfig.fps,
                m_StreamConfig.bitrate, m_Preferences->enableVsync ? "on" : "off",
                m_Preferences->framePacing ? "on" : "off");

    auto callbacks = k_ConnCallbacks;
    if (m_Computer->isBeamServer && m_BeamNetwork->requested.load()) callbacks.beamVideoFrame = clBeamVideoFrame;
    int err = LiStartConnection(&hostInfo, &m_StreamConfig, &callbacks,
                                &m_VideoCallbacks, &m_AudioCallbacks,
                                NULL, 0, NULL, 0);
    if (err != 0) {
        // We already displayed an error dialog in the stage failure
        // listener.
        return false;
    }

    if (m_Computer->isBeamServer && m_Preferences->beamAdaptiveNetwork)
        beamStartNetworkFeedback(m_Computer, m_BeamChannel, m_BeamNetwork, networkStream);
    emit connectionStarted();
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: launch and streaming handshake completed in %lld ms", (long long)connectionTimer.elapsed());
    return true;
}

void Session::flushWindowEvents()
{
    // Pump events to ensure all pending OS events are posted
    SDL_PumpEvents();

    // Insert a barrier to discard any additional window events.
    // We don't use SDL_FlushEvent() here because it could cause
    // important events to be lost.
    m_FlushingWindowEventsRef++;

    // This event will cause us to set m_FlushingWindowEvents back to false.
    SDL_Event flushEvent = {};
    flushEvent.type = SDL_USEREVENT;
    flushEvent.user.code = SDL_CODE_FLUSH_WINDOW_EVENT_BARRIER;
    SDL_PushEvent(&flushEvent);
}

void Session::setShouldExit(bool quitHostApp)
{
    // If the caller has explicitly asked us to quit the host app,
    // override whatever the preferences say and do it. If the
    // caller doesn't override to force quit, let the preferences
    // dictate what we do.
    if (quitHostApp) {
        m_Preferences->quitAppAfter = true;
    }

    m_ShouldExit = true;
}

void Session::start()
{
    // Wait for any old session to finish cleanup
    s_ActiveSessionSemaphore.acquire();

    // We're now active
    s_ActiveSession = this;

    // Initialize the gamepad code with our preferences
    // NB: m_InputHandler must be initialize before starting the connection.
    m_InputHandler = new SdlInputHandler(*m_Preferences, m_StreamConfig.width, m_StreamConfig.height);
    if (!m_BeamChannel.isEmpty()) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "0");
    m_InputHandler->setGamepadAllowed(beamGamepadAllowed());
    m_InputHandler->setViewOnly(m_BeamViewOnly);

    // Beam: as they are before LiStartConnection() fills them in, for starting the
    // stream again in this window (another screen)
    m_BeamVideoCallbacks = m_VideoCallbacks;
    m_BeamAudioCallbacks = m_AudioCallbacks;

    // Kick off the async connection thread then return to the caller to pump the event loop
    auto thread = new AsyncConnectionStartThread(this);
    QObject::connect(thread, &QThread::finished, this, &Session::exec);
    QObject::connect(thread, &QThread::finished, thread, &QThread::deleteLater);
    thread->start();
}

void Session::interrupt()
{
    m_BeamNetwork->stop();
    // Stop any connection in progress
    LiInterruptConnection();

    // Inject a quit event to our SDL event loop
    SDL_Event event;
    event.type = SDL_QUIT;
    event.quit.timestamp = SDL_GetTicks();
    SDL_PushEvent(&event);
}

void Session::exec()
{
    // If the connection failed, clean up and abort the connection.
    if (!m_AsyncConnectionSuccess) {
        delete m_InputHandler;
        m_InputHandler = nullptr;
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        QThreadPool::globalInstance()->start(new DeferredSessionCleanupTask(this));
        return;
    }

    // Pump the Qt event loop one last time before we create our SDL window
    // This is sometimes necessary for the QML code to process any signals
    // we've emitted from the async connection thread.
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    QCoreApplication::sendPostedEvents();

    int x, y, width, height;
    getWindowDimensions(x, y, width, height);

#ifdef STEAM_LINK
    // We need a little delay before creating the window or we will trigger some kind
    // of graphics driver bug on Steam Link that causes a jagged overlay to appear in
    // the top right corner randomly.
    SDL_Delay(500);
#endif

    // Request at least 8 bits per color for GL
    SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);

    // Disable depth and stencil buffers
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);

    // We always want a resizable window with High DPI enabled
    Uint32 defaultWindowFlags = SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE;

    // If we're starting in windowed mode and the Moonlight GUI is maximized or
    // minimized, match that with the streaming window.
    if (!m_IsFullScreen && m_QtWindow != nullptr && m_BeamPipToken.isEmpty()) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
        // Qt 5.10+ can propagate multiple states together
        if (m_QtWindow->windowStates() & Qt::WindowMaximized) {
            defaultWindowFlags |= SDL_WINDOW_MAXIMIZED;
        }
        if (m_QtWindow->windowStates() & Qt::WindowMinimized) {
            defaultWindowFlags |= SDL_WINDOW_MINIMIZED;
        }
#else
        // Qt 5.9 only supports a single state at a time
        if (m_QtWindow->windowState() == Qt::WindowMaximized) {
            defaultWindowFlags |= SDL_WINDOW_MAXIMIZED;
        }
        else if (m_QtWindow->windowState() == Qt::WindowMinimized) {
            defaultWindowFlags |= SDL_WINDOW_MINIMIZED;
        }
#endif
    }

    // We use only the computer name on macOS to match Apple conventions where the
    // app name is featured in the menu bar and the document name is in the title bar.
#ifdef Q_OS_DARWIN
    std::string windowName = QString(m_Computer->name).toStdString();
#else
    std::string windowName = QString(m_Computer->name + " - Beam").toStdString();
#endif

    if (!m_BeamPipToken.isEmpty()) {
        // SDL's shown event initializes the decoder; inject it while this helper
        // stays hidden, then the local mailbox reveals only the ready preview.
        BeamPipWindow::sourcePosition(m_BeamPipToken.toStdString(), x, y);
        width = m_StreamConfig.width; height = m_StreamConfig.height;
        defaultWindowFlags |= SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIDDEN | SDL_WINDOW_SKIP_TASKBAR;
    }

    // Beam: where the time goes between the finished handshake and the first decoded frame.
    QElapsedTimer beamWindowTimer; beamWindowTimer.start();
    qint64 beamWindowCreated = 0, beamWindowConfigured = 0, beamPresenceReady = 0;
    Uint32 beamPlatformFlags = StreamUtils::getPlatformWindowFlags();
    if (beamPlatformFlags & SDL_WINDOW_VULKAN) {
#ifdef Q_OS_WIN32
        // Beam: Windows hardware decoding renders through D3D11VA, but a Vulkan-capable window
        // first loads the Vulkan driver of every GPU (0.7-1.8 s on a hybrid laptop). Keep it where
        // Vulkan may render: software decoding, an explicit renderer choice, or a system
        // proven to need it on this exact GPU/driver/display fingerprint.
        m_BeamWindowFingerprint = m_BeamDecoderCache ? m_BeamDecoderCache->fingerprint() :
                                                      BeamDecoderCacheStore::systemFingerprint();
        bool vulkanWindow = !m_BeamDecoderExpectedHardware ||
                            m_Preferences->rendererSelection != StreamingPreferences::RS_AUTO ||
                            m_Preferences->videoDecoderSelection == StreamingPreferences::VDS_FORCE_SOFTWARE ||
                            qgetenv("PREFER_VULKAN") == "1" ||
                            BeamDecoderCacheStore::needsVulkanWindow(m_BeamWindowFingerprint);
#else
        bool vulkanWindow = true;
#endif
        const bool windowOverride = Utils::getEnvironmentVariableOverride("BEAM_VULKAN_WINDOW", &vulkanWindow);
        if (!vulkanWindow) {
            beamPlatformFlags &= ~SDL_WINDOW_VULKAN;
            m_BeamWindowFallback.skippedVulkan(!windowOverride);
        }
    }
    m_Window = SDL_CreateWindow(windowName.c_str(),
                                x,
                                y,
                                width,
                                height,
                                defaultWindowFlags | beamPlatformFlags);
    if (!m_Window) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "SDL_CreateWindow() failed with platform flags: %s",
                    SDL_GetError());

        m_Window = SDL_CreateWindow(windowName.c_str(),
                                    x,
                                    y,
                                    width,
                                    height,
                                    defaultWindowFlags);
        if (!m_Window) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "SDL_CreateWindow() failed: %s",
                         SDL_GetError());

            delete m_InputHandler;
            m_InputHandler = nullptr;
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            QThreadPool::globalInstance()->start(new DeferredSessionCleanupTask(this));
            return;
        }
    }

    m_InputHandler->setWindow(m_Window);
    beamWindowCreated = beamWindowTimer.elapsed();

    QSvgRenderer svgIconRenderer(QString(":/res/moonlight.svg"));
    QImage svgImage(ICON_SIZE, ICON_SIZE, QImage::Format_RGBA8888);
    svgImage.fill(0);

    QPainter svgPainter(&svgImage);
    svgIconRenderer.render(&svgPainter);
    SDL_Surface* iconSurface = SDL_CreateRGBSurfaceWithFormatFrom((void*)svgImage.constBits(),
                                                                  svgImage.width(),
                                                                  svgImage.height(),
                                                                  32,
                                                                  4 * svgImage.width(),
                                                                  SDL_PIXELFORMAT_RGBA32);
#ifndef Q_OS_DARWIN
    // Other platforms seem to preserve our Qt icon when creating a new window.
    if (iconSurface != nullptr) {
        // This must be called before entering full-screen mode on Windows
        // or our icon will not persist when toggling to windowed mode
        SDL_SetWindowIcon(m_Window, iconSurface);
    }
#endif

    // Update the window display mode based on our current monitor
    // for if/when we enter full-screen mode.
    updateOptimalWindowDisplayMode();

    // Enter full screen if requested
    if (m_IsFullScreen) {
        SDL_SetWindowFullscreen(m_Window, m_FullScreenFlag);
    }

    bool needsFirstEnterCapture = false;
    bool needsPostDecoderCreationCapture = false;

    // Avoid capturing the mouse initially for windowed relative mode.
    // We still capture in windowed absolute mode because it doesn't
    // constrain the motion of the cursor. This allows the user to
    // easily reposition or resize the window.
    if (m_IsFullScreen || m_Preferences->absoluteMouseMode) {
        // HACK: For Wayland, we wait until we get the first SDL_WINDOWEVENT_ENTER
        // event where it seems to work consistently on GNOME. For other platforms,
        // especially where SDL may call SDL_RecreateWindow(), we must only capture
        // after the decoder is created.
        if (strcmp(SDL_GetCurrentVideoDriver(), "wayland") == 0) {
            // Native Wayland: Capture on SDL_WINDOWEVENT_ENTER
            needsFirstEnterCapture = true;
        }
        else {
            // X11/XWayland: Capture after decoder creation
            needsPostDecoderCreationCapture = true;
        }
    }

    // Disable the screen saver if requested
    if (m_Preferences->keepAwake) {
        SDL_DisableScreenSaver();
    }

    // Hide Qt's fake mouse cursor on EGLFS systems
    if (QGuiApplication::platformName() == "eglfs") {
        QGuiApplication::setOverrideCursor(QCursor(Qt::BlankCursor));
    }

    // Set timer resolution to 1 ms on Windows for greater
    // sleep precision and more accurate callback timing.
    SDL_SetHint(SDL_HINT_TIMER_RESOLUTION, "1");

    int currentDisplayIndex = SDL_GetWindowDisplayIndex(m_Window);
    beamWindowConfigured = beamWindowTimer.elapsed();

    // Now that we're about to stream, any SDL_QUIT event is expected
    // unless it comes from the connection termination callback where
    // (m_UnexpectedTermination is set back to true).
    m_UnexpectedTermination = false;

    // Start rich presence to indicate we're in game
    RichPresenceManager presence(*m_Preferences, m_App.name);
    beamPresenceReady = beamWindowTimer.elapsed();

    // Toggle the stats overlay if requested by the user
    m_OverlayManager.setOverlayState(Overlay::OverlayDebug, m_BeamPipToken.isEmpty() && m_Preferences->showPerformanceOverlay);

    {
        QSettings settings;
        const QVariant corner = settings.value("beamoverlay/corner");
        if (corner.isValid()) {
            m_BeamOverlayDrag.corner = static_cast<BeamOverlayDrag::Corner>(corner.toInt() & 3);
        } else if (settings.contains("beamoverlay/x")) {
            m_BeamOverlayDrag.position = {settings.value("beamoverlay/x", 12).toInt(),
                                         settings.value("beamoverlay/y", 12).toInt()};
            m_BeamOverlayLegacyPosition = true;
        }
    }
    beamRenderBar();

    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "Beam: session window ready in %lld ms (window %lld, icon/display mode %lld, presence %lld, launcher %lld)",
                (long long)beamWindowTimer.elapsed(), (long long)beamWindowCreated,
                (long long)(beamWindowConfigured - beamWindowCreated), (long long)(beamPresenceReady - beamWindowConfigured),
                (long long)(beamWindowTimer.elapsed() - beamPresenceReady));

    // Switch to async logging mode when we enter the SDL loop
    StreamUtils::enterAsyncLoggingMode();
    m_BeamDiagnostics.start(m_StreamConfig.width, m_StreamConfig.height, m_StreamConfig.fps,
                            m_StreamConfig.bitrate, m_BeamAuxiliaryWindow);

    // Beam: once the picture is up, say how to reach the screen switcher
    SDL_AddTimer(1500, [](Uint32, void* generation) -> Uint32 {
        SDL_Event hint = {};
        hint.type = SDL_USEREVENT;
        hint.user.code = SDL_CODE_BEAM_HINT;
        hint.user.data2 = generation;
        SDL_PushEvent(&hint);
        return 0;
    }, (void*)(uintptr_t)m_BeamGeneration);

    if (!m_BeamPipToken.isEmpty()) {
        SDL_Event ready{}; ready.type = SDL_WINDOWEVENT;
        ready.window.windowID = SDL_GetWindowID(m_Window); ready.window.event = SDL_WINDOWEVENT_SHOWN;
        SDL_PushEvent(&ready);
    }
    // Hijack this thread to be the SDL main thread. We have to do this
    // because we want to suspend all Qt processing until the stream is over.
    SDL_Event event;
    for (;;) {
        m_BeamDiagnostics.poll(SDL_GetTicks());
        m_BeamDiagnostics.eventStarted(SDL_GetTicks());
        beamPollStatistics(SDL_GetTicks());
        beamPollClipboard();
        beamPollPip();
        beamPollDrawing();
        beamPollCompact();
        m_BeamDiagnostics.eventFinished(SDL_GetTicks());
#if SDL_VERSION_ATLEAST(2, 0, 18) && !defined(STEAM_LINK)
        // SDL 2.0.18 has a proper wait event implementation that uses platform
        // support to block on events rather than polling on Windows, macOS, X11,
        // and Wayland. It will fall back to 1 ms polling if a joystick is
        // connected, so we don't use it for STEAM_LINK to ensure we only poll
        // every 10 ms.
        //
        // NB: This behavior was introduced in SDL 2.0.16, but had a few critical
        // issues that could cause indefinite timeouts, delayed joystick detection,
        // and other problems.
        if (!SDL_WaitEventTimeout(&event, m_BeamClipboard.waitMs(SDL_GetTicks(), m_BeamPip || !m_BeamPipToken.isEmpty() ? 16 :
                                                               m_BeamCompactCloseAt ? 50 : 1000))) {
            presence.runCallbacks();
            continue;
        }
#else
        // We explicitly use SDL_PollEvent() and SDL_Delay() because
        // SDL_WaitEvent() has an internal SDL_Delay(10) inside which
        // blocks this thread too long for high polling rate mice and high
        // refresh rate displays.
        if (!SDL_PollEvent(&event)) {
#ifndef STEAM_LINK
            SDL_Delay(1);
#else
            // Waking every 1 ms to process input is too much for the low performance
            // ARM core in the Steam Link, so we will wait 10 ms instead.
            SDL_Delay(10);
#endif
            presence.runCallbacks();
            continue;
        }
#endif
        // Beam: while the stream reconnects for another screen there is no connection
        m_BeamDiagnostics.eventStarted(SDL_GetTicks());
        // to send input to, and the screen switcher waits too
        if (m_BeamRestreamThread != nullptr) {
            switch (event.type) {
            case SDL_KEYDOWN:
            case SDL_KEYUP:
            case SDL_TEXTINPUT:
            case SDL_MOUSEMOTION:
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP:
            case SDL_MOUSEWHEEL:
            case SDL_CONTROLLERAXISMOTION:
            case SDL_CONTROLLERBUTTONDOWN:
            case SDL_CONTROLLERBUTTONUP:
#if SDL_VERSION_ATLEAST(2, 0, 14)
            case SDL_CONTROLLERSENSORUPDATE:
            case SDL_CONTROLLERTOUCHPADDOWN:
            case SDL_CONTROLLERTOUCHPADUP:
            case SDL_CONTROLLERTOUCHPADMOTION:
#endif
            case SDL_FINGERDOWN:
            case SDL_FINGERMOTION:
            case SDL_FINGERUP:
                continue;
            }
        }

        // Beam: the screen switcher owns local mouse, keyboard and touch gestures while it is open
        if ((m_BeamPip && m_BeamPip->handleEvent(event)) || beamBarHandleEvent(event) || beamDrawingHandleEvent(event)) {
            continue;
        }

        switch (event.type) {
        case SDL_QUIT:
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Quit event received");
            goto DispatchDeferredCleanup;

        case SDL_USEREVENT:
            switch (event.user.code) {
            case SDL_CODE_FRAME_READY:
                if (m_VideoDecoder != nullptr) {
                    m_VideoDecoder->renderFrameOnMainThread();
                }
                break;
            case SDL_CODE_FLUSH_WINDOW_EVENT_BARRIER:
                m_FlushingWindowEventsRef--;
                break;
            case SDL_CODE_BEAM_DISPLAY_CHANGED:
                if ((uint32_t)(uintptr_t)event.user.data2 != m_BeamGeneration || m_BeamScreenSwitch.busy()) break;
                m_BeamDisplayAppId = (int)(intptr_t)event.user.data1;
                beamRenderBar();
                break;
            case SDL_CODE_BEAM_HINT:
                if ((uint32_t)(uintptr_t)event.user.data2 != m_BeamGeneration) break;
                if (event.user.data1 != nullptr) {
                    // After going to a screen of another stream size
                    beamShowMessage(m_BeamSwitchLabel);
                }
                else {
                    beamShowMessage(m_LaunchWarnings.isEmpty() ? QStringLiteral("Меню сеанса: кнопка Beam или Ctrl+Alt+Shift+B") : m_LaunchWarnings.join('\n'), m_LaunchWarnings.isEmpty() ? 5000 : 8000);
                }
                break;
            case SDL_CODE_BEAM_RESTREAM_DONE:
                if ((uint32_t)(uintptr_t)event.user.data2 != m_BeamGeneration) break;
                // (A late event of an earlier session has nothing to finish)
                if (m_BeamRestreamThread != nullptr && !beamRestreamFinished(event.user.data1 != nullptr)) {
                    goto DispatchDeferredCleanup;
                }
                break;
            case SDL_CODE_BEAM_SWITCH_DONE:
                if ((uint32_t)(uintptr_t)event.user.data2 == m_BeamGeneration) beamDisplaySwitchFinished();
                break;
            case SDL_CODE_BEAM_SWITCH_NEXT:
                if ((uint32_t)(uintptr_t)event.user.data2 == m_BeamGeneration) beamFinishDisplaySwitch();
                break;
            case SDL_CODE_BEAM_MESSAGE:
                if ((uint32_t)(uintptr_t)event.user.data2 == m_BeamGeneration) beamShowMessage(*(QString*)event.user.data1);
                delete (QString*)event.user.data1;
                break;
            case SDL_CODE_BEAM_HIDE_MESSAGE:
                if ((uint32_t)(uintptr_t)event.user.data2 == m_BeamGeneration && SDL_TICKS_PASSED(SDL_GetTicks(), m_BeamMessageUntil)) {
                    m_OverlayManager.setOverlayState(Overlay::OverlayStatusUpdate, false);
                    m_OverlayManager.setOverlayColor(Overlay::OverlayStatusUpdate, {0xCC, 0x00, 0x00, 0xFF});
                    m_BeamMessageTimer = 0;
                }
                break;
            case SDL_CODE_BEAM_CLIPBOARD: {
                auto reply = static_cast<BeamClipboardReply*>(event.user.data1);
                if ((uint32_t)(uintptr_t)event.user.data2 == m_BeamGeneration && beamClipboardEnabled()) {
                    if (reply->sent) m_BeamClipboard.acknowledged(reply->serial, reply->text);
                    else m_BeamClipboard.remoteArrived(reply->serial, reply->text, SDL_GetTicks());
                }
                delete reply;
                break;
            }
            case SDL_CODE_GAMECONTROLLER_RUMBLE:
                m_InputHandler->rumble((uint16_t)(uintptr_t)event.user.data1,
                                       (uint16_t)((uintptr_t)event.user.data2 >> 16),
                                       (uint16_t)((uintptr_t)event.user.data2 & 0xFFFF));
                break;
            case SDL_CODE_GAMECONTROLLER_RUMBLE_TRIGGERS:
                m_InputHandler->rumbleTriggers((uint16_t)(uintptr_t)event.user.data1,
                                               (uint16_t)((uintptr_t)event.user.data2 >> 16),
                                               (uint16_t)((uintptr_t)event.user.data2 & 0xFFFF));
                break;
            case SDL_CODE_GAMECONTROLLER_SET_MOTION_EVENT_STATE:
                m_InputHandler->setMotionEventState((uint16_t)(uintptr_t)event.user.data1,
                                                    (uint8_t)((uintptr_t)event.user.data2 >> 16),
                                                    (uint16_t)((uintptr_t)event.user.data2 & 0xFFFF));
                break;
            case SDL_CODE_GAMECONTROLLER_SET_CONTROLLER_LED:
                m_InputHandler->setControllerLED((uint16_t)(uintptr_t)event.user.data1,
                                                 (uint8_t)((uintptr_t)event.user.data2 >> 16),
                                                 (uint8_t)((uintptr_t)event.user.data2 >> 8),
                                                 (uint8_t)((uintptr_t)event.user.data2));
                break;
            case SDL_CODE_GAMECONTROLLER_SET_ADAPTIVE_TRIGGERS:
                m_InputHandler->setAdaptiveTriggers((uint16_t)(uintptr_t)event.user.data1,
                                                    (DualSenseOutputReport *)event.user.data2);
                break;
            default:
                SDL_assert(false);
            }
            break;

        case SDL_WINDOWEVENT:
            // Early handling of some events
            // A startup fallback can replace the window. Ignore the old HWND's
            // focus/shown events instead of changing the replacement's input.
            if (event.window.windowID != SDL_GetWindowID(m_Window)) break;
            switch (event.window.event) {
            case SDL_WINDOWEVENT_FOCUS_LOST:
                if (m_Preferences->muteOnFocusLoss) {
                    m_AudioMuted = true;
                }
                m_InputHandler->notifyFocusLost();
                beamClipboardFromHost();
                break;
            case SDL_WINDOWEVENT_FOCUS_GAINED:
                if (m_Preferences->muteOnFocusLoss) {
                    m_AudioMuted = false;
                }
                m_InputHandler->notifyFocusGained();
                beamClipboardToHost();
                break;
            case SDL_WINDOWEVENT_LEAVE:
                m_InputHandler->notifyMouseLeave();
                break;
            }

            presence.runCallbacks();

            // Capture the mouse on SDL_WINDOWEVENT_ENTER if needed
            // (Beam: never in view-only mode, the mouse stays with the local desktop)
            if (needsFirstEnterCapture && event.window.event == SDL_WINDOWEVENT_ENTER) {
                if (!m_BeamViewOnly && !m_BeamBarShown && (!beamCompactMode() || m_BeamCompactHidden)) {
                    m_InputHandler->setCaptureActive(true);
                }
                needsFirstEnterCapture = false;
            }

            // We want to recreate the decoder for resizes (full-screen toggles) and the initial shown event.
            // We use SDL_WINDOWEVENT_SIZE_CHANGED rather than SDL_WINDOWEVENT_RESIZED because the latter doesn't
            // seem to fire when switching from windowed to full-screen on X11.
            if (event.window.event != SDL_WINDOWEVENT_SIZE_CHANGED &&
                (event.window.event != SDL_WINDOWEVENT_SHOWN || m_VideoDecoder != nullptr)) {
                // Check that the window display hasn't changed. If it has, we want
                // to recreate the decoder to allow it to adapt to the new display.
                // This will allow Pacer to pull the new display refresh rate.
#if SDL_VERSION_ATLEAST(2, 0, 18)
                // On SDL 2.0.18+, there's an event for this specific situation
                if (event.window.event != SDL_WINDOWEVENT_DISPLAY_CHANGED) {
                    break;
                }
#else
                // Prior to SDL 2.0.18, we must check the display index for each window event
                if (SDL_GetWindowDisplayIndex(m_Window) == currentDisplayIndex) {
                    break;
                }
#endif
            }
#ifdef Q_OS_WIN32
            // We can get a resize event after being minimized. Recreating the renderer at that time can cause
            // us to start drawing on the screen even while our window is minimized. Minimizing on Windows also
            // moves the window to -32000, -32000 which can cause a false window display index change. Avoid
            // that whole mess by never recreating the decoder if we're minimized.
            else if (SDL_GetWindowFlags(m_Window) & SDL_WINDOW_MINIMIZED) {
                break;
            }
#endif

            if (m_FlushingWindowEventsRef > 0) {
                // Ignore window events for renderer reset if flushing
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Dropping window event during flush: %d (%d %d)",
                            event.window.event,
                            event.window.data1,
                            event.window.data2);
                break;
            }

            // Beam: while reconnecting there is no decoder; it is created for the new stream
            if (m_BeamRestreamThread != nullptr) {
                break;
            }

            // Allow the renderer to handle the state change without being recreated
            if (m_VideoDecoder) {
                bool forceRecreation = false;

                WINDOW_STATE_CHANGE_INFO windowChangeInfo = {};
                windowChangeInfo.window = m_Window;

                if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                    windowChangeInfo.stateChangeFlags |= WINDOW_STATE_CHANGE_SIZE;

                    windowChangeInfo.width = event.window.data1;
                    windowChangeInfo.height = event.window.data2;
                }

                int newDisplayIndex = SDL_GetWindowDisplayIndex(m_Window);
                if (newDisplayIndex != currentDisplayIndex) {
                    windowChangeInfo.stateChangeFlags |= WINDOW_STATE_CHANGE_DISPLAY;

                    windowChangeInfo.displayIndex = newDisplayIndex;

                    // If the refresh rates have changed, we will need to go through the full
                    // decoder recreation path to ensure Pacer is switched to the new display
                    // and that we apply any V-Sync disablement rules that may be needed for
                    // this display.
                    SDL_DisplayMode oldMode, newMode;
                    if (SDL_GetCurrentDisplayMode(currentDisplayIndex, &oldMode) < 0 ||
                            SDL_GetCurrentDisplayMode(newDisplayIndex, &newMode) < 0 ||
                            oldMode.refresh_rate != newMode.refresh_rate) {
                        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                                    "Forcing renderer recreation due to refresh rate change between displays");
                        forceRecreation = true;
                    }
                }

                if (!forceRecreation && m_VideoDecoder->notifyWindowChanged(&windowChangeInfo)) {
                    // Update the window display mode based on our current monitor
                    // NB: Avoid a useless modeset by only doing this if it changed.
                    if (newDisplayIndex != currentDisplayIndex) {
                        currentDisplayIndex = newDisplayIndex;
                        updateOptimalWindowDisplayMode();
                    }

                    break;
                }
            }

            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Recreating renderer for window event: %d (%d %d)",
                        event.window.event,
                        event.window.data1,
                        event.window.data2);

            // Fall through
        case SDL_RENDER_DEVICE_RESET:

            if (event.type != SDL_WINDOWEVENT && m_BeamRestreamThread != nullptr) {
                // Beam: the decoder is created once the new stream is up
                break;
            }

            if (event.type != SDL_WINDOWEVENT) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "Recreating renderer by internal request: %d",
                            event.type);
            }

            SDL_LockMutex(m_DecoderLock);

            // Destroy the old decoder
            delete m_VideoDecoder;

            // Insert a barrier to discard any additional window events
            // that could cause the renderer to be and recreated again.
            // We don't use SDL_FlushEvent() here because it could cause
            // important events to be lost.
            flushWindowEvents();

            // Update the window display mode based on our current monitor
            // NB: Avoid a useless modeset by only doing this if it changed.
            if (currentDisplayIndex != SDL_GetWindowDisplayIndex(m_Window)) {
                currentDisplayIndex = SDL_GetWindowDisplayIndex(m_Window);
                updateOptimalWindowDisplayMode();
            }

            // Now that the old decoder is dead, flush any events it may
            // have queued to reset itself (if this reset was the result
            // of device loss or an internal error).
            SDL_PumpEvents();
            SDL_FlushEvent(SDL_RENDER_DEVICE_RESET);

            {
                // If the stream exceeds the display refresh rate (plus some slack),
                // forcefully disable V-sync to allow the stream to render faster
                // than the display.
                int displayHz = StreamUtils::getDisplayRefreshRate(m_Window);
                bool enableVsync = m_Preferences->enableVsync;
                if (displayHz + 5 < m_StreamConfig.fps) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                "Disabling V-sync because refresh rate limit exceeded");
                    enableVsync = false;
                }

                // Choose a new decoder (hopefully the same one, but possibly
                // not if a GPU was removed or something).
                beamStopPreDecoderDrain();
                const auto createDecoder = [&] {
                    return chooseDecoder(m_Preferences->videoDecoderSelection,
                                         m_Preferences->rendererSelection,
                                         m_Window, m_ActiveVideoFormat, m_ActiveVideoWidth,
                                         m_ActiveVideoHeight, m_ActiveVideoFrameRate,
                                         enableVsync,
                                         enableVsync && m_Preferences->framePacing,
                                         false, m_VideoDecoder);
                };
                bool created = createDecoder();
#if defined(Q_OS_WIN32) && defined(HAVE_LIBPLACEBO_VULKAN)
                const auto isHardware = [&] { return m_VideoDecoder && m_VideoDecoder->isHardwareAccelerated(); };
                created = m_BeamWindowFallback.recover(created, m_BeamPip == nullptr, [&] {
                    // Only startup may replace the HWND: active PiP hooks must keep their window.
                    // Retry only a total decoder failure; a working software fallback stays.
                    // Stage the replacement first. No new connection or transport restart.
                    if (m_VideoCallbacks.capabilities & CAPABILITY_PULL_RENDERER) beamStartPreDecoderDrain();
                    int fallbackX, fallbackY, fallbackWidth, fallbackHeight;
                    SDL_GetWindowPosition(m_Window, &fallbackX, &fallbackY);
                    SDL_GetWindowSize(m_Window, &fallbackWidth, &fallbackHeight);
                    const Uint32 oldFlags = SDL_GetWindowFlags(m_Window);
                    if (oldFlags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED)) {
                        // This is the first decoder: retain the startup normal rectangle,
                        // so leaving fullscreen/maximized later still restores that size.
                        fallbackX = x; fallbackY = y; fallbackWidth = width; fallbackHeight = height;
                    }
                    const Uint32 fallbackFlags = SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE |
                        SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN |
                        (oldFlags & (SDL_WINDOW_BORDERLESS | SDL_WINDOW_SKIP_TASKBAR | SDL_WINDOW_ALWAYS_ON_TOP));
                    SDL_Window* replacement = SDL_CreateWindow(windowName.c_str(), fallbackX, fallbackY,
                                                                fallbackWidth, fallbackHeight, fallbackFlags);
                    if (!replacement) {
                        beamStopPreDecoderDrain();
                        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Beam: Vulkan window retry failed: %s", SDL_GetError());
                        return false;
                    }
                    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Beam: retrying startup decoder with a Vulkan-capable window");
                    const bool captured = m_InputHandler->isCaptureActive();
                    m_InputHandler->raiseAllInputs();
                    m_InputHandler->setCaptureActive(false);
                    delete m_VideoDecoder;
                    m_VideoDecoder = nullptr;
                    SDL_Window* previous = m_Window;
                    // Leave exclusive mode before transferring it to the replacement window.
                    if (oldFlags & SDL_WINDOW_FULLSCREEN) SDL_SetWindowFullscreen(previous, 0);
                    m_Window = replacement;
                    m_InputHandler->setWindow(m_Window);
                    if (iconSurface) SDL_SetWindowIcon(m_Window, iconSurface);
                    updateOptimalWindowDisplayMode();
                    if (oldFlags & SDL_WINDOW_FULLSCREEN) SDL_SetWindowFullscreen(m_Window, oldFlags & SDL_WINDOW_FULLSCREEN_DESKTOP);
                    else if (oldFlags & SDL_WINDOW_MAXIMIZED) SDL_MaximizeWindow(m_Window);
                    if (!(oldFlags & SDL_WINDOW_HIDDEN)) SDL_ShowWindow(m_Window);
                    SDL_DestroyWindow(previous);
                    currentDisplayIndex = SDL_GetWindowDisplayIndex(m_Window);
                    needsPostDecoderCreationCapture = needsPostDecoderCreationCapture || captured;
                    flushWindowEvents();
                    beamStopPreDecoderDrain();
                    return true;
                }, createDecoder, isHardware);
                if (m_BeamWindowFallback.takeProvenHardware()) {
                    BeamDecoderCacheStore::rememberVulkanWindow(m_BeamWindowFingerprint);
                }
#endif
                if (!created) {
                    beamVerifyDecoderCache(false);
                    SDL_UnlockMutex(m_DecoderLock);
                    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                                 "Failed to recreate decoder after reset");
                    emit displayLaunchError(tr("Unable to initialize video decoder. Please check your streaming settings and try again."));
                    goto DispatchDeferredCleanup;
                }
                beamVerifyDecoderCache(true);

                // As of SDL 2.0.12, SDL_RecreateWindow() doesn't carry over mouse capture
                // or mouse hiding state to the new window. By capturing after the decoder
                // is set up, this ensures the window re-creation is already done.
                if (needsPostDecoderCreationCapture) {
                    if (!m_BeamViewOnly && !m_BeamBarShown && (!beamCompactMode() || m_BeamCompactHidden)) {
                        m_InputHandler->setCaptureActive(true);
                    }
                    needsPostDecoderCreationCapture = false;
                }
            }

            // Re-upload the local menu/launcher to a recreated rendering device.
            beamRenderBar(true);

            // Request an IDR frame to complete the reset
            LiRequestIdrFrame();

            // Set HDR mode. We may miss the callback if we're in the middle
            // of recreating our decoder at the time the HDR transition happens.
            m_VideoDecoder->setHdrMode(LiGetCurrentHostDisplayHdrMode());

            // After a window resize, we need to reset the pointer lock region
            m_InputHandler->updatePointerRegionLock();

            SDL_UnlockMutex(m_DecoderLock);
            break;

        case SDL_KEYUP:
        case SDL_KEYDOWN:
            presence.runCallbacks();
            m_InputHandler->handleKeyEvent(&event.key);
            break;
        // Desktop input follows view mode; controllers require their separate server grant.
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            presence.runCallbacks();
            if (!m_BeamViewOnly) {
                m_InputHandler->handleMouseButtonEvent(&event.button);
            }
            break;
        case SDL_MOUSEMOTION:
            if (!m_BeamViewOnly) {
                m_InputHandler->handleMouseMotionEvent(&event.motion);
            }
            break;
        case SDL_MOUSEWHEEL:
            if (!m_BeamViewOnly) {
                m_InputHandler->handleMouseWheelEvent(&event.wheel);
            }
            break;
        case SDL_CONTROLLERAXISMOTION:
            if (beamGamepadAllowed()) {
                m_InputHandler->handleControllerAxisEvent(&event.caxis);
            }
            break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP:
            presence.runCallbacks();
            if (beamGamepadAllowed()) {
                m_InputHandler->handleControllerButtonEvent(&event.cbutton);
            }
            break;
#if SDL_VERSION_ATLEAST(2, 0, 14)
        case SDL_CONTROLLERSENSORUPDATE:
            if (beamGamepadAllowed()) {
                m_InputHandler->handleControllerSensorEvent(&event.csensor);
            }
            break;
        case SDL_CONTROLLERTOUCHPADDOWN:
        case SDL_CONTROLLERTOUCHPADUP:
        case SDL_CONTROLLERTOUCHPADMOTION:
            if (beamGamepadAllowed()) {
                m_InputHandler->handleControllerTouchpadEvent(&event.ctouchpad);
            }
            break;
#endif
#if SDL_VERSION_ATLEAST(2, 24, 0)
        case SDL_JOYBATTERYUPDATED:
            m_InputHandler->handleJoystickBatteryEvent(&event.jbattery);
            break;
#endif
        case SDL_CONTROLLERDEVICEADDED:
        case SDL_CONTROLLERDEVICEREMOVED:
            m_InputHandler->handleControllerDeviceEvent(&event.cdevice);
            break;
        case SDL_JOYDEVICEADDED:
            m_InputHandler->handleJoystickArrivalEvent(&event.jdevice);
            break;
        case SDL_FINGERDOWN:
        case SDL_FINGERMOTION:
        case SDL_FINGERUP:
            if (!m_BeamViewOnly) {
                m_InputHandler->handleTouchFingerEvent(&event.tfinger);
            }
            break;
        case SDL_DISPLAYEVENT:
            switch (event.display.event) {
            case SDL_DISPLAYEVENT_CONNECTED:
            case SDL_DISPLAYEVENT_DISCONNECTED:
                m_InputHandler->updatePointerRegionLock();
                break;
            }
            break;
        }
    }

DispatchDeferredCleanup:
    beamSetDrawing(false, false);
    m_BeamDrawing.reset();
    m_BeamNetwork->stop();
    // Close only our embedded helper before destroying its native parent window.
    m_BeamPip.reset();
    // Beam: a reconnect for another screen may still be running
    beamStopRestream();
    beamStopDisplaySwitch();
    m_BeamClipboard.cancel();
    if (m_BeamMessageTimer) { SDL_RemoveTimer(m_BeamMessageTimer); m_BeamMessageTimer = 0; }

    // Switch back to synchronous logging mode
    StreamUtils::exitAsyncLoggingMode();

    // Beam: close the screen switcher
    m_BeamDiagnostics.poll(SDL_GetTicks());
    m_BeamDiagnostics.save("finished");
    beamHideBar(false);
    delete m_BeamBar;
    m_BeamBar = nullptr;

    // Uncapture the mouse and hide the window immediately,
    // so we can return to the Qt GUI ASAP.
    m_InputHandler->setCaptureActive(false);
    SDL_EnableScreenSaver();
    SDL_SetHint(SDL_HINT_TIMER_RESOLUTION, "0");
    if (QGuiApplication::platformName() == "eglfs") {
        QGuiApplication::restoreOverrideCursor();
    }

    // Raise any keys that are still down
    m_InputHandler->raiseAllKeys();

    // Destroy the input handler now. This must be destroyed
    // before allowwing the UI to continue execution or it could
    // interfere with SDLGamepadKeyNavigation.
    delete m_InputHandler;
    m_InputHandler = nullptr;

    // Destroy the decoder, since this must be done on the main thread
    // NB: This must happen before LiStopConnection() for pull-based
    // decoders.
    SDL_LockMutex(m_DecoderLock);
    delete m_VideoDecoder;
    m_VideoDecoder = nullptr;
    SDL_UnlockMutex(m_DecoderLock);

    // Propagate state changes from the SDL window back to the Qt window
    //
    // NB: We're making a conscious decision not to propagate the maximized
    // or normal state of the window here. The thinking is that users may
    // routinely maximize the streaming window simply to view the stream
    // in a larger window, but they don't necessarily want the UI in such
    // a large window.
    if (!m_IsFullScreen && m_QtWindow != nullptr && m_Window != nullptr) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
        if (SDL_GetWindowFlags(m_Window) & SDL_WINDOW_MINIMIZED) {
            m_QtWindow->setWindowStates(m_QtWindow->windowStates() | Qt::WindowMinimized);
        }
        else if (m_QtWindow->windowStates() & Qt::WindowMinimized) {
            m_QtWindow->setWindowStates(m_QtWindow->windowStates() & ~Qt::WindowMinimized);
        }
#else
        if (SDL_GetWindowFlags(m_Window) & SDL_WINDOW_MINIMIZED) {
            m_QtWindow->setWindowState(Qt::WindowMinimized);
        }
        else if (m_QtWindow->windowState() & Qt::WindowMinimized) {
            m_QtWindow->setWindowState(Qt::WindowNoState);
        }
#endif
    }

    // This must be called after the decoder is deleted, because
    // the renderer may want to interact with the window
    SDL_DestroyWindow(m_Window);

    if (iconSurface != nullptr) {
        SDL_FreeSurface(iconSurface);
    }

    SDL_QuitSubSystem(SDL_INIT_VIDEO);

    // Cleanup can take a while, so dispatch it to a worker thread.
    // When it is complete, it will release our s_ActiveSessionSemaphore
    // reference.
    QThreadPool::globalInstance()->start(new DeferredSessionCleanupTask(this));
}
