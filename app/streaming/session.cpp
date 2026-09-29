#include "session.h"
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
#define SDL_CODE_BEAM_BAR_DWELL 201
#define SDL_CODE_BEAM_HINT 202
#define SDL_CODE_BEAM_EDGE_PAN 203
#define SDL_CODE_BEAM_RESTREAM_DONE 204
#define SDL_CODE_BEAM_RESIZE_DONE 205
#define SDL_CODE_BEAM_CLIPBOARD 206

// Beam: how long the pointer rests at the top edge before the screen switcher opens
#define BEAM_BAR_DWELL_MS 300

#include <openssl/rand.h>

#include <QtEndian>
#include <functional>
#include <QCoreApplication>
#include <QThreadPool>
#include <QSvgRenderer>
#include <QPainter>
#include <QImage>
#include <QGuiApplication>
#include <QCursor>
#include <QScreen>
#include <QHostAddress>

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
    Session::clSetAdaptiveTriggers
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

    return 0;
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
        // Beam: while the stream changes size, frames of the old size are dropped
        if (decoder != nullptr && s_ActiveSession->beamAcceptFrame(du)) {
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
    IVideoDecoder* decoder;

    if (!chooseDecoder(vds,
                       StreamingPreferences::RS_PROBE_ONLY,
                       window, videoFormat, width, height, frameRate,
                       false, false, true, decoder)) {
        return DecoderAvailability::None;
    }

    bool hw = decoder->isHardwareAccelerated();

    delete decoder;

    return hw ? DecoderAvailability::Hardware : DecoderAvailability::Software;
}

bool Session::populateDecoderProperties(SDL_Window* window)
{
    IVideoDecoder* decoder;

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

    m_VideoCallbacks.capabilities = decoder->getDecoderCapabilities();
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
        m_StreamConfig.colorSpace = decoder->getDecoderColorspace();
    }

    if (Utils::getEnvironmentVariableOverride("COLOR_RANGE_OVERRIDE", &m_StreamConfig.colorRange)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Using color range override: %d",
                    m_StreamConfig.colorRange);
    }
    else {
        m_StreamConfig.colorRange = decoder->getDecoderColorRange();
    }

    if (decoder->isAlwaysFullScreen()) {
        m_IsFullScreen = true;
    }

    delete decoder;

    return true;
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
      m_BeamBarPinned(false),
      m_BeamBarRestoreCapture(false),
      m_BeamBarHover(-1),
      m_BeamBarDwellTimer(0),
      m_BeamDisplayAppId(app.id),
      m_BeamPanorama(false),
      m_BeamPanoramaWidth(0),
      m_BeamPanoramaHeight(0),
      m_BeamStreamWidth(0),
      m_BeamStreamHeight(0),
      m_BeamStreamFps(0),
      m_BeamPan(0.0f),
      m_BeamPanVersion(0),
      m_BeamPanSupported(false),
      m_BeamScrollShown(false),
      m_BeamScrollHover(false),
      m_BeamScrollDragging(false),
      m_BeamScrollGrab(0),
      m_BeamEdgeTimer(0),
      m_BeamEdgeDirection(0),
      m_BeamRestreamThread(nullptr),
      m_BeamResizePending(false),
      m_BeamWaitIdr(false),
      m_BeamResizeFirstFrame(0),
      m_BeamUnstableNetwork(false),
      m_BeamClipboardHostSeq(0)
{
}

void Session::setBeamPanorama(int desktopWidth, int desktopHeight)
{
    m_BeamPanorama = desktopWidth > 0 && desktopHeight > 0;
    m_BeamPanoramaWidth = desktopWidth;
    m_BeamPanoramaHeight = desktopHeight;
}

void Session::setBeamStreamSize(int width, int height)
{
    m_BeamStreamWidth = width;
    m_BeamStreamHeight = height;
}

void Session::setBeamFrameRate(int fps)
{
    m_BeamStreamFps = fps;
}

void Session::beamSetPanSupported(bool supported)
{
    m_BeamPanSupported = supported;
}

bool Session::beamPanGeometry(int windowWidth, int windowHeight, double& visible, double& start)
{
    if (!m_BeamPanorama || !m_BeamPanSupported || windowWidth <= 0 || windowHeight <= 0 ||
            m_StreamConfig.width <= 0 || m_StreamConfig.height <= 0) {
        return false;
    }

    // The picture fills the window's height; wider than the window, it scrolls
    const double scaledWidth = (double)m_StreamConfig.width * windowHeight / m_StreamConfig.height;
    if (scaledWidth <= windowWidth + 0.5) {
        return false;
    }

    visible = windowWidth / scaledWidth;
    start = m_BeamPan.load() * (1.0 - visible);
    return true;
}

bool Session::beamWindowToStream(int x, int y, int windowWidth, int windowHeight, int& streamX, int& streamY)
{
    double visible, start;
    if (!beamPanGeometry(windowWidth, windowHeight, visible, start)) {
        return false;
    }

    streamX = (int)((start + visible * qBound(0, x, windowWidth) / windowWidth) * m_StreamConfig.width);
    streamY = (int)((double)qBound(0, y, windowHeight) * m_StreamConfig.height / windowHeight);
    return true;
}

void Session::beamSetPan(double position)
{
    const float clamped = (float)qBound(0.0, position, 1.0);
    if (clamped == m_BeamPan.load()) {
        return;
    }
    m_BeamPan = clamped;
    m_BeamPanVersion++;
    beamRenderScroll();
}

void Session::beamPanByPixels(int windowPixels)
{
    int windowWidth, windowHeight;
    SDL_GetWindowSize(m_Window, &windowWidth, &windowHeight);

    double visible, start;
    if (!beamPanGeometry(windowWidth, windowHeight, visible, start)) {
        return;
    }

    // Scrollable distance in window pixels
    const double scaledWidth = windowWidth / visible;
    const double range = scaledWidth - windowWidth;
    beamSetPan(m_BeamPan.load() + windowPixels / range);
}

void Session::beamPanBy(int direction)
{
    int windowWidth, windowHeight;
    SDL_GetWindowSize(m_Window, &windowWidth, &windowHeight);
    beamPanByPixels(direction * windowWidth);
}

