#pragma once

#include <QSemaphore>
#include <QQuickWindow>
#include <QThread>

#include <atomic>
#include <mutex>
#include <thread>
#include <climits>

#include <Limelight.h>
#include <opus_multistream.h>
#include "settings/streamingpreferences.h"
#include "input/input.h"
#include "video/decoder.h"
#include "audio/renderers/renderer.h"
#include "video/overlaymanager.h"
#include "beamoverlayinput.h"
#include "beamoverlaydrag.h"
#include "beamscreenswitch.h"
#include "beamdecodercache.h"
#include "beamwindowpolicy.h"
#include "backend/nvhttp.h"
#include "beambar.h"
#include "beamclipboardsync.h"
#include "pipwindow.h"
#include "pipswap.h"
#include "pipmode.h"
#include "beamdiagnosticreport.h"
#include "beamnetworkfeedback.h"

class SupportedVideoFormatList : public QList<int>
{
public:
    operator int() const
    {
        int value = 0;

        for (const int v : *this) {
            value |= v;
        }

        return value;
    }

    void
    removeByMask(int mask)
    {
        int i = 0;
        while (i < this->length()) {
            if (this->value(i) & mask) {
                this->removeAt(i);
            }
            else {
                i++;
            }
        }
    }

    void
    deprioritizeByMask(int mask)
    {
        QList<int> deprioritizedList;

        int i = 0;
        while (i < this->length()) {
            if (this->value(i) & mask) {
                deprioritizedList.append(this->takeAt(i));
            }
            else {
                i++;
            }
        }

        this->append(std::move(deprioritizedList));
    }

    int maskByServerCodecModes(int serverCodecModes)
    {
        int mask = 0;

        const QMap<int, int> mapping = {
            {SCM_H264, VIDEO_FORMAT_H264},
            {SCM_H264_HIGH8_444, VIDEO_FORMAT_H264_HIGH8_444},
            {SCM_HEVC, VIDEO_FORMAT_H265},
            {SCM_HEVC_MAIN10, VIDEO_FORMAT_H265_MAIN10},
            {SCM_HEVC_REXT8_444, VIDEO_FORMAT_H265_REXT8_444},
            {SCM_HEVC_REXT10_444, VIDEO_FORMAT_H265_REXT10_444},
            {SCM_AV1_MAIN8, VIDEO_FORMAT_AV1_MAIN8},
            {SCM_AV1_MAIN10, VIDEO_FORMAT_AV1_MAIN10},
            {SCM_AV1_HIGH8_444, VIDEO_FORMAT_AV1_HIGH8_444},
            {SCM_AV1_HIGH10_444, VIDEO_FORMAT_AV1_HIGH10_444},
        };

        for (QMap<int, int>::const_iterator it = mapping.cbegin(); it != mapping.cend(); ++it) {
            if (serverCodecModes & it.key()) {
                mask |= it.value();
                serverCodecModes &= ~it.key();
            }
        }

        // Make sure nobody forgets to update this for new SCM values
        SDL_assert(serverCodecModes == 0);

        int val = *this;
        return val & mask;
    }
};

class Session : public QObject
{
    Q_OBJECT

    friend class SdlInputHandler;
    friend class DeferredSessionCleanupTask;
    friend class AsyncConnectionStartThread;
    friend class BeamRestreamThread;

public:
    explicit Session(NvComputer* computer, NvApp& app, StreamingPreferences *preferences = nullptr);
    virtual ~Session();

    Q_INVOKABLE bool initialize(QQuickWindow* qtWindow);
    Q_INVOKABLE void start();
    Q_INVOKABLE void interrupt();
    Q_PROPERTY(QStringList launchWarnings MEMBER m_LaunchWarnings NOTIFY launchWarningsChanged);

    static
    void getDecoderInfo(SDL_Window* window,
                        bool& isHardwareAccelerated, bool& isFullScreenOnly,
                        bool& isHdrSupported, QSize& maxResolution);

    static Session* get()
    {
        return s_ActiveSession;
    }

    bool beamStretchEnabled() const { return m_BeamStretch; }
    QString beamChannel() const { return m_BeamChannel; }
    uint32_t beamGeneration() const { return m_BeamGeneration; }

    Overlay::OverlayManager& getOverlayManager()
    {
        return m_OverlayManager;
    }

    // Read-only: called at the decoder's existing one-second statistics boundary.
    void beamRecordVideoStats(const VIDEO_STATS& stats, int fps, uint32_t rtt, uint32_t variance);

    void flushWindowEvents();

    void setShouldExit(bool quitHostApp = false);

    // Beam: watch without sending input (call before start())
    Q_INVOKABLE void setBeamViewOnly(bool viewOnly);

