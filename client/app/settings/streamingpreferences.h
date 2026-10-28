#pragma once

#include <QObject>
#include <QRect>
#include <QQmlEngine>

class StreamingPreferences : public QObject
{
    Q_OBJECT

public:
    static StreamingPreferences* get(QQmlEngine *qmlEngine = nullptr);

    Q_INVOKABLE static int
    getDefaultBitrate(int width, int height, int fps, bool yuv444);

    Q_INVOKABLE void save();

    void reload();

    enum AudioConfig
    {
        AC_STEREO,
        AC_51_SURROUND,
        AC_71_SURROUND
    };
    Q_ENUM(AudioConfig)

    enum VideoCodecConfig
    {
        VCC_AUTO,
        VCC_FORCE_H264,
        VCC_FORCE_HEVC,
        VCC_FORCE_HEVC_HDR_DEPRECATED, // Kept for backwards compatibility
        VCC_FORCE_AV1
    };
    Q_ENUM(VideoCodecConfig)

    enum VideoDecoderSelection
    {
        VDS_AUTO,
        VDS_FORCE_HARDWARE,
        VDS_FORCE_SOFTWARE
    };
    Q_ENUM(VideoDecoderSelection)

    // Mac only (for now)
    enum RendererSelection
    {
        RS_PROBE_ONLY = -1, // Only valid for probing decoder properties
        RS_AUTO,
        RS_VULKAN,
        RS_METAL,
        RS_AVSBDL
    };
    Q_ENUM(RendererSelection)

    enum WindowMode
    {
        WM_FULLSCREEN,
        WM_FULLSCREEN_DESKTOP,
        WM_WINDOWED
    };
    Q_ENUM(WindowMode)

    enum UIDisplayMode
    {
        UI_WINDOWED,
        UI_MAXIMIZED,
        UI_FULLSCREEN
    };
    Q_ENUM(UIDisplayMode)

    // New entries must go at the end of the enum
    // to avoid renumbering existing entries (which
    // would affect existing user preferences).
    enum Language
    {
        LANG_AUTO,
        LANG_EN,
        LANG_FR,
        LANG_ZH_CN,
        LANG_DE,
        LANG_NB_NO,
        LANG_RU,
        LANG_ES,
        LANG_JA,
        LANG_VI,
        LANG_TH,
        LANG_KO,
        LANG_HU,
        LANG_NL,
        LANG_SV,
        LANG_TR,
        LANG_UK,
        LANG_ZH_TW,
        LANG_PT,
        LANG_PT_BR,
        LANG_EL,
        LANG_IT,
        LANG_HI,
        LANG_PL,
        LANG_CS,
        LANG_HE,
        LANG_CKB,
        LANG_LT,
        LANG_ET,
        LANG_BG,
        LANG_EO,
        LANG_TA,
    };
    Q_ENUM(Language);

    enum CaptureSysKeysMode
    {
        CSK_OFF,
        CSK_FULLSCREEN,
        CSK_ALWAYS,
    };
    Q_ENUM(CaptureSysKeysMode);

    // Beam: two sets of stream settings, chosen on the main screen
    enum BeamMode
    {
        BM_FULL, // «Полный захват»: full screen, keyboard and mouse captured, the monitor's mode
        BM_WORK, // «Рабочий»: a window, a normal pointer, system keys stay here, the clipboard
    };
    Q_ENUM(BeamMode);

    enum BeamColorScheme
    {
        BCS_SYSTEM,
        BCS_LIGHT,
        BCS_DARK,
    };
    Q_ENUM(BeamColorScheme);