bool Session::beamScrollRect(SDL_Rect& track, SDL_Rect& thumb)
{
    int windowWidth, windowHeight;
    SDL_GetWindowSize(m_Window, &windowWidth, &windowHeight);

    double visible, start;
    if (!beamPanGeometry(windowWidth, windowHeight, visible, start)) {
        return false;
    }

    const int height = (int)(16 * beamUiScale());
    track = {0, windowHeight - height, windowWidth, height};
    const int thumbWidth = qMax((int)(visible * windowWidth), height * 3);
    thumb = {(int)(m_BeamPan.load() * (windowWidth - thumbWidth)), track.y, thumbWidth, height};
    return true;
}

void Session::beamRenderScroll()
{
    SDL_Rect track, thumb;
    if (!beamScrollRect(track, thumb)) {
        if (m_BeamScrollShown) {
            m_BeamScrollShown = false;
            m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamScroll, nullptr);
        }
        return;
    }

    if (m_BeamBar == nullptr) {
        m_BeamBar = new BeamBar();
    }
    SDL_Surface* surface = m_BeamBar->renderScrollbar(track.w, track.h, thumb.x, thumb.w,
                                                      m_BeamScrollHover || m_BeamScrollDragging);
    if (surface != nullptr) {
        m_BeamScrollShown = true;
        m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamScroll, surface);
    }
}

bool Session::beamScrollHandleEvent(const SDL_Event& event)
{
    if (!m_BeamPanorama) {
        return false;
    }

    SDL_Rect track, thumb;
    const bool pannable = beamScrollRect(track, thumb);
    auto inRect = [](const SDL_Rect& r, int x, int y) {
        return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
    };

    switch (event.type) {
    case SDL_MOUSEBUTTONDOWN:
        if (!pannable || event.button.which == SDL_TOUCH_MOUSEID || SDL_GetRelativeMouseMode() ||
                event.button.button != SDL_BUTTON_LEFT || !inRect(track, event.button.x, event.button.y)) {
            return false;
        }
        if (inRect(thumb, event.button.x, event.button.y)) {
            m_BeamScrollDragging = true;
            m_BeamScrollGrab = event.button.x - thumb.x;
        }
        else {
            // A click on the track brings that part into view
            beamSetPan((double)(event.button.x - thumb.w / 2) / qMax(1, track.w - thumb.w));
        }
        beamRenderScroll();
        return true;

    case SDL_MOUSEBUTTONUP:
        if (m_BeamScrollDragging && event.button.button == SDL_BUTTON_LEFT) {
            m_BeamScrollDragging = false;
            beamRenderScroll();
            return true;
        }
        return pannable && event.button.which != SDL_TOUCH_MOUSEID && !SDL_GetRelativeMouseMode() &&
               inRect(track, event.button.x, event.button.y);

    case SDL_MOUSEMOTION:
    {
        if (!pannable || event.motion.which == SDL_TOUCH_MOUSEID || SDL_GetRelativeMouseMode()) {
            return false;
        }
        if (m_BeamScrollDragging) {
            beamSetPan((double)(event.motion.x - m_BeamScrollGrab) / qMax(1, track.w - thumb.w));
            return true;
        }

        const bool hover = inRect(track, event.motion.x, event.motion.y);
        if (hover != m_BeamScrollHover) {
            m_BeamScrollHover = hover;
            beamRenderScroll();
        }

        // Resting at a side edge scrolls that way, so the pointer can reach everything
        const int direction = event.motion.x <= 1 ? -1 : (event.motion.x >= track.w - 2 ? 1 : 0);
        if (direction != m_BeamEdgeDirection) {
            m_BeamEdgeDirection = direction;
            if (m_BeamEdgeTimer != 0) {
                SDL_RemoveTimer(m_BeamEdgeTimer);
                m_BeamEdgeTimer = 0;
            }
            if (direction != 0) {
                m_BeamEdgeTimer = SDL_AddTimer(16, [](Uint32 interval, void*) -> Uint32 {
                    SDL_Event pan = {};
                    pan.type = SDL_USEREVENT;
                    pan.user.code = SDL_CODE_BEAM_EDGE_PAN;
                    SDL_PushEvent(&pan);
                    return interval;
                }, nullptr);
            }
        }

        if (hover) {
            // The pointer is on the scroll bar, not on the host's screen
            SDL_ShowCursor(SDL_ENABLE);
            return true;
        }
        return false;
    }

    case SDL_MOUSEWHEEL:
    {
        if (!pannable || SDL_GetRelativeMouseMode()) {
            return false;
        }
        int x, y;
        SDL_GetMouseState(&x, &y);
        if (!inRect(track, x, y)) {
            return false;
        }
        const int steps = event.wheel.y != 0 ? -event.wheel.y : event.wheel.x;
        beamPanByPixels(steps * track.w / 8);
        return true;
    }

    case SDL_WINDOWEVENT:
        if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
            beamRenderScroll();
        }
        else if (event.window.event == SDL_WINDOWEVENT_LEAVE || event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            m_BeamEdgeDirection = 0;
            if (m_BeamEdgeTimer != 0) {
                SDL_RemoveTimer(m_BeamEdgeTimer);
                m_BeamEdgeTimer = 0;
            }
        }
        return false;
    }

    return false;
}