    // Beam: in-stream controls, bound to Ctrl+Alt+Shift hotkeys (number 1..9 is a display)
    void beamSwitchDisplay(int number);
    void beamToggleViewOnly();
    void beamShowMessage(const QString& text, int durationMs = 3000);

    // Beam: the screen switcher over the video (Ctrl+Alt+Shift+B, or the pointer at the top edge)
    void beamToggleBar();


signals:
    void stageStarting(QString stage);

    void stageFailed(QString stage, int errorCode, QString failingPorts);

    void connectionStarted();

    void displayLaunchError(QString text);

    void quitStarting();

    void sessionFinished(int portTestResult);

    // Emitted after sessionFinished() when the session is ready to be destroyed
    void readyForDeletion();

    void launchWarningsChanged();

private:
    void exec();

    bool startConnectionAsync();

    bool validateLaunch(SDL_Window* testWindow);

    void emitLaunchWarning(QString text);

    bool populateDecoderProperties(SDL_Window* window);

    IAudioRenderer* createAudioRenderer(const POPUS_MULTISTREAM_CONFIGURATION opusConfig);

    bool initializeAudioRenderer();

    bool testAudio(int audioConfiguration);

    int getAudioRendererCapabilities(int audioConfiguration);

    void getWindowDimensions(int& x, int& y,
                             int& width, int& height);

    void toggleFullscreen();

    void notifyMouseEmulationMode(bool enabled);

    void updateOptimalWindowDisplayMode();

    enum class DecoderAvailability {
        None,
        Software,
        Hardware
    };

    // Beam: not static, it consults this session's remembered decoder probes
    DecoderAvailability getDecoderAvailability(SDL_Window* window,
                                               StreamingPreferences::VideoDecoderSelection vds,
                                               int videoFormat, int width, int height, int frameRate);

    // Beam: drop remembered probes when the stream decoder disagrees with them
    void beamVerifyDecoderCache(bool created);

    // Beam: hidden test window, created on the first probe the cache cannot answer
    SDL_Window* beamProbeWindow();

    static
    bool chooseDecoder(StreamingPreferences::VideoDecoderSelection vds,
                       StreamingPreferences::RendererSelection renderer,
                       SDL_Window* window, int videoFormat, int width, int height,
                       int frameRate, bool enableVsync, bool enableFramePacing,
                       bool testOnly,
                       IVideoDecoder*& chosenDecoder);

    static
    void clStageStarting(int stage);

    static
    void clStageFailed(int stage, int errorCode);

    static
    void clConnectionTerminated(int errorCode);

    static
    void clLogMessage(const char* format, ...);

    static
    void clRumble(unsigned short controllerNumber, unsigned short lowFreqMotor, unsigned short highFreqMotor);

    static
    void clConnectionStatusUpdate(int connectionStatus);
    static void clBeamVideoFrame(uint32_t frameIndex, bool complete);

    static
    void clSetHdrMode(bool enabled);

    static
    void clRumbleTriggers(uint16_t controllerNumber, uint16_t leftTrigger, uint16_t rightTrigger);

    static
    void clSetMotionEventState(uint16_t controllerNumber, uint8_t motionType, uint16_t reportRateHz);

    static
    void clSetControllerLED(uint16_t controllerNumber, uint8_t r, uint8_t g, uint8_t b);

    static
    void clSetAdaptiveTriggers(uint16_t controllerNumber, uint8_t eventFlags, uint8_t typeLeft, uint8_t typeRight, uint8_t *left, uint8_t *right);

    static
    int arInit(int audioConfiguration,
               const POPUS_MULTISTREAM_CONFIGURATION opusConfig,
               void* arContext, int arFlags);

    static
    void arCleanup();

    static
    void arDecodeAndPlaySample(char* sampleData, int sampleLength);

    static
    int drSetup(int videoFormat, int width, int height, int frameRate, void*, int);

    static
    void drCleanup();

    static
    int drSubmitDecodeUnit(PDECODE_UNIT du);

    StreamingPreferences* m_Preferences;
    bool m_IsFullScreen;
    SupportedVideoFormatList m_SupportedVideoFormats; // Sorted in order of descending priority
    STREAM_CONFIGURATION m_StreamConfig;
    DECODER_RENDERER_CALLBACKS m_VideoCallbacks;
    AUDIO_RENDERER_CALLBACKS m_AudioCallbacks;
    NvComputer* m_Computer;
    NvApp m_App;
    SDL_Window* m_Window;
    IVideoDecoder* m_VideoDecoder;
    SDL_mutex* m_DecoderLock;
    bool m_AudioDisabled;
    bool m_AudioMuted;
    std::atomic<bool> m_BeamAudioMuted {false};
    std::atomic<int> m_BeamAudioVolume {100}; // Session gain; never changes the OS mixer or host.
    float m_BeamAudioGain = 1.0f; // Used only by the audio playback thread.
    bool m_BeamAuxiliaryWindow = false;
    QString m_BeamParentChannel;
    Uint32 m_FullScreenFlag;
    QQuickWindow* m_QtWindow;
    bool m_UnexpectedTermination;
    SdlInputHandler* m_InputHandler;
    int m_MouseEmulationRefCount;
    int m_FlushingWindowEventsRef;
    QStringList m_LaunchWarnings;
    bool m_ShouldExit;