    Q_PROPERTY(int width MEMBER width NOTIFY displayModeChanged)
    Q_PROPERTY(int height MEMBER height NOTIFY displayModeChanged)
    Q_PROPERTY(int fps MEMBER fps NOTIFY displayModeChanged)
    Q_PROPERTY(int bitrateKbps MEMBER bitrateKbps NOTIFY bitrateChanged)
    Q_PROPERTY(bool unlockBitrate MEMBER unlockBitrate NOTIFY unlockBitrateChanged)
    Q_PROPERTY(bool autoAdjustBitrate MEMBER autoAdjustBitrate NOTIFY autoAdjustBitrateChanged)
    Q_PROPERTY(bool enableVsync MEMBER enableVsync NOTIFY enableVsyncChanged)
    Q_PROPERTY(bool gameOptimizations MEMBER gameOptimizations NOTIFY gameOptimizationsChanged)
    Q_PROPERTY(bool playAudioOnHost MEMBER playAudioOnHost NOTIFY playAudioOnHostChanged)
    Q_PROPERTY(bool multiController MEMBER multiController NOTIFY multiControllerChanged)
    Q_PROPERTY(bool enableMdns MEMBER enableMdns NOTIFY enableMdnsChanged)
    Q_PROPERTY(bool quitAppAfter MEMBER quitAppAfter NOTIFY quitAppAfterChanged)
    Q_PROPERTY(bool absoluteMouseMode MEMBER absoluteMouseMode NOTIFY absoluteMouseModeChanged)
    Q_PROPERTY(bool absoluteTouchMode MEMBER absoluteTouchMode NOTIFY absoluteTouchModeChanged)
    Q_PROPERTY(bool framePacing MEMBER framePacing NOTIFY framePacingChanged)
    Q_PROPERTY(bool connectionWarnings MEMBER connectionWarnings NOTIFY connectionWarningsChanged)
    Q_PROPERTY(bool configurationWarnings MEMBER configurationWarnings NOTIFY configurationWarningsChanged)
    Q_PROPERTY(bool richPresence MEMBER richPresence NOTIFY richPresenceChanged)
    Q_PROPERTY(bool gamepadMouse MEMBER gamepadMouse NOTIFY gamepadMouseChanged)
    Q_PROPERTY(bool detectNetworkBlocking MEMBER detectNetworkBlocking NOTIFY detectNetworkBlockingChanged)
    Q_PROPERTY(bool showPerformanceOverlay MEMBER showPerformanceOverlay NOTIFY showPerformanceOverlayChanged)
    Q_PROPERTY(AudioConfig audioConfig MEMBER audioConfig NOTIFY audioConfigChanged)
    Q_PROPERTY(VideoCodecConfig videoCodecConfig MEMBER videoCodecConfig NOTIFY videoCodecConfigChanged)
    Q_PROPERTY(bool enableHdr MEMBER enableHdr NOTIFY enableHdrChanged)
    Q_PROPERTY(bool enableYUV444 MEMBER enableYUV444 NOTIFY enableYUV444Changed)
    Q_PROPERTY(VideoDecoderSelection videoDecoderSelection MEMBER videoDecoderSelection NOTIFY videoDecoderSelectionChanged)
    Q_PROPERTY(RendererSelection rendererSelection MEMBER rendererSelection NOTIFY rendererSelectionChanged)
    Q_PROPERTY(WindowMode windowMode MEMBER windowMode NOTIFY windowModeChanged)
    Q_PROPERTY(WindowMode recommendedFullScreenMode MEMBER recommendedFullScreenMode CONSTANT)
    Q_PROPERTY(UIDisplayMode uiDisplayMode MEMBER uiDisplayMode NOTIFY uiDisplayModeChanged)
    Q_PROPERTY(bool swapMouseButtons MEMBER swapMouseButtons NOTIFY mouseButtonsChanged)
    Q_PROPERTY(bool muteOnFocusLoss MEMBER muteOnFocusLoss NOTIFY muteOnFocusLossChanged)
    Q_PROPERTY(bool backgroundGamepad MEMBER backgroundGamepad NOTIFY backgroundGamepadChanged)
    Q_PROPERTY(bool reverseScrollDirection MEMBER reverseScrollDirection NOTIFY reverseScrollDirectionChanged)
    Q_PROPERTY(bool swapFaceButtons MEMBER swapFaceButtons NOTIFY swapFaceButtonsChanged)
    Q_PROPERTY(bool keepAwake MEMBER keepAwake NOTIFY keepAwakeChanged)
    Q_PROPERTY(bool beamViewOnly MEMBER beamViewOnly NOTIFY beamViewOnlyChanged)
    Q_PROPERTY(bool beamOverlayButton MEMBER beamOverlayButton NOTIFY beamOverlayButtonChanged)
    Q_PROPERTY(int beamOverlaySize MEMBER beamOverlaySize NOTIFY beamOverlaySizeChanged)
    Q_PROPERTY(int beamOverlayMargin MEMBER beamOverlayMargin NOTIFY beamOverlayMarginChanged)
    Q_PROPERTY(int beamOverlayCorner READ beamOverlayCorner WRITE setBeamOverlayCorner NOTIFY beamOverlayCornerChanged)
    Q_PROPERTY(int beamOverlayMode MEMBER beamOverlayMode NOTIFY beamOverlayModeChanged)
    Q_PROPERTY(int beamCompactPosition MEMBER beamCompactPosition NOTIFY beamCompactPositionChanged)
    Q_PROPERTY(bool beamCompactAutoHide MEMBER beamCompactAutoHide NOTIFY beamCompactAutoHideChanged)
    Q_PROPERTY(bool beamCompactPinned MEMBER beamCompactPinned NOTIFY beamCompactPinnedChanged)
    Q_PROPERTY(int beamCompactOpacity MEMBER beamCompactOpacity NOTIFY beamCompactOpacityChanged)
    Q_PROPERTY(int beamCompactCorner READ beamCompactCorner WRITE setBeamCompactCorner NOTIFY beamCompactPositionRevisionChanged)
    Q_PROPERTY(double beamCompactX READ beamCompactX WRITE setBeamCompactX NOTIFY beamCompactPositionChanged)
    Q_PROPERTY(double beamCompactY READ beamCompactY WRITE setBeamCompactY NOTIFY beamCompactPositionChanged)
    Q_PROPERTY(int beamCompactPositionRevision READ beamCompactPositionRevision NOTIFY beamCompactPositionChanged)
    Q_PROPERTY(int beamDrawingColor MEMBER beamDrawingColor NOTIFY beamDrawingColorChanged)
    Q_PROPERTY(int beamDrawingWidth MEMBER beamDrawingWidth NOTIFY beamDrawingWidthChanged)
    Q_PROPERTY(int beamDrawingTool MEMBER beamDrawingTool NOTIFY beamDrawingToolChanged)
    Q_PROPERTY(int beamDrawingOpacity MEMBER beamDrawingOpacity NOTIFY beamDrawingOpacityChanged)
    Q_PROPERTY(int beamDrawingLifetime MEMBER beamDrawingLifetime NOTIFY beamDrawingLifetimeChanged)
    Q_PROPERTY(bool beamStretch MEMBER beamStretch NOTIFY beamStretchChanged)
    Q_PROPERTY(bool beamPip MEMBER beamPip NOTIFY beamPipChanged)
    Q_PROPERTY(bool beamStartAudio MEMBER beamStartAudio NOTIFY beamStartAudioChanged)
    Q_PROPERTY(bool beamSwissTheme MEMBER beamSwissTheme NOTIFY beamSwissThemeChanged)
    Q_PROPERTY(bool beamLightTheme READ isBeamLightTheme WRITE setBeamLightTheme NOTIFY beamLightThemeChanged)
    Q_PROPERTY(BeamColorScheme beamColorScheme READ getBeamColorScheme WRITE setBeamColorScheme NOTIFY beamColorSchemeChanged)
    Q_PROPERTY(bool beamSystemDarkTheme READ isBeamSystemDarkTheme NOTIFY beamSystemColorSchemeChanged)
    Q_PROPERTY(bool beamClipboard MEMBER beamClipboard NOTIFY beamClipboardChanged)
    Q_PROPERTY(bool beamAdaptiveNetwork MEMBER beamAdaptiveNetwork NOTIFY beamAdaptiveNetworkChanged)
    Q_PROPERTY(CaptureSysKeysMode captureSysKeysMode MEMBER captureSysKeysMode NOTIFY captureSysKeysModeChanged)
    Q_PROPERTY(Language language MEMBER language NOTIFY languageChanged);
    // Beam: the mode whose settings are in use; changing it saves the settings of the
    // old mode and loads those of the new one
    Q_PROPERTY(int beamMode READ getBeamMode WRITE setBeamMode NOTIFY beamModeChanged)