// Beam: stream size, frame rate and bitrate for a screen. "All screens" comes at the
// window's height and as wide as the host's desktop (it scrolls sideways); the virtual
// screen is streamed at its own size and refresh rate; other screens as in the settings.
BeamStreamSize Session::beamStreamSize(bool panorama, int panoramaWidth, int panoramaHeight,
                                       int fixedWidth, int fixedHeight, int fixedFps) const
{
    BeamStreamSize size = {m_Preferences->width, m_Preferences->height, m_Preferences->fps, m_Preferences->bitrateKbps};

    if (panorama && panoramaWidth > 0 && panoramaHeight > 0) {
        int height = qMin(m_Preferences->height, panoramaHeight);
        int width = (int)qRound((double)panoramaWidth * height / panoramaHeight);
        if (width > 4096) {
            // The widest picture every H.264 decoder takes
            height = (int)qRound((double)panoramaHeight * 4096 / panoramaWidth);
            width = 4096;
        }
        fixedWidth = width & ~1;
        fixedHeight = height & ~1;
    }
    if (fixedWidth > 0 && fixedHeight > 0) {
        size.width = fixedWidth;
        size.height = fixedHeight;
    }
    if (fixedFps > 0) {
        size.fps = fixedFps;
    }

    if ((fixedWidth > 0 && fixedHeight > 0) || size.fps != m_Preferences->fps) {
        // Same quality per pixel and per frame as the chosen resolution and frame rate
        double ratio = ((double)size.width * size.height) /
                       ((double)m_Preferences->width * m_Preferences->height);
        const int prefsRateBitrate = StreamingPreferences::getDefaultBitrate(m_Preferences->width, m_Preferences->height,
                                                                             m_Preferences->fps, m_Preferences->enableYUV444);
        if (prefsRateBitrate > 0) {
            ratio *= (double)StreamingPreferences::getDefaultBitrate(m_Preferences->width, m_Preferences->height,
                                                                     size.fps, m_Preferences->enableYUV444) /
                     prefsRateBitrate;
        }
        size.bitrate = qBound(500, (int)(m_Preferences->bitrateKbps * ratio), 150000);
    }
    return size;
}

BeamStreamSize Session::beamStreamSizeFor(const NvApp& display) const
{
    if (display.beamVirtual) {
        return beamStreamSize(false, 0, 0, m_Preferences->beamVirtualWidth, m_Preferences->beamVirtualHeight,
                              m_Preferences->beamVirtualFps);
    }
    return beamStreamSize(display.beamAll, display.beamWidth, display.beamHeight, 0, 0, 0);
}

void Session::beamApplyStreamSize()
{
    const BeamStreamSize size = beamStreamSize(m_BeamPanorama, m_BeamPanoramaWidth, m_BeamPanoramaHeight,
                                               m_BeamStreamWidth, m_BeamStreamHeight, m_BeamStreamFps);
    m_StreamConfig.width = size.width;
    m_StreamConfig.height = size.height;
    m_StreamConfig.fps = size.fps;
    m_StreamConfig.bitrate = size.bitrate;
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: stream %dx%d, %d fps, bitrate %d kbps",
                size.width, size.height, size.fps, size.bitrate);
}

// Beam: this screen is streamed from now on; its stream size is in m_StreamConfig
void Session::beamSetTarget(const NvApp& display)
{
    m_App = display;
    m_BeamDisplayAppId = display.id;

    m_BeamPanorama = display.beamAll && display.beamWidth > 0 && display.beamHeight > 0;
    m_BeamPanoramaWidth = display.beamWidth;
    m_BeamPanoramaHeight = display.beamHeight;
    m_BeamStreamWidth = display.beamVirtual ? m_Preferences->beamVirtualWidth : 0;
    m_BeamStreamHeight = display.beamVirtual ? m_Preferences->beamVirtualHeight : 0;
    m_BeamStreamFps = display.beamVirtual ? m_Preferences->beamVirtualFps : 0;
    beamApplyStreamSize();

    // Scrolling starts over at the left edge, and only if the new picture scrolls
    m_BeamPan = 0.0f;
    m_BeamPanVersion++;
    m_BeamPanSupported = false;
    m_BeamScrollHover = false;
    m_BeamScrollDragging = false;
    m_BeamEdgeDirection = 0;
    if (m_BeamEdgeTimer != 0) {
        SDL_RemoveTimer(m_BeamEdgeTimer);
        m_BeamEdgeTimer = 0;
    }
    m_BeamScrollShown = false;
    m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamScroll, nullptr);

    m_InputHandler->setStreamSize(m_StreamConfig.width, m_StreamConfig.height);
    m_InputHandler->setAbsoluteMouseMode(m_BeamPanorama || m_Preferences->absoluteMouseMode);
}

// Beam: "Экран 2" / the scroll hint once the picture of another screen is up
static void pushBeamSwitchHint()
{
    SDL_AddTimer(1000, [](Uint32, void*) -> Uint32 {
        SDL_Event hint = {};
        hint.type = SDL_USEREVENT;
        hint.user.code = SDL_CODE_BEAM_HINT;
        hint.user.data1 = (void*)1;
        SDL_PushEvent(&hint);
        return 0;
    }, nullptr);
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
        LiStopConnection();
        m_Session->m_VideoCallbacks = m_Session->m_BeamVideoCallbacks;
        m_Session->m_AudioCallbacks = m_Session->m_BeamAudioCallbacks;
        const bool success = m_Session->startConnectionAsync();

        SDL_Event done = {};
        done.type = SDL_USEREVENT;
        done.user.code = SDL_CODE_BEAM_RESTREAM_DONE;
        done.user.data1 = success ? (void*)1 : nullptr;
        SDL_PushEvent(&done);
    }

    Session* m_Session;
};

void Session::beamRestream(const NvApp& display, const QString& label)
{
    // The other screen needs another frame rate, or the server cannot change the stream
    // size in the session (older versions). The window stays: only the stream is
    // started again, like after a lost render device.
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

    pushBeamSwitchHint();
    return true;
}

void Session::beamResizeFinished(bool switched, int firstFrame)
{
    if (!switched) {
        m_BeamResizePending = false;
        LiRequestIdrFrame();
        return;
    }

    if (firstFrame < 0) {
        // An older server switched the screen but kept the stream size: start the stream
        // again at the new size (in this window)
        m_BeamResizePending = false;
        beamRestream(m_BeamSwitchTarget, m_BeamSwitchLabel);
        return;
    }

    // Frames of the old size must not reach the decoder of the new one: from here on
    // the decoder takes frames from the first IDR frame at the new size
    SDL_LockMutex(m_DecoderLock);
    delete m_VideoDecoder;
    m_VideoDecoder = nullptr;
    m_BeamResizeFirstFrame = firstFrame;
    m_BeamWaitIdr = true;
    m_BeamResizePending = false;
    SDL_UnlockMutex(m_DecoderLock);

    // No decoder exists until the reset below, so the renderer reads none of this meanwhile
    beamSetTarget(m_BeamSwitchTarget);
    m_ActiveVideoWidth = m_StreamConfig.width;
    m_ActiveVideoHeight = m_StreamConfig.height;

    // Create the decoder at the new size; it asks for an IDR frame
    SDL_Event reset = {};
    reset.type = SDL_RENDER_DEVICE_RESET;
    SDL_PushEvent(&reset);

    pushBeamSwitchHint();
}