    bool m_AsyncConnectionSuccess;
    int m_PortTestResults;

    int m_ActiveVideoFormat;
    int m_ActiveVideoWidth;
    int m_ActiveVideoHeight;
    int m_ActiveVideoFrameRate;

    OpusMSDecoder* m_OpusDecoder;
    IAudioRenderer* m_AudioRenderer;
    OPUS_MULTISTREAM_CONFIGURATION m_ActiveAudioConfig;
    OPUS_MULTISTREAM_CONFIGURATION m_OriginalAudioConfig;
    int m_AudioSampleCount;
    Uint32 m_DropAudioEndTime;

    Overlay::OverlayManager m_OverlayManager;

    bool m_BeamViewOnly;
    bool beamGamepadAllowed() const;
    SDL_TimerID m_BeamMessageTimer;

    // Beam: local session menu
    bool beamBarHandleEvent(const SDL_Event& event);
    /** Ctrl+Alt+Shift+F1..F13 switches this window's display; true when consumed. */
    bool beamDisplayShortcut(const SDL_Event& event);
    void beamShowBar(bool pinned);
    void beamHideBar(bool restoreCapture = true);
    void beamRenderBar(bool force = false);
    /** The compact panel is an alternative presentation of the same session
     * commands. It never creates a window and never changes input rights. */
    bool beamCompactMode() const;
    void beamRenderCompact(bool force = false);
    bool beamCompactHandleEvent(const SDL_Event& event);
    QVector<BeamBar::Button> beamSubmenuRows();
    // Beam: while no decoder pulls frames (connection start, screen restream), frames are
    // released at once instead of overflowing the decode unit queue into repeated IDR
    // requests; the new decoder asks for one IDR itself.
    void beamStartPreDecoderDrain();
    void beamStopPreDecoderDrain();
    void beamBarActivate(int index);
    void beamHoverSubmenu(int index);
    void beamSwitchToApp(int appId, const QString& label, bool pipInternal = false);
    void beamStartDisplaySwitch(int appId, const QString& label);
    void beamDisplaySwitchFinished();
    void beamFinishDisplaySwitch();
    void beamStopDisplaySwitch();
    void beamRefreshCurrentDisplay();
    void beamOpenDisplayWindow(int appId, bool pip = false);
    void beamPollPip();
    void beamPipSwitchFinished(int appId, bool success);
    void beamPipEnded();
    float beamUiScale();
    QVector<NvApp> beamDisplays();