    int getBeamMode() const { return beamMode; }
    void setBeamMode(int mode);
    BeamColorScheme getBeamColorScheme() const { return m_BeamColorScheme; }
    void setBeamColorScheme(BeamColorScheme scheme);
    bool isBeamLightTheme() const { return beamLightTheme; }
    void setBeamLightTheme(bool light);
    bool isBeamSystemDarkTheme() const { return m_SystemDarkTheme; }

    Q_INVOKABLE bool retranslate();

    // Directly accessible members for preferences
    int width;
    int height;
    int fps;
    int bitrateKbps;
    bool unlockBitrate;
    bool autoAdjustBitrate;
    bool enableVsync;
    bool gameOptimizations;
    bool playAudioOnHost;
    bool multiController;
    bool enableMdns;
    bool quitAppAfter;
    bool absoluteMouseMode;
    bool absoluteTouchMode;
    bool framePacing;
    bool connectionWarnings;
    bool configurationWarnings;
    bool richPresence;
    bool gamepadMouse;
    bool detectNetworkBlocking;
    bool showPerformanceOverlay;
    bool swapMouseButtons;
    bool muteOnFocusLoss;
    bool backgroundGamepad;
    bool reverseScrollDirection;
    bool swapFaceButtons;
    bool keepAwake;
    bool beamOverlayButton;
    int beamOverlaySize;    ///< Beam button size, percent of the window-adaptive size (50..200).
    int beamOverlayMargin;  ///< Gap to the window edges, percent of the button size (0..300).
    int beamOverlayMode = 0; // 0: classic button, 1: compact panel.
    int beamCompactPosition = 0; // 0: top-center, 1: bottom-center.
    bool beamCompactAutoHide = false;
    bool beamCompactPinned = false;
    int beamCompactOpacity = 90; // Percent.
    int beamDrawingColor = 0xffca28; ///< RGB, without an alpha byte.
    int beamDrawingWidth = 4; ///< Pen/eraser width, 1..12 pixels.
    int beamDrawingTool = 0; ///< 0 pen, 1 eraser.
    int beamDrawingOpacity = 100; ///< Line opacity, 20..100 percent.
    int beamDrawingLifetime = 1; ///< New strokes expire after 1..60 seconds (default 1).