bool Session::beamAcceptFrame(const DECODE_UNIT* du)
{
    if (m_BeamResizePending) {
        return false;
    }
    if (m_BeamWaitIdr) {
        if ((int)(du->frameNumber - m_BeamResizeFirstFrame) < 0 || du->frameType != FRAME_TYPE_IDR) {
            return false;
        }
        m_BeamWaitIdr = false;
    }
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
          m_Quiet(quiet)
    {
    }

    void run() override
    {
        QString text = m_SuccessText;
        try {
            NvHTTP http(m_Computer);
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
        if (Session* session = Session::get(); session != nullptr && !m_Quiet && !text.isEmpty()) {
            session->beamShowMessage(text);
        }
    }

private:
    NvComputer* m_Computer;
    std::function<void(NvHTTP&)> m_Action;
    QString m_SuccessText;
    bool m_Quiet;
};

void Session::beamResize(const NvApp& display, const QString& label, const BeamStreamSize& size)
{
    // The server switches the screen and starts its encoder over at the new size, in
    // this session. Meanwhile the decoder gets nothing, so the last picture stays.
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: %s at %dx%d in this session",
                label.toUtf8().constData(), size.width, size.height);
    m_BeamResizePending = true;
    m_BeamSwitchTarget = display;
    m_BeamSwitchLabel = label;

    const int appId = display.id;
    const bool isVirtual = display.beamVirtual;
    const BeamStreamSize virtualMode = {m_Preferences->beamVirtualWidth, m_Preferences->beamVirtualHeight,
                                        m_Preferences->beamVirtualFps, 0};
    QThreadPool::globalInstance()->start(new BeamControlTask(m_Computer, [appId, size, isVirtual, virtualMode](NvHTTP& http) {
        SDL_Event done = {};
        done.type = SDL_USEREVENT;
        done.user.code = SDL_CODE_BEAM_RESIZE_DONE;
        try {
            const int firstFrame = http.beamSwitchDisplay(appId, &size, isVirtual ? &virtualMode : nullptr);
            done.user.data1 = (void*)(intptr_t)firstFrame;
            done.user.data2 = (void*)1;
            SDL_PushEvent(&done);
        } catch (...) {
            // Refused: the stream goes on as it was; the reason is shown over the video
            SDL_PushEvent(&done);
            throw;
        }
    }, QString()));
}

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
    if (!beamClipboardEnabled() || !SDL_HasClipboardText()) {
        return;
    }
    // Clipboard viewers open the clipboard for a moment after every change; SDL gives
    // up at once and returns an empty text then
    QString text;
    for (int attempt = 0; attempt < 10 && text.isEmpty(); attempt++) {
        if (attempt > 0) {
            SDL_Delay(20);
        }
        char* raw = SDL_GetClipboardText();
        text = QString::fromUtf8(raw != nullptr ? raw : "");
        SDL_free(raw);
    }
    // Unchanged since the last exchange, or too long for the server
    if (text.isEmpty() || text == m_BeamClipboardSynced || text.size() > 2 * 1024 * 1024) {
        return;
    }
    // Counts as sent once the server confirms (a refusal leaves it for the next focus)
    m_BeamClipboardSending = text;

    QThreadPool::globalInstance()->start(new BeamControlTask(m_Computer, [text](NvHTTP& http) {
        const quint32 sequence = http.beamSetClipboard(text);
        SDL_Event event = {};
        event.type = SDL_USEREVENT;
        event.user.code = SDL_CODE_BEAM_CLIPBOARD;
        event.user.data2 = (void*)(uintptr_t)sequence;
        SDL_PushEvent(&event);
    }, QString(), true));
}

// Called on the main thread when the stream window loses the focus
void Session::beamClipboardFromHost()
{
    if (!beamClipboardEnabled()) {
        return;
    }
    const quint32 known = m_BeamClipboardHostSeq;
    QThreadPool::globalInstance()->start(new BeamControlTask(m_Computer, [known](NvHTTP& http) {
        QString text;
        quint32 sequence = 0;
        // Only text copied on the server since the last exchange
        if (!http.beamGetClipboard(text, sequence) || sequence == known) {
            return;
        }
        SDL_Event event = {};
        event.type = SDL_USEREVENT;
        event.user.code = SDL_CODE_BEAM_CLIPBOARD;
        event.user.data1 = new QString(text);
        event.user.data2 = (void*)(uintptr_t)sequence;
        if (SDL_PushEvent(&event) != 1) {
            delete (QString*)event.user.data1;
        }
    }, QString(), true));
}

// On the main thread: the server's clipboard sequence number after an exchange, and
// with it the server's text to put here (or nullptr after sending ours)
void Session::beamClipboardArrived(QString* text, quint32 sequence)
{
    m_BeamClipboardHostSeq = sequence;
    if (text == nullptr) {
        m_BeamClipboardSynced = m_BeamClipboardSending;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: clipboard to the host (%d characters)", (int)m_BeamClipboardSynced.size());
        return;
    }
    // Turned off (or view only) meanwhile
    if (!beamClipboardEnabled()) {
        delete text;
        return;
    }
    const QByteArray utf8 = text->toUtf8();
    bool set = false;
    for (int attempt = 0; attempt < 10 && !set; attempt++) {
        if (attempt > 0) {
            SDL_Delay(20);
        }
        set = SDL_SetClipboardText(utf8.constData()) == 0;
    }
    if (set) {
        m_BeamClipboardSynced = *text;
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: clipboard from the host (%d characters)", (int)text->size());
    }
    else {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Beam: clipboard from the host not set: %s", SDL_GetError());
    }
    delete text;
}

// Beam: tell the event loop which display is streamed now
static void pushBeamDisplayChanged(int appId)
{
    SDL_Event event = {};
    event.type = SDL_USEREVENT;
    event.user.code = SDL_CODE_BEAM_DISPLAY_CHANGED;
    event.user.data1 = (void*)(intptr_t)appId;
    SDL_PushEvent(&event);
}