    BeamBar* m_BeamBar;
    QVector<BeamBar::Button> m_BeamBarButtons;
    SDL_Rect m_BeamBarRect;
    SDL_Rect m_BeamBarTile = {};    // the launcher tile inside the open menu (window coordinates)
    bool m_BeamBarHoverOpens = false; // side panels fit: hovering a submenu row opens it
    static constexpr int BeamBarFocusSide = INT_MIN; // focus the first row of the opened panel
    int m_BeamBarFocusAction = 0;     // keyboard: row action to select after the next render
    bool m_BeamBarShown;
    bool m_BeamBarRestoreCapture;  // the hotkey released the mouse; take it back on close
    int m_BeamBarHover;
    bool m_BeamDisconnectOnly = false;
    enum class BeamMenu { Root, Displays, Windows, Pip, Diagnostics, Drawing, Overlay, Audio };
    bool beamDrawingAllowed() const;
    void beamSetDrawing(bool enabled, bool restoreCapture = true);
    void beamPollDrawing();
    bool beamDrawingHandleEvent(const SDL_Event& event);
    void beamFlushDrawing();
    std::unique_ptr<class BeamDrawing> m_BeamDrawing;
    bool m_BeamDrawingActive = false, m_BeamDrawingPressed = false, m_BeamDrawingRestoreCapture = false;
    bool m_BeamDesktopProfile = false;
    QString m_BeamDrawingStroke;
    QVector<QPoint> m_BeamDrawingPoints;
    Uint32 m_BeamDrawingLastSample = 0, m_BeamDrawingLastFlush = 0;
    unsigned m_BeamDrawingPointCount = 0;
    int m_BeamDrawingColor = 0xffca28;
    int m_BeamDrawingWidth = 4;
    SDL_Cursor* m_BeamDrawingCursor = nullptr;
    BeamMenu m_BeamMenu = BeamMenu::Root;
    BeamDiagnosticReport m_BeamDiagnostics;
    void beamPollStatistics(uint32_t now);
    uint32_t m_BeamStatsUpdatedAt = 0;
    std::unique_ptr<BeamPipWindow> m_BeamPip;
    // Remembered test-decoder results (null when disabled); verified once against the stream decoder
    std::unique_ptr<BeamDecoderCache> m_BeamDecoderCache;
    bool m_BeamDecoderCacheUsed = false;
    bool m_BeamDecoderExpectedHardware = false;
    bool m_BeamDecoderVerified = false;
    SDL_Window* m_BeamProbeWindow = nullptr;
    bool m_BeamProbeWindowFailed = false;
    QString m_BeamPipToken;
    bool m_BeamPipAttachAttempted = false;
    BeamPipSwap m_BeamPipSwap;
    BeamPipMode m_BeamPipMode;
    uint32_t m_BeamPipChildSerial = 0;
    Uint32 m_BeamPipFullscreenFlag = 0;
    QString m_BeamChannel;
    const std::shared_ptr<BeamNetworkTelemetry> m_BeamNetwork = std::make_shared<BeamNetworkTelemetry>();
    bool m_BeamStretch = false; // Immutable while the renderer/input threads run.
    bool m_BeamLauncherHidden = false;
    int m_BeamBarScrollRow = 0;
    BeamOverlayInput m_BeamOverlayInput;
    BeamOverlayDrag m_BeamOverlayDrag;
    bool m_BeamOverlayLegacyPosition = false;
    // Compact panel: independent from the classic launcher state above.
    bool m_BeamCompactHidden = true;
    bool m_BeamCompactRestoreCapture = false;
    bool m_BeamCompactHiddenBeforeDrawing = true; ///< Restored when drawing ends.
    bool m_BeamCompactHovered = false;
    Uint32 m_BeamCompactCloseAt = 0;
    void beamPollCompact();
    void beamSetVolume(int percent);
    bool m_BeamVolumeDragging = false;
    bool m_BeamVolumeTouch = false;
    SDL_FingerID m_BeamVolumeFinger = 0;
    SDL_Rect m_BeamVolumeRect = {};
    SDL_Rect m_BeamCompactBody = {};
    SDL_Rect m_BeamCompactPopup = {};
    int m_BeamCompactPrimaryCount = 0;
    int m_BeamCompactPopupOwner = -1;
    Uint32 m_BeamCompactLastActive = 0;
    QByteArray m_BeamCompactSignature; ///< What the compact panel surface shows; see beamRenderCompact().
    BeamWindowFallback m_BeamWindowFallback;
    std::string m_BeamWindowFingerprint;
    std::thread m_BeamDrainThread;
    std::mutex m_BeamDrainLock;
    std::atomic<bool> m_BeamDrainStop{false};
    std::atomic<int> m_BeamDrained{0};
    int m_BeamDisplayAppId;        // display streamed now
    uint32_t m_BeamGeneration;
    Uint32 m_BeamMessageUntil = 0;
    BeamScreenSwitch m_BeamScreenSwitch;
    QString m_BeamPendingSwitchLabel;
    QThread* m_BeamDisplaySwitchThread = nullptr;

    // Beam: stream size, reconnecting to another screen
    void beamApplyStreamSize();
    void beamSetTarget(const NvApp& display);
    // Another stream size (the virtual screen) by starting the stream again in this window
    void beamRestream(const NvApp& display, const QString& label);
    bool beamRestreamFinished(bool success);
    void beamStopRestream();

    QThread* m_BeamRestreamThread; // reconnecting with another stream size, in the same window
    QString m_BeamSwitchLabel;
    // LiStartConnection() fills in missing callbacks in the structures it gets, so a
    // second start needs them as they were before the first
    DECODER_RENDERER_CALLBACKS m_BeamVideoCallbacks;
    AUDIO_RENDERER_CALLBACKS m_BeamAudioCallbacks;
    // Beam: shared clipboard. The text goes to the server when the stream window gets
    // the focus, the server's comes here when the window loses it.
    bool beamClipboardEnabled() const;
    void beamClipboardToHost();
    void beamClipboardFromHost();
    void beamPollClipboard();
    BeamClipboardSync<QString> m_BeamClipboard;

    static CONNECTION_LISTENER_CALLBACKS k_ConnCallbacks;
    static Session* s_ActiveSession;
    static QSemaphore s_ActiveSessionSemaphore;
};