    /** Window corner of the Beam button (0 top left, 1 top right, 2 bottom left, 3 bottom right).
     * Stored directly in "beamoverlay/corner", which a session also updates after a drag,
     * so save() never writes a stale value over it. */
    int beamOverlayCorner() const;
    void setBeamOverlayCorner(int corner);
    /** Beam button rectangle in a width x height window at 1x scale, for the settings preview. */
    Q_INVOKABLE QRect beamOverlayPreview(int width, int height) const;
    /** Compact placement has separate direct keys so save() cannot undo a session drag. */
    int beamCompactCorner() const;
    void setBeamCompactCorner(int corner);
    double beamCompactX() const;
    double beamCompactY() const;
    void setBeamCompactX(double position);
    void setBeamCompactY(double position);
    int beamCompactPositionRevision() const;
    Q_INVOKABLE void resetBeamCompactPosition();
    bool beamStretch;
    bool beamPip;
    bool beamStartAudio;
    bool beamSwissTheme = true; // Application appearance; independent of stream profiles.
    bool beamLightTheme = true; // Effective scheme; the legacy property setter selects manual light/dark.
    bool beamViewOnly; // Beam: watch without sending any input
    bool beamClipboard; // Beam: text copied here can be pasted on the host and back
    bool beamAdaptiveNetwork;
    int packetSize;
    AudioConfig audioConfig;
    VideoCodecConfig videoCodecConfig;
    bool enableHdr;
    bool enableYUV444;
    VideoDecoderSelection videoDecoderSelection;
    WindowMode windowMode;
    WindowMode recommendedFullScreenMode;
    UIDisplayMode uiDisplayMode;
    Language language;
    CaptureSysKeysMode captureSysKeysMode;
    RendererSelection rendererSelection;
    BeamMode beamMode;

signals:
    void displayModeChanged();
    void bitrateChanged();
    void unlockBitrateChanged();
    void autoAdjustBitrateChanged();
    void enableVsyncChanged();
    void gameOptimizationsChanged();
    void playAudioOnHostChanged();
    void multiControllerChanged();
    void unsupportedFpsChanged();
    void enableMdnsChanged();
    void quitAppAfterChanged();
    void absoluteMouseModeChanged();
    void absoluteTouchModeChanged();
    void audioConfigChanged();
    void videoCodecConfigChanged();
    void enableHdrChanged();
    void enableYUV444Changed();
    void videoDecoderSelectionChanged();
    void uiDisplayModeChanged();
    void windowModeChanged();
    void framePacingChanged();
    void connectionWarningsChanged();
    void configurationWarningsChanged();
    void richPresenceChanged();
    void gamepadMouseChanged();
    void detectNetworkBlockingChanged();
    void showPerformanceOverlayChanged();
    void mouseButtonsChanged();
    void muteOnFocusLossChanged();
    void backgroundGamepadChanged();
    void reverseScrollDirectionChanged();
    void swapFaceButtonsChanged();
    void captureSysKeysModeChanged();
    void keepAwakeChanged();
    void beamViewOnlyChanged();
    void beamOverlayButtonChanged();
    void beamOverlaySizeChanged();
    void beamOverlayMarginChanged();
    void beamOverlayCornerChanged();
    void beamOverlayModeChanged();
    void beamCompactPositionChanged();
    void beamCompactPositionRevisionChanged();
    void beamCompactAutoHideChanged();
    void beamCompactPinnedChanged();
    void beamCompactOpacityChanged();
    void beamDrawingColorChanged();
    void beamDrawingWidthChanged();
    void beamDrawingToolChanged();
    void beamDrawingOpacityChanged();
    void beamDrawingLifetimeChanged();
    void beamStretchChanged();
    void beamPipChanged();
    void beamStartAudioChanged();
    void beamSwissThemeChanged();
    void beamLightThemeChanged();
    void beamColorSchemeChanged();
    void beamSystemColorSchemeChanged();
    void beamClipboardChanged();
    void beamAdaptiveNetworkChanged();
    void languageChanged();
    void rendererSelectionChanged();
    void beamModeChanged();

private:
    explicit StreamingPreferences(QQmlEngine *qmlEngine);

    QString getSuffixFromLanguage(Language lang);
    void updateSystemColorScheme(bool dark);
    bool eventFilter(QObject* watched, QEvent* event) override;

    QQmlEngine* m_QmlEngine;
    BeamColorScheme m_BeamColorScheme = BCS_SYSTEM;
    bool m_SystemDarkTheme = false;
};