void Session::setBeamViewOnly(bool viewOnly)
{
    m_BeamViewOnly = viewOnly;
}

void Session::beamShowMessage(const QString& text, int durationMs)
{
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: %s", text.toUtf8().constData());

    // Beam messages are information, not the red connection warnings
    m_OverlayManager.setOverlayColor(Overlay::OverlayStatusUpdate, {0xF2, 0xF4, 0xF7, 0xFF});
    m_OverlayManager.updateOverlayText(Overlay::OverlayStatusUpdate, text.toUtf8().constData());
    m_OverlayManager.setOverlayState(Overlay::OverlayStatusUpdate, true);

    // Hide the message after a few seconds
    if (m_BeamMessageTimer != 0) {
        SDL_RemoveTimer(m_BeamMessageTimer);
    }
    m_BeamMessageTimer = SDL_AddTimer(durationMs, [](Uint32, void* param) -> Uint32 {
        auto session = static_cast<Session*>(param);
        session->m_OverlayManager.setOverlayState(Overlay::OverlayStatusUpdate, false);
        session->m_OverlayManager.setOverlayColor(Overlay::OverlayStatusUpdate, {0xCC, 0x00, 0x00, 0xFF});
        session->m_BeamMessageTimer = 0;
        return 0;
    }, this);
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
        // Servers before "all screens" sent no numbers: fall back to the list order
        const int displayNumber = display.beamNumber > 0 ? display.beamNumber : i + 1;
        if (number == 0 ? display.beamAll : (!display.beamAll && displayNumber == number)) {
            beamSwitchToApp(display.id, display.beamAll ? QString("Все экраны") : QString("Экран %1").arg(number));
            return;
        }
    }

    beamShowMessage(number == 0 ? QString("Режим «Все экраны» доступен при двух и более экранах")
                                : QString("Экрана %1 нет").arg(number));
}

void Session::beamSwitchToApp(int appId, const QString& label)
{
    if (m_BeamRestreamThread != nullptr || m_BeamResizePending) {
        // Still busy with the previous choice
        return;
    }

    // "All screens" and the virtual screen have their own stream size: going to or from
    // them changes the stream size in the session (the server's encoder starts over).
    // Between ordinary screens the capture just switches.
    const QVector<NvApp> displays = beamDisplays();
    const NvApp* target = nullptr;
    bool currentSpecial = false;
    for (const NvApp& app : displays) {
        if (app.id == appId) {
            target = &app;
        }
        if (app.id == m_BeamDisplayAppId) {
            currentSpecial = app.beamAll || app.beamVirtual;
        }
    }
    if (target != nullptr && appId != m_BeamDisplayAppId &&
            (target->beamAll || target->beamVirtual || currentSpecial || m_BeamPanorama)) {
        const BeamStreamSize size = beamStreamSizeFor(*target);
        if (size.fps != m_StreamConfig.fps) {
            // The frame rate is fixed for a session (a virtual screen at another rate)
            beamRestream(*target, label);
        }
        else {
            beamResize(*target, label, size);
        }
        return;
    }

    QThreadPool::globalInstance()->start(new BeamControlTask(m_Computer, [appId](NvHTTP& http) {
        http.beamSwitchDisplay(appId);
        pushBeamDisplayChanged(appId);
    }, label));
}

