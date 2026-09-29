#pragma once

#include <QSemaphore>
#include <QQuickWindow>
#include <QThread>

#include <atomic>

#include <Limelight.h>
#include <opus_multistream.h>
#include "settings/streamingpreferences.h"
#include "input/input.h"
#include "video/decoder.h"
#include "audio/renderers/renderer.h"
#include "video/overlaymanager.h"
#include "backend/nvhttp.h"
#include "beambar.h"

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

    Overlay::OverlayManager& getOverlayManager()
    {
        return m_OverlayManager;
    }

    void flushWindowEvents();

    void setShouldExit(bool quitHostApp = false);

    // Beam: watch without sending input (call before start())
    Q_INVOKABLE void setBeamViewOnly(bool viewOnly);

    // Beam: in-stream controls, bound to Ctrl+Alt+Shift hotkeys
    // (number 1..9 is a display, 0 is "all screens")
    void beamSwitchDisplay(int number);
    void beamToggleViewOnly();
    void beamShowMessage(const QString& text, int durationMs = 3000);

    // Beam: the screen switcher over the video (Ctrl+Alt+Shift+B, or the pointer at the top edge)
    void beamToggleBar();

    // Beam: "all screens" comes at the height of the window and scrolls sideways
    // (call before start()): the host's desktop size
    Q_INVOKABLE void setBeamPanorama(int desktopWidth, int desktopHeight);
    // Beam: fixed stream size, e.g. 1280x720 for the virtual screen (call before start())
    Q_INVOKABLE void setBeamStreamSize(int width, int height);
    // Beam: frame rate instead of the preference one, e.g. the virtual screen's refresh rate
    Q_INVOKABLE void setBeamFrameRate(int fps);

    // Beam: panning of "all screens", shared with the renderer and the mouse code
    bool beamPanorama() const { return m_BeamPanorama; }
    float beamPanPosition() const { return m_BeamPan.load(); }
    int beamPanVersion() const { return m_BeamPanVersion.load(); }
    void beamSetPanSupported(bool supported);
    // Visible part of the stream (fraction of its width) and where it starts; false when not panned
    bool beamPanGeometry(int windowWidth, int windowHeight, double& visible, double& start);
    // Window point to stream pixels while panned; false when not panned
    bool beamWindowToStream(int x, int y, int windowWidth, int windowHeight, int& streamX, int& streamY);
    // Scroll one window width left (-1) or right (+1)
    void beamPanBy(int direction);

    // Beam: whether a frame goes to the decoder; while the stream changes size,
    // frames of the old size are dropped (called by the push and pull decoder paths)
    bool beamAcceptFrame(const DECODE_UNIT* du);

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

    static
    DecoderAvailability getDecoderAvailability(SDL_Window* window,
                                               StreamingPreferences::VideoDecoderSelection vds,
                                               int videoFormat, int width, int height, int frameRate);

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
    SDL_TimerID m_BeamMessageTimer;

    // Beam: screen switcher
    bool beamBarHandleEvent(const SDL_Event& event);
    void beamShowBar(bool pinned);
    void beamHideBar(bool restoreCapture = true);
    void beamRenderBar();
    void beamBarActivate(int index);
    void beamSwitchToApp(int appId, const QString& label);
    void beamRefreshCurrentDisplay();
    float beamUiScale();
    QVector<NvApp> beamDisplays();

    BeamBar* m_BeamBar;
    QVector<BeamBar::Button> m_BeamBarButtons;
    SDL_Rect m_BeamBarRect;
    bool m_BeamBarShown;
    bool m_BeamBarPinned;          // opened by the hotkey: stays until a choice, Esc or a click elsewhere
    bool m_BeamBarRestoreCapture;  // the hotkey released the mouse; take it back on close
    int m_BeamBarHover;
    SDL_TimerID m_BeamBarDwellTimer;
    int m_BeamDisplayAppId;        // display streamed now

    // Beam: "all screens" panning, stream size, reconnecting to another screen
    void beamSetPan(double position);
    void beamPanByPixels(int windowPixels);
    void beamRenderScroll();
    bool beamScrollHandleEvent(const SDL_Event& event);
    bool beamScrollRect(SDL_Rect& track, SDL_Rect& thumb);
    BeamStreamSize beamStreamSize(bool panorama, int panoramaWidth, int panoramaHeight,
                                  int fixedWidth, int fixedHeight, int fixedFps) const;
    BeamStreamSize beamStreamSizeFor(const NvApp& display) const;
    void beamApplyStreamSize();
    void beamSetTarget(const NvApp& display);
    // Another stream size in the same session (the server's encoder starts over)
    void beamResize(const NvApp& display, const QString& label, const BeamStreamSize& size);
    void beamResizeFinished(bool switched, int firstFrame);
    // Another stream size by starting the stream again in this window (older servers,
    // another frame rate)
    void beamRestream(const NvApp& display, const QString& label);
    bool beamRestreamFinished(bool success);
    void beamStopRestream();

    bool m_BeamPanorama;
    int m_BeamPanoramaWidth;
    int m_BeamPanoramaHeight;
    int m_BeamStreamWidth;         // 0 = from the preferences
    int m_BeamStreamHeight;
    int m_BeamStreamFps;           // 0 = from the preferences
    std::atomic<float> m_BeamPan;  // 0 = left edge, 1 = right edge
    std::atomic<int> m_BeamPanVersion;
    std::atomic<bool> m_BeamPanSupported;  // the renderer draws the panned view
    bool m_BeamScrollShown;
    bool m_BeamScrollHover;
    bool m_BeamScrollDragging;
    int m_BeamScrollGrab;          // pointer offset inside the thumb while dragging
    SDL_TimerID m_BeamEdgeTimer;
    int m_BeamEdgeDirection;       // -1 / +1 while the pointer rests at a side edge
    QThread* m_BeamRestreamThread; // reconnecting with another stream size, in the same window
    std::atomic<bool> m_BeamResizePending;   // waiting for the server to change the stream size
    std::atomic<bool> m_BeamWaitIdr;         // the decoder waits for the IDR frame at the new size
    std::atomic<int> m_BeamResizeFirstFrame; // first frame at the new size
    NvApp m_BeamSwitchTarget;
    QString m_BeamSwitchLabel;
    // LiStartConnection() fills in missing callbacks in the structures it gets, so a
    // second start needs them as they were before the first
    DECODER_RENDERER_CALLBACKS m_BeamVideoCallbacks;
    AUDIO_RENDERER_CALLBACKS m_BeamAudioCallbacks;
    // Unstable network (VPN) profile for this stream: smaller video packets, an audio
    // jitter buffer and a deeper decode queue here, even pacing on the server
    bool m_BeamUnstableNetwork;

    // Beam: shared clipboard. The text goes to the server when the stream window gets
    // the focus, the server's comes here when the window loses it.
    bool beamClipboardEnabled() const;
    void beamClipboardToHost();
    void beamClipboardFromHost();
    void beamClipboardArrived(QString* text, quint32 sequence);
    QString m_BeamClipboardSynced;   // text both sides have (sent or received last)
    QString m_BeamClipboardSending;  // text on its way to the server
    quint32 m_BeamClipboardHostSeq;  // the server's clipboard sequence number seen last

    static CONNECTION_LISTENER_CALLBACKS k_ConnCallbacks;
    static Session* s_ActiveSession;
    static QSemaphore s_ActiveSessionSemaphore;
};