void Session::beamRefreshCurrentDisplay()
{
    // Capture is shared: another user may have switched the screen
    QThreadPool::globalInstance()->start(new BeamControlTask(m_Computer, [](NvHTTP& http) {
        const QString serverInfo = http.getServerInfo(NvHTTP::NVLL_NONE, true);
        const int appId = NvHTTP::getXmlString(serverInfo, "BeamDisplay").toInt();
        if (appId != 0) {
            pushBeamDisplayChanged(appId);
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
    if (m_BeamBarShown) {
        beamHideBar();
    }
    else {
        beamShowBar(true);
    }
}

void Session::beamShowBar(bool pinned)
{
    if (m_BeamBar == nullptr) {
        m_BeamBar = new BeamBar();
    }

    if (pinned && !m_BeamBarShown && m_InputHandler->isCaptureActive()) {
        // Let the pointer go so the buttons can be clicked
        m_BeamBarRestoreCapture = true;
        m_InputHandler->setCaptureActive(false);
    }

    m_BeamBarShown = true;
    m_BeamBarPinned = pinned || m_BeamBarPinned;
    m_BeamBarHover = -1;
    beamRenderBar();
    beamRefreshCurrentDisplay();
}

void Session::beamHideBar(bool restoreCapture)
{
    if (m_BeamBarDwellTimer != 0) {
        SDL_RemoveTimer(m_BeamBarDwellTimer);
        m_BeamBarDwellTimer = 0;
    }
    if (!m_BeamBarShown) {
        return;
    }

    m_BeamBarShown = false;
    m_BeamBarPinned = false;
    m_BeamBarHover = -1;
    m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamBar, nullptr);

    if (m_BeamBarRestoreCapture) {
        m_BeamBarRestoreCapture = false;
        if (restoreCapture && !m_BeamViewOnly) {
            m_InputHandler->setCaptureActive(true);
        }
    }
}

void Session::beamRenderBar()
{
    if (!m_BeamBarShown || m_BeamBar == nullptr) {
        return;
    }

    QVector<BeamBar::Button> buttons;
    const QVector<NvApp> displays = beamDisplays();
    for (int i = 0; i < displays.size(); i++) {
        const NvApp& display = displays.at(i);
        BeamBar::Button button;
        button.action = display.id;
        button.label = display.beamAll ? QString("Все экраны")
                     : display.beamVirtual ? QString("Виртуальный %1").arg(m_Preferences->beamVirtualHeight >= 2160 ? QString("4K") : QString("%1p").arg(m_Preferences->beamVirtualHeight))
                     : QString("Экран %1").arg(display.beamNumber > 0 ? display.beamNumber : i + 1);
        button.active = display.id == m_BeamDisplayAppId;
        buttons.append(button);
    }

    BeamBar::Button mode;
    mode.action = BeamBar::ActionToggleMode;
    if (!m_Computer->beamControl) {
        mode.label = "Только просмотр";
        mode.enabled = false;
    }
    else {
        mode.label = m_BeamViewOnly ? "Управление: выкл" : "Управление: вкл";
        mode.active = !m_BeamViewOnly;
    }
    buttons.append(mode);

    SDL_Surface* surface = m_BeamBar->render(buttons, m_BeamBarHover, beamUiScale());
    if (surface == nullptr) {
        return;
    }

    int windowWidth, windowHeight;
    SDL_GetWindowSize(m_Window, &windowWidth, &windowHeight);
    m_BeamBarRect = {(windowWidth - surface->w) / 2, 0, surface->w, surface->h};
    m_BeamBarButtons = buttons;

    // The overlay manager takes the surface
    m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamBar, surface);
}

void Session::beamBarActivate(int index)
{
    if (index < 0 || index >= m_BeamBarButtons.size() || !m_BeamBarButtons[index].enabled) {
        return;
    }

    const BeamBar::Button button = m_BeamBarButtons[index];
    if (button.action == BeamBar::ActionToggleMode) {
        beamToggleViewOnly();
        beamRenderBar();
        return;
    }

    beamHideBar();
    beamSwitchToApp(button.action, button.label);
}

bool Session::beamBarHandleEvent(const SDL_Event& event)
{
    auto inBar = [this](int x, int y) {
        return x >= m_BeamBarRect.x && x < m_BeamBarRect.x + m_BeamBarRect.w &&
               y >= m_BeamBarRect.y && y < m_BeamBarRect.y + m_BeamBarRect.h;
    };

    switch (event.type) {
    case SDL_MOUSEMOTION:
    {
        // With the pointer captured for relative motion there is no position to
        // look at: then only the hotkey opens the bar
        if (event.motion.which == SDL_TOUCH_MOUSEID || SDL_GetRelativeMouseMode()) {
            return false;
        }

        const int x = event.motion.x, y = event.motion.y;
        if (!m_BeamBarShown) {
            if (y <= 1) {
                if (m_BeamBarDwellTimer == 0) {
                    m_BeamBarDwellTimer = SDL_AddTimer(BEAM_BAR_DWELL_MS, [](Uint32, void*) -> Uint32 {
                        SDL_Event dwell = {};
                        dwell.type = SDL_USEREVENT;
                        dwell.user.code = SDL_CODE_BEAM_BAR_DWELL;
                        SDL_PushEvent(&dwell);
                        return 0;
                    }, nullptr);
                }
            }
            else if (m_BeamBarDwellTimer != 0) {
                SDL_RemoveTimer(m_BeamBarDwellTimer);
                m_BeamBarDwellTimer = 0;
            }
            return false;
        }

        const bool inside = inBar(x, y);
        const int hover = inside ? BeamBar::hitTest(m_BeamBarButtons, x - m_BeamBarRect.x, y - m_BeamBarRect.y) : -1;
        if (hover != m_BeamBarHover) {
            m_BeamBarHover = hover;
            beamRenderBar();
        }
        if (inside) {
            // The host does not see the pointer over the bar, so the local one is
            // shown there (the input handler hides it again once it moves away)
            SDL_ShowCursor(SDL_ENABLE);
            return true;
        }
        if (!m_BeamBarPinned && y > m_BeamBarRect.y + m_BeamBarRect.h + m_BeamBarRect.h / 2) {
            beamHideBar();
        }
        return false;
    }

    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        if (!m_BeamBarShown || event.button.which == SDL_TOUCH_MOUSEID) {
            return false;
        }
        if (inBar(event.button.x, event.button.y)) {
            if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT) {
                beamBarActivate(BeamBar::hitTest(m_BeamBarButtons,
                                                 event.button.x - m_BeamBarRect.x,
                                                 event.button.y - m_BeamBarRect.y));
            }
            return true;
        }
        if (m_BeamBarPinned && event.type == SDL_MOUSEBUTTONDOWN) {
            // A click elsewhere closes the bar and is not passed on
            beamHideBar();
            return true;
        }
        return false;

    case SDL_KEYDOWN:
    case SDL_KEYUP:
    {
        if (!m_BeamBarShown || !m_BeamBarPinned) {
            return false;
        }

        // While the bar is open from the hotkey: 1..9 pick a screen, 0 all screens, Esc closes
        const SDL_Scancode scancode = event.key.keysym.scancode;
        const bool digit = scancode >= SDL_SCANCODE_1 && scancode <= SDL_SCANCODE_0;
        if (scancode != SDL_SCANCODE_ESCAPE && !digit) {
            return false;
        }
        if (event.type == SDL_KEYDOWN && !event.key.repeat) {
            beamHideBar();
            if (digit) {
                beamSwitchDisplay(scancode == SDL_SCANCODE_0 ? 0 : scancode - SDL_SCANCODE_1 + 1);
            }
        }
        return true;
    }

    case SDL_WINDOWEVENT:
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            // Nobody to give the mouse back to
            beamHideBar(false);
        }
        else if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
            beamRenderBar();
        }
        return false;
    }

    return false;
}

void Session::beamToggleViewOnly()
{
    const bool viewOnly = !m_BeamViewOnly;
    if (!viewOnly && !m_Computer->beamControl) {
        beamShowMessage("У вас только просмотр: управление не разрешено");
        return;
    }

    m_BeamViewOnly = viewOnly;
    if (m_InputHandler != nullptr) {
        m_InputHandler->setViewOnly(viewOnly);
    }
    QThreadPool::globalInstance()->start(new BeamControlTask(m_Computer, [viewOnly](NvHTTP& http) {
        http.beamSetViewOnly(viewOnly);
    }, viewOnly ? "Только просмотр: ввод не передаётся" : "Управление включено"));
}

Session::~Session()
{
    // NB: This may not get destroyed for a long time! Don't put any non-trivial cleanup here.
    // Use Session::exec() or DeferredSessionCleanupTask instead.

    SDL_DestroyMutex(m_DecoderLock);
}

bool Session::initialize(QQuickWindow* qtWindow)
{
    m_QtWindow = qtWindow;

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
    SDL_Window* testWindow = StreamUtils::createTestWindow();
    if (!testWindow) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "Failed to create window for hardware decode test: %s",
                     SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return false;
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
    bool ret = validateLaunch(testWindow);

    if (ret) {
        // Video format is now locked in
        m_StreamConfig.supportedVideoFormats = m_SupportedVideoFormats.front();

        // Populate decoder-dependent properties.
        // Must be done after validateLaunch() since m_StreamConfig is finalized.
        ret = populateDecoderProperties(testWindow);
    }

    SDL_DestroyWindow(testWindow);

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
    bool audioTestPassed = testAudio(m_StreamConfig.audioConfiguration);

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

    // Beam: a wide "all screens" picture scrolls inside a window of the usual size
    const int baseWidth = m_BeamPanorama ? m_Preferences->width : m_StreamConfig.width;
    const int baseHeight = m_BeamPanorama ? m_Preferences->height : m_StreamConfig.height;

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

// Beam: whether the stream uses the unstable network (VPN) profile. Automatically for a
// route through a VPN adapter (Radmin, WireGuard, ZeroTier, OpenVPN...) or to an address
// outside local networks.
static bool beamUseUnstableNetworkProfile(const StreamingPreferences* preferences,
                                          const NvComputer* computer,
                                          NvComputer::ReachabilityType reachability)
{
    const char* reason = nullptr;
    switch (preferences->beamNetworkMode) {
    case StreamingPreferences::BNM_ON:
        reason = "turned on in the settings";
        break;
    case StreamingPreferences::BNM_OFF:
        break;
    default:
        if (reachability == NvComputer::RI_VPN) {
            reason = "the route to the host goes through a VPN adapter";
        }
        else if (reachability != NvComputer::RI_LAN) {
            QHostAddress address(computer->activeAddress.address());
            if (!address.isNull() && !address.isLoopback() && !address.isLinkLocal() && !address.isPrivateUse()) {
                reason = "the host address is not in a local network";
            }
        }
        break;
    }

    if (reason == nullptr) {
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: unstable network (VPN) profile off");
        return false;
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Beam: unstable network (VPN) profile on: %s", reason);
    return true;
}

// Called in a non-main thread
bool Session::startConnectionAsync()
{
    // The UI should have ensured the old game was already quit
    // if we decide to stream a different game.
    Q_ASSERT(m_Computer->currentGameId == 0 ||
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

    // getActiveAddressReachability() does network I/O, so we only attempt to check
    // reachability if we've already contacted the PC successfully.
    // Beam: checked before the launch, since the server needs the network profile too.
    const NvComputer::ReachabilityType reachability = m_Computer->getActiveAddressReachability();
    m_BeamUnstableNetwork = beamUseUnstableNetworkProfile(m_Preferences, m_Computer, reachability);

    // Audio goes straight from the receive thread to the renderer's jitter buffer: the
    // library's own queue holds 150 ms and drops all of it when the network delivers a
    // longer stall at once (a VPN, and Wi-Fi in a LAN too)
    m_AudioCallbacks.capabilities |= CAPABILITY_DIRECT_SUBMIT;

    QString rtspSessionUrl;

    try {
        NvHTTP http(m_Computer);
        http.startApp(m_Computer->currentGameId != 0 ? "resume" : "launch",
                      m_Computer->isNvidiaServerSoftware,
                      m_App.id, &m_StreamConfig,
                      enableGameOptimizations,
                      m_Preferences->playAudioOnHost,
                      m_InputHandler->getAttachedGamepadMask(),
                      !m_Preferences->multiController,
                      rtspSessionUrl,
                      m_BeamViewOnly,
                      m_BeamUnstableNetwork);
    } catch (const GfeHttpResponseException& e) {
        emit displayLaunchError(tr("Host returned error: %1").arg(e.toQString()));
        return false;
    } catch (const QtNetworkReplyException& e) {
        emit displayLaunchError(e.toQString());
        return false;
    }

    QByteArray hostnameStr = m_Computer->activeAddress.address().toUtf8();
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

    if (m_Preferences->packetSize != 0) {
        // Override default packet size and remote streaming detection
        // NB: Using STREAM_CFG_AUTO will cap our packet size at 1024 for remote hosts.
        m_StreamConfig.streamingRemotely = STREAM_CFG_LOCAL;
        m_StreamConfig.packetSize = m_Preferences->packetSize;
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Using custom packet size: %d bytes",
                    m_Preferences->packetSize);
    }
    else if (m_BeamUnstableNetwork) {
        // Beam: an IP packet of at most 1280 bytes (the smallest MTU IPv6 allows) passes
        // any tunnel unfragmented: 1200 bytes of video packet (the library takes the
        // encryption header out of them) + 16 bytes of RTP header + 48 of IPv6 and UDP.
        // A fragmented packet is lost whenever any of its fragments is.
        m_StreamConfig.streamingRemotely = STREAM_CFG_REMOTE;
        m_StreamConfig.packetSize = 1200;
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

    // Beam: after a VPN stall the late frames come at once; two seconds of room lets the
    // decoder catch up instead of dropping them all and waiting for an IDR frame. Wi-Fi in
    // a LAN delivers shorter bursts: a second is enough (the stock 15 frames are 125 ms
    // at 120 fps).
    LiBeamSetDecodeQueueDepth(m_BeamUnstableNetwork ? SDL_clamp(m_StreamConfig.fps * 2, 15, 480) :
                                                      SDL_clamp(m_StreamConfig.fps, 15, 240));

    int err = LiStartConnection(&hostInfo, &m_StreamConfig, &k_ConnCallbacks,
                                &m_VideoCallbacks, &m_AudioCallbacks,
                                NULL, 0, NULL, 0);
    if (err != 0) {
        // We already displayed an error dialog in the stage failure
        // listener.
        return false;
    }

    emit connectionStarted();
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
    m_InputHandler->setViewOnly(m_BeamViewOnly);
    if (m_BeamPanorama) {
        // Beam: a panned picture needs the pointer to map to it directly
        m_InputHandler->setAbsoluteMouseMode(true);
    }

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
    if (!m_IsFullScreen && m_QtWindow != nullptr) {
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

    m_Window = SDL_CreateWindow(windowName.c_str(),
                                x,
                                y,
                                width,
                                height,
                                defaultWindowFlags | StreamUtils::getPlatformWindowFlags());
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

    // Now that we're about to stream, any SDL_QUIT event is expected
    // unless it comes from the connection termination callback where
    // (m_UnexpectedTermination is set back to true).
    m_UnexpectedTermination = false;

    // Start rich presence to indicate we're in game
    RichPresenceManager presence(*m_Preferences, m_App.name);

    // Toggle the stats overlay if requested by the user
    m_OverlayManager.setOverlayState(Overlay::OverlayDebug, m_Preferences->showPerformanceOverlay);

    // Switch to async logging mode when we enter the SDL loop
    StreamUtils::enterAsyncLoggingMode();

    // Beam: once the picture is up, say how to reach the screen switcher
    SDL_AddTimer(1500, [](Uint32, void*) -> Uint32 {
        SDL_Event hint = {};
        hint.type = SDL_USEREVENT;
        hint.user.code = SDL_CODE_BEAM_HINT;
        SDL_PushEvent(&hint);
        return 0;
    }, nullptr);

    // Hijack this thread to be the SDL main thread. We have to do this
    // because we want to suspend all Qt processing until the stream is over.
    SDL_Event event;
    for (;;) {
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
        if (!SDL_WaitEventTimeout(&event, 1000)) {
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

        // Beam: the scroll bar of "all screens" and the screen switcher take the
        // mouse and a few keys while they are in use
        if (beamScrollHandleEvent(event) || beamBarHandleEvent(event)) {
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
                m_BeamDisplayAppId = (int)(intptr_t)event.user.data1;
                beamRenderBar();
                break;
            case SDL_CODE_BEAM_BAR_DWELL:
                m_BeamBarDwellTimer = 0;
                if (!m_BeamBarShown && !SDL_GetRelativeMouseMode() && SDL_GetMouseFocus() == m_Window) {
                    int x, y;
                    SDL_GetMouseState(&x, &y);
                    if (y <= 1) {
                        beamShowBar(false);
                    }
                }
                break;
            case SDL_CODE_BEAM_HINT:
                if (m_BeamPanorama && m_BeamPanSupported) {
                    beamShowMessage("Все экраны: полоса прокрутки внизу, край окна или Ctrl+Alt+Shift+← →", 6000);
                }
                else if (event.user.data1 != nullptr) {
                    // After going to a screen of another stream size
                    beamShowMessage(m_BeamSwitchLabel);
                }
                else {
                    beamShowMessage("Экраны и управление: Ctrl+Alt+Shift+B", 5000);
                }
                beamRenderScroll();
                break;
            case SDL_CODE_BEAM_RESTREAM_DONE:
                // (A late event of an earlier session has nothing to finish)
                if (m_BeamRestreamThread != nullptr && !beamRestreamFinished(event.user.data1 != nullptr)) {
                    goto DispatchDeferredCleanup;
                }
                break;
            case SDL_CODE_BEAM_RESIZE_DONE:
                if (m_BeamResizePending) {
                    beamResizeFinished(event.user.data2 != nullptr, (int)(intptr_t)event.user.data1);
                }
                break;
            case SDL_CODE_BEAM_CLIPBOARD:
                beamClipboardArrived((QString*)event.user.data1, (quint32)(uintptr_t)event.user.data2);
                break;
            case SDL_CODE_BEAM_EDGE_PAN:
                if (m_BeamEdgeDirection != 0) {
                    beamPanByPixels(m_BeamEdgeDirection * qMax(8, (int)(14 * beamUiScale())));
                }
                break;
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
                if (!m_BeamViewOnly) {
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
                if (!chooseDecoder(m_Preferences->videoDecoderSelection,
                                   m_Preferences->rendererSelection,
                                   m_Window, m_ActiveVideoFormat, m_ActiveVideoWidth,
                                   m_ActiveVideoHeight, m_ActiveVideoFrameRate,
                                   enableVsync,
                                   enableVsync && m_Preferences->framePacing,
                                   false,
                                   s_ActiveSession->m_VideoDecoder)) {
                    SDL_UnlockMutex(m_DecoderLock);
                    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                                 "Failed to recreate decoder after reset");
                    emit displayLaunchError(tr("Unable to initialize video decoder. Please check your streaming settings and try again."));
                    goto DispatchDeferredCleanup;
                }

                // As of SDL 2.0.12, SDL_RecreateWindow() doesn't carry over mouse capture
                // or mouse hiding state to the new window. By capturing after the decoder
                // is set up, this ensures the window re-creation is already done.
                if (needsPostDecoderCreationCapture) {
                    if (!m_BeamViewOnly) {
                        m_InputHandler->setCaptureActive(true);
                    }
                    needsPostDecoderCreationCapture = false;
                }
            }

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
        // Beam: in view-only mode mouse, gamepad and touch input never reach the host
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
            if (!m_BeamViewOnly) {
                m_InputHandler->handleControllerAxisEvent(&event.caxis);
            }
            break;
        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP:
            presence.runCallbacks();
            if (!m_BeamViewOnly) {
                m_InputHandler->handleControllerButtonEvent(&event.cbutton);
            }
            break;
#if SDL_VERSION_ATLEAST(2, 0, 14)
        case SDL_CONTROLLERSENSORUPDATE:
            if (!m_BeamViewOnly) {
                m_InputHandler->handleControllerSensorEvent(&event.csensor);
            }
            break;
        case SDL_CONTROLLERTOUCHPADDOWN:
        case SDL_CONTROLLERTOUCHPADUP:
        case SDL_CONTROLLERTOUCHPADMOTION:
            if (!m_BeamViewOnly) {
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
    // Beam: a reconnect for another screen may still be running
    beamStopRestream();

    // Switch back to synchronous logging mode
    StreamUtils::exitAsyncLoggingMode();

    // Beam: close the screen switcher and the scroll bar
    beamHideBar(false);
    if (m_BeamEdgeTimer != 0) {
        SDL_RemoveTimer(m_BeamEdgeTimer);
        m_BeamEdgeTimer = 0;
    }
    m_OverlayManager.setOverlaySurface(Overlay::OverlayBeamScroll, nullptr);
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
