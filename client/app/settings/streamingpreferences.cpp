#include "streamingpreferences.h"
#include "utils.h"
#include "streaming/beamoverlaydrag.h"

#include <QGuiApplication>
#include <QScreen>
#include <QSettings>
#include <QTranslator>
#include <QCoreApplication>
#include <QLocale>
#include <QReadWriteLock>
#include <QStyleHints>
#include <QPalette>
#include <QEvent>
#include <QtMath>

#include <QtDebug>

#define SER_STREAMSETTINGS "streamsettings"
#define SER_WIDTH "width"
#define SER_HEIGHT "height"
#define SER_FPS "fps"
#define SER_BITRATE "bitrate"
#define SER_UNLOCK_BITRATE "unlockbitrate"
#define SER_AUTOADJUSTBITRATE "autoadjustbitrate"
#define SER_FULLSCREEN "fullscreen"
#define SER_VSYNC "vsync"
#define SER_GAMEOPTS "gameopts"
#define SER_HOSTAUDIO "hostaudio"
#define SER_MULTICONT "multicontroller"
#define SER_AUDIOCFG "audiocfg"
#define SER_VIDEOCFG "videocfg"
#define SER_HDR "hdr"
#define SER_YUV444 "yuv444"
#define SER_VIDEODEC "videodec"
#define SER_WINDOWMODE "windowmode"
#define SER_MDNS "mdns"
#define SER_QUITAPPAFTER "quitAppAfter"
#define SER_ABSMOUSEMODE "mouseacceleration"
#define SER_ABSTOUCHMODE "abstouchmode"
#define SER_STARTWINDOWED "startwindowed"
#define SER_FRAMEPACING "framepacing"
#define SER_CONNWARNINGS "connwarnings"
#define SER_CONFWARNINGS "confwarnings"
#define SER_UIDISPLAYMODE "uidisplaymode"
#define SER_RICHPRESENCE "richpresence"
#define SER_GAMEPADMOUSE "gamepadmouse"
#define SER_DEFAULTVER "defaultver"
#define SER_PACKETSIZE "packetsize"
#define SER_DETECTNETBLOCKING "detectnetblocking"
#define SER_SHOWPERFOVERLAY "showperfoverlay"
#define SER_SWAPMOUSEBUTTONS "swapmousebuttons"
#define SER_MUTEONFOCUSLOSS "muteonfocusloss"
#define SER_BACKGROUNDGAMEPAD "backgroundgamepad"
#define SER_REVERSESCROLL "reversescroll"
#define SER_SWAPFACEBUTTONS "swapfacebuttons"
#define SER_CAPTURESYSKEYS "capturesyskeys"
#define SER_KEEPAWAKE "keepawake"
#define SER_BEAMVIEWONLY "beamviewonly"
#define SER_BEAMOVERLAYBUTTON "beamoverlaybutton"
#define SER_BEAMOVERLAYSIZE "beamoverlaysize"
#define SER_BEAMOVERLAYMARGIN "beamoverlaymargin"
#define SER_BEAMOVERLAYCORNER "beamoverlay/corner"
#define SER_BEAMOVERLAYMODE "beamoverlay/mode"
#define SER_BEAMCOMPACTPOSITION "beamoverlay/compactPosition"
#define SER_BEAMCOMPACTAUTOHIDE "beamoverlay/compactAutoHide"
#define SER_BEAMCOMPACTPINNED "beamoverlay/compactPinned"
#define SER_BEAMCOMPACTOPACITY "beamoverlay/compactOpacity"
#define SER_BEAMCOMPACTCORNER "beamoverlay/compactCorner"
#define SER_BEAMCOMPACTX "beamoverlay/compactX"
#define SER_BEAMCOMPACTY "beamoverlay/compactY"
#define SER_BEAMCOMPACTREVISION "beamoverlay/compactRevision"
#define SER_BEAMDRAWINGCOLOR "beamdrawing/color"
#define SER_BEAMDRAWINGWIDTH "beamdrawing/width"
#define SER_BEAMDRAWINGTOOL "beamdrawing/tool"
#define SER_BEAMDRAWINGOPACITY "beamdrawing/opacity"
#define SER_BEAMDRAWINGLIFETIME "beamdrawing/lifetime"
#define SER_BEAMSTRETCH "beamstretch"
#define SER_BEAMPIP "beampip"
#define SER_BEAMSTARTAUDIO "beamstartaudio"
#define SER_BEAMCLIPBOARD "beamclipboard"
#define SER_LANGUAGE "language"
#define SER_BEAMMODE "beammode"
#define SER_RENDERER "renderer"

#define CURRENT_DEFAULT_VER 2

static StreamingPreferences* s_GlobalPrefs;

Q_GLOBAL_STATIC(QReadWriteLock, s_GlobalPrefsLock)

StreamingPreferences::StreamingPreferences(QQmlEngine *qmlEngine)
    : m_QmlEngine(qmlEngine)
{
    m_SystemDarkTheme = QGuiApplication::palette().color(QPalette::Window).lightness() < 128;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    auto hints = QGuiApplication::styleHints();
    if (hints->colorScheme() != Qt::ColorScheme::Unknown) {
        m_SystemDarkTheme = hints->colorScheme() == Qt::ColorScheme::Dark;
    }
    // Qt receives Windows theme notifications through its native platform plugin.
    // Keep listening in manual mode so returning to System uses the latest scheme.
    connect(hints, &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme scheme) {
        updateSystemColorScheme(scheme == Qt::ColorScheme::Unknown
            ? QGuiApplication::palette().color(QPalette::Window).lightness() < 128
            : scheme == Qt::ColorScheme::Dark);
    });
#endif
    qGuiApp->installEventFilter(this);
    reload();
}

bool StreamingPreferences::eventFilter(QObject* watched, QEvent* event)
{
    // Older Qt/platforms without a color-scheme hint still notify palette changes.
    if (event->type() == QEvent::ApplicationPaletteChange
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
            && QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Unknown
#endif
            ) {
        updateSystemColorScheme(QGuiApplication::palette().color(QPalette::Window).lightness() < 128);
    }
    return QObject::eventFilter(watched, event);
}

void StreamingPreferences::updateSystemColorScheme(bool dark)
{
    if (m_SystemDarkTheme == dark) {
        return;
    }
    m_SystemDarkTheme = dark;
    emit beamSystemColorSchemeChanged();
    setBeamColorScheme(m_BeamColorScheme);
}

void StreamingPreferences::setBeamColorScheme(BeamColorScheme scheme)
{
    if (scheme < BCS_SYSTEM || scheme > BCS_DARK) {
        return;
    }
    if (m_BeamColorScheme != scheme) {
        m_BeamColorScheme = scheme;
        emit beamColorSchemeChanged();
    }
    const bool light = scheme == BCS_LIGHT || (scheme == BCS_SYSTEM && !m_SystemDarkTheme);
    if (beamLightTheme != light) {
        beamLightTheme = light;
        emit beamLightThemeChanged();
    }
}

void StreamingPreferences::setBeamLightTheme(bool light)
{
    setBeamColorScheme(light ? BCS_LIGHT : BCS_DARK);
}

StreamingPreferences* StreamingPreferences::get(QQmlEngine *qmlEngine)
{
    {
        QReadLocker readGuard(s_GlobalPrefsLock);

        // If we have a preference object and it's associated with a QML engine or
        // if the caller didn't specify a QML engine, return the existing object.
        if (s_GlobalPrefs && (s_GlobalPrefs->m_QmlEngine || !qmlEngine)) {
            // The lifetime logic here relies on the QML engine also being a singleton.
            Q_ASSERT(!qmlEngine || s_GlobalPrefs->m_QmlEngine == qmlEngine);
            return s_GlobalPrefs;
        }
    }

    {
        QWriteLocker writeGuard(s_GlobalPrefsLock);

        // If we already have an preference object but the QML engine is now available,
        // associate the QML engine with the preferences.
        if (s_GlobalPrefs) {
            if (!s_GlobalPrefs->m_QmlEngine) {
                s_GlobalPrefs->m_QmlEngine = qmlEngine;
            }
            else {
                // We could reach this codepath if another thread raced with us
                // and created the object while we were outside the pref lock.
                Q_ASSERT(!qmlEngine || s_GlobalPrefs->m_QmlEngine == qmlEngine);
            }
        }
        else {
            s_GlobalPrefs = new StreamingPreferences(qmlEngine);
        }

        return s_GlobalPrefs;
    }
}

// Beam: these settings belong to a mode («Полный захват» / «Рабочий») and are kept per mode
static const char* const k_BeamModeKeys[] = {
    SER_WIDTH, SER_HEIGHT, SER_FPS, SER_BITRATE, SER_UNLOCK_BITRATE, SER_AUTOADJUSTBITRATE,
    SER_VSYNC, SER_HOSTAUDIO, SER_ABSMOUSEMODE, SER_FRAMEPACING, SER_AUDIOCFG, SER_HDR,
    SER_YUV444, SER_VIDEOCFG, SER_WINDOWMODE, SER_CAPTURESYSKEYS, SER_BEAMCLIPBOARD,
};

static QString beamModeKey(StreamingPreferences::BeamMode mode, const char* key)
{
    for (const char* modeKey : k_BeamModeKeys) {
        if (qstrcmp(modeKey, key) == 0) {
            return QString(mode == StreamingPreferences::BM_FULL ? "modefull/" : "modework/") + key;
        }
    }
    return QString(key);
}

void StreamingPreferences::setBeamMode(int mode)
{
    if (mode == beamMode || (mode != BM_FULL && mode != BM_WORK)) {
        return;
    }

    save();
    QSettings().setValue(SER_BEAMMODE, mode);
    reload();

    emit displayModeChanged();
    emit bitrateChanged();
    emit unlockBitrateChanged();
    emit autoAdjustBitrateChanged();
    emit enableVsyncChanged();
    emit playAudioOnHostChanged();
    emit absoluteMouseModeChanged();
    emit framePacingChanged();
    emit audioConfigChanged();
    emit enableHdrChanged();
    emit enableYUV444Changed();
    emit videoCodecConfigChanged();
    emit windowModeChanged();
    emit captureSysKeysModeChanged();
    emit beamClipboardChanged();
    emit beamModeChanged();
}

void StreamingPreferences::reload()
{
    QSettings settings;

    // Beam: which mode is used, and a value of that mode. Settings saved before the modes
    // existed become those of «Рабочий».
    beamMode = static_cast<BeamMode>(settings.value(SER_BEAMMODE, static_cast<int>(BM_WORK)).toInt());
    if (beamMode != BM_FULL && beamMode != BM_WORK) {
        beamMode = BM_WORK;
    }
    const bool full = beamMode == BM_FULL;
    auto modeValue = [&](const char* key, const QVariant& workDefault, const QVariant& fullDefault) {
        const QString modeKey = beamModeKey(beamMode, key);
        if (settings.contains(modeKey)) {
            return settings.value(modeKey);
        }
        if (!full && settings.contains(key)) {
            return settings.value(key);
        }
        return full ? fullDefault : workDefault;
    };

    // «Полный захват» starts at this computer's screen: its resolution and refresh rate
    int nativeWidth = 1920, nativeHeight = 1080, nativeFps = 60;
    if (QScreen* screen = QGuiApplication::primaryScreen()) {
        const QSize size = screen->size() * screen->devicePixelRatio();
        nativeWidth = size.width() & ~1;
        nativeHeight = size.height() & ~1;
        nativeFps = qBound(30, qRound(screen->refreshRate()), 240);
    }

    int defaultVer = settings.value(SER_DEFAULTVER, 0).toInt();

#ifdef Q_OS_DARWIN
    recommendedFullScreenMode = WindowMode::WM_FULLSCREEN_DESKTOP;
#else
    // Wayland doesn't support modesetting, so use fullscreen desktop mode
    // unless we have a slow GPU (which can take advantage of wp_viewporter
    // to reduce GPU load with lower resolution video streams).
    if (WMUtils::isRunningWayland() && !WMUtils::isGpuSlow()) {
        recommendedFullScreenMode = WindowMode::WM_FULLSCREEN_DESKTOP;
    }
    else {
        recommendedFullScreenMode = WindowMode::WM_FULLSCREEN;
    }
#endif

    // «Рабочий» (a fresh install; saved choices stay): 720p 60 FPS 10 Mbit/s in a window,
    // no V-Sync, the host keeps its sound, the mouse works as for a remote desktop.
    // «Полный захват»: this computer's screen mode, full screen, the sound here.
    width = modeValue(SER_WIDTH, 1280, nativeWidth).toInt();
    height = modeValue(SER_HEIGHT, 720, nativeHeight).toInt();
    fps = modeValue(SER_FPS, 60, nativeFps).toInt();
    enableYUV444 = modeValue(SER_YUV444, false, false).toBool();
    bitrateKbps = modeValue(SER_BITRATE, getDefaultBitrate(width, height, fps, enableYUV444),
                            getDefaultBitrate(width, height, fps, enableYUV444)).toInt();
    unlockBitrate = modeValue(SER_UNLOCK_BITRATE, false, false).toBool();
    autoAdjustBitrate = modeValue(SER_AUTOADJUSTBITRATE, true, true).toBool();
    enableVsync = modeValue(SER_VSYNC, true, true).toBool();
    gameOptimizations = settings.value(SER_GAMEOPTS, true).toBool();
    playAudioOnHost = modeValue(SER_HOSTAUDIO, true, false).toBool();
    multiController = settings.value(SER_MULTICONT, true).toBool();
    enableMdns = settings.value(SER_MDNS, true).toBool();
    quitAppAfter = settings.value(SER_QUITAPPAFTER, false).toBool();
    absoluteMouseMode = modeValue(SER_ABSMOUSEMODE, true, false).toBool();
    absoluteTouchMode = settings.value(SER_ABSTOUCHMODE, true).toBool();
    framePacing = modeValue(SER_FRAMEPACING, false, false).toBool();
    connectionWarnings = settings.value(SER_CONNWARNINGS, true).toBool();
    configurationWarnings = settings.value(SER_CONFWARNINGS, true).toBool();
    richPresence = settings.value(SER_RICHPRESENCE, true).toBool();
    gamepadMouse = settings.value(SER_GAMEPADMOUSE, true).toBool();
    detectNetworkBlocking = settings.value(SER_DETECTNETBLOCKING, true).toBool();
    showPerformanceOverlay = settings.value(SER_SHOWPERFOVERLAY, false).toBool();
    packetSize = settings.value(SER_PACKETSIZE, 0).toInt();
    swapMouseButtons = settings.value(SER_SWAPMOUSEBUTTONS, false).toBool();
    muteOnFocusLoss = settings.value(SER_MUTEONFOCUSLOSS, false).toBool();
    backgroundGamepad = settings.value(SER_BACKGROUNDGAMEPAD, false).toBool();
    reverseScrollDirection = settings.value(SER_REVERSESCROLL, false).toBool();
    swapFaceButtons = settings.value(SER_SWAPFACEBUTTONS, false).toBool();
    keepAwake = settings.value(SER_KEEPAWAKE, true).toBool();
    beamViewOnly = settings.value(SER_BEAMVIEWONLY, false).toBool();
    beamOverlayButton = settings.value(SER_BEAMOVERLAYBUTTON, true).toBool();
    beamOverlaySize = qBound(50, settings.value(SER_BEAMOVERLAYSIZE, 100).toInt(), 200);
    beamOverlayMargin = qBound(0, settings.value(SER_BEAMOVERLAYMARGIN, 100).toInt(), 300);
    beamOverlayMode = qBound(0, settings.value(SER_BEAMOVERLAYMODE, 0).toInt(), 1);
    beamCompactPosition = qBound(0, settings.value(SER_BEAMCOMPACTPOSITION, 0).toInt(), 1);
    beamCompactAutoHide = settings.value(SER_BEAMCOMPACTAUTOHIDE, false).toBool();
    beamCompactPinned = settings.value(SER_BEAMCOMPACTPINNED, false).toBool();
    beamCompactOpacity = qBound(40, settings.value(SER_BEAMCOMPACTOPACITY, 90).toInt(), 100);
    beamDrawingColor = qBound(0, settings.value(SER_BEAMDRAWINGCOLOR, 0xffca28).toInt(), 0xffffff);
    beamDrawingWidth = qBound(1, settings.value(SER_BEAMDRAWINGWIDTH, 4).toInt(), 12);
    beamDrawingTool = qBound(0, settings.value(SER_BEAMDRAWINGTOOL, 0).toInt(), 1);
    beamDrawingOpacity = qBound(20, settings.value(SER_BEAMDRAWINGOPACITY, 100).toInt(), 100);
    beamDrawingLifetime = qBound(1, settings.value(SER_BEAMDRAWINGLIFETIME, 1).toInt(), 60);
    beamStretch = settings.value(SER_BEAMSTRETCH, false).toBool();
    beamPip = settings.value(SER_BEAMPIP, false).toBool();
    beamStartAudio = settings.value(SER_BEAMSTARTAUDIO, true).toBool();
    const bool swiss = settings.value("beamSwissTheme", true).toBool();
    if (beamSwissTheme != swiss) {
        beamSwissTheme = swiss;
        emit beamSwissThemeChanged();
    }
    // Explicit legacy choices keep their appearance, including the light-only
    // Swiss preview. Absent appearance keys identify the new Swiss/System default.
    const bool hasLegacyAppearance = settings.contains("beamSwissTheme") || settings.contains("beamLightTheme");
    const bool legacyLight = settings.value("beamLightTheme", settings.value("beamSwissTheme", false)).toBool();
    const auto legacyScheme = hasLegacyAppearance ? (legacyLight ? BCS_LIGHT : BCS_DARK) : BCS_SYSTEM;
    bool validScheme = false;
    const int scheme = settings.value("beamColorScheme", static_cast<int>(legacyScheme)).toInt(&validScheme);
    setBeamColorScheme(validScheme && scheme >= BCS_SYSTEM && scheme <= BCS_DARK
        ? static_cast<BeamColorScheme>(scheme) : legacyScheme);
    beamClipboard = modeValue(SER_BEAMCLIPBOARD, true, false).toBool();
    beamAdaptiveNetwork = settings.value("beamAdaptiveNetwork", true).toBool();
    enableHdr = modeValue(SER_HDR, false, false).toBool();
    captureSysKeysMode = static_cast<CaptureSysKeysMode>(modeValue(SER_CAPTURESYSKEYS,
                                                                   static_cast<int>(CaptureSysKeysMode::CSK_OFF),
                                                                   static_cast<int>(CaptureSysKeysMode::CSK_FULLSCREEN)).toInt());
    audioConfig = static_cast<AudioConfig>(modeValue(SER_AUDIOCFG,
                                                     static_cast<int>(AudioConfig::AC_STEREO),
                                                     static_cast<int>(AudioConfig::AC_STEREO)).toInt());
    videoCodecConfig = static_cast<VideoCodecConfig>(modeValue(SER_VIDEOCFG,
                                                               static_cast<int>(VideoCodecConfig::VCC_AUTO),
                                                               static_cast<int>(VideoCodecConfig::VCC_AUTO)).toInt());
    videoDecoderSelection = static_cast<VideoDecoderSelection>(settings.value(SER_VIDEODEC,
                                                  static_cast<int>(VideoDecoderSelection::VDS_AUTO)).toInt());
    rendererSelection = static_cast<RendererSelection>(settings.value(SER_RENDERER,
                                                  static_cast<int>(RendererSelection::RS_AUTO)).toInt());
    windowMode = static_cast<WindowMode>(modeValue(SER_WINDOWMODE,
                                                   // Try to load from the old preference value too
                                                   static_cast<int>(settings.value(SER_FULLSCREEN, false).toBool() ?
                                                                        recommendedFullScreenMode : WindowMode::WM_WINDOWED),
                                                   static_cast<int>(recommendedFullScreenMode)).toInt());
    uiDisplayMode = static_cast<UIDisplayMode>(settings.value(SER_UIDISPLAYMODE,
                                               static_cast<int>(settings.value(SER_STARTWINDOWED, true).toBool() ? UIDisplayMode::UI_WINDOWED
                                                                                                                 : UIDisplayMode::UI_MAXIMIZED)).toInt());
    language = static_cast<Language>(settings.value(SER_LANGUAGE,
                                                    static_cast<int>(Language::LANG_AUTO)).toInt());


    // Perform default settings updates as required based on last default version
    if (defaultVer < 1) {
#ifdef Q_OS_DARWIN
        // Update window mode setting on macOS from full-screen (old default) to borderless windowed (new default)
        if (windowMode == WindowMode::WM_FULLSCREEN) {
            windowMode = WindowMode::WM_FULLSCREEN_DESKTOP;
        }
#endif
    }
    if (defaultVer < 2) {
        if (windowMode == WindowMode::WM_FULLSCREEN && WMUtils::isRunningWayland()) {
            windowMode = WindowMode::WM_FULLSCREEN_DESKTOP;
        }
    }

    // Fixup VCC value to the new settings format with codec and HDR separate
    if (videoCodecConfig == VCC_FORCE_HEVC_HDR_DEPRECATED) {
        videoCodecConfig = VCC_AUTO;
        enableHdr = true;
    }
}

bool StreamingPreferences::retranslate()
{
    static QTranslator* translator = nullptr;

#if QT_VERSION < QT_VERSION_CHECK(5, 10, 0)
    if (m_QmlEngine != nullptr) {
        // Dynamic retranslation is not supported until Qt 5.10
        return false;
    }
#endif

    QTranslator* newTranslator = new QTranslator();
    QString languageSuffix = getSuffixFromLanguage(language);

    // Remove the old translator, even if we can't load a new one.
    // Otherwise we'll be stuck with the old translated values instead
    // of defaulting to English.
    if (translator != nullptr) {
        QCoreApplication::removeTranslator(translator);
        delete translator;
        translator = nullptr;
    }

    if (newTranslator->load(QString(":/languages/qml_") + languageSuffix)) {
        qInfo() << "Successfully loaded translation for" << languageSuffix;

        translator = newTranslator;
        QCoreApplication::installTranslator(translator);
    }
    else {
        qInfo() << "No translation available for" << languageSuffix;
        delete newTranslator;
    }

    if (m_QmlEngine != nullptr) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
        // This is a dynamic retranslation from the settings page.
        // We have to kick the QML engine into reloading our text.
        m_QmlEngine->retranslate();
#else
        // Unreachable below Qt 5.10 due to the check above
        Q_ASSERT(false);
#endif
    }
    else {
        // This is a translation from a non-QML context, which means
        // it is probably app startup. There's nothing to refresh.
    }

    return true;
}

QString StreamingPreferences::getSuffixFromLanguage(StreamingPreferences::Language lang)
{
    switch (lang)
    {
    case LANG_DE:
        return "de";
    case LANG_EN:
        return "en";
    case LANG_FR:
        return "fr";
    case LANG_ZH_CN:
        return "zh_CN";
    case LANG_NB_NO:
        return "nb_NO";
    case LANG_RU:
        return "ru";
    case LANG_ES:
        return "es";
    case LANG_JA:
        return "ja";
    case LANG_VI:
        return "vi";
    case LANG_TH:
        return "th";
    case LANG_KO:
        return "ko";
    case LANG_HU:
        return "hu";
    case LANG_NL:
        return "nl";
    case LANG_SV:
        return "sv";
    case LANG_TR:
        return "tr";
    case LANG_UK:
        return "uk";
    case LANG_ZH_TW:
        return "zh_TW";
    case LANG_PT:
        return "pt";
    case LANG_PT_BR:
        return "pt_BR";
    case LANG_EL:
        return "el";
    case LANG_IT:
        return "it";
    case LANG_HI:
        return "hi";
    case LANG_PL:
        return "pl";
    case LANG_CS:
        return "cs";
    case LANG_HE:
        return "he";
    case LANG_CKB:
        return "ckb";
    case LANG_LT:
        return "lt";
    case LANG_ET:
        return "et";
    case LANG_BG:
        return "bg";
    case LANG_EO:
        return "eo";
    case LANG_TA:
        return "ta";
    case LANG_AUTO:
    default:
        return QLocale::system().name();
    }
}

void StreamingPreferences::save()
{
    QSettings settings;
    auto modeKey = [this](const char* key) { return beamModeKey(beamMode, key); };

    settings.setValue(SER_BEAMMODE, static_cast<int>(beamMode));
    settings.setValue(modeKey(SER_WIDTH), width);
    settings.setValue(modeKey(SER_HEIGHT), height);
    settings.setValue(modeKey(SER_FPS), fps);
    settings.setValue(modeKey(SER_BITRATE), bitrateKbps);
    settings.setValue(modeKey(SER_UNLOCK_BITRATE), unlockBitrate);
    settings.setValue(modeKey(SER_AUTOADJUSTBITRATE), autoAdjustBitrate);
    settings.setValue(modeKey(SER_VSYNC), enableVsync);
    settings.setValue(SER_GAMEOPTS, gameOptimizations);
    settings.setValue(modeKey(SER_HOSTAUDIO), playAudioOnHost);
    settings.setValue(SER_MULTICONT, multiController);
    settings.setValue(SER_MDNS, enableMdns);
    settings.setValue(SER_QUITAPPAFTER, quitAppAfter);
    settings.setValue(modeKey(SER_ABSMOUSEMODE), absoluteMouseMode);
    settings.setValue(SER_ABSTOUCHMODE, absoluteTouchMode);
    settings.setValue(modeKey(SER_FRAMEPACING), framePacing);
    settings.setValue(SER_CONNWARNINGS, connectionWarnings);
    settings.setValue(SER_CONFWARNINGS, configurationWarnings);
    settings.setValue(SER_RICHPRESENCE, richPresence);
    settings.setValue(SER_GAMEPADMOUSE, gamepadMouse);
    settings.setValue(SER_PACKETSIZE, packetSize);
    settings.setValue(SER_DETECTNETBLOCKING, detectNetworkBlocking);
    settings.setValue(SER_SHOWPERFOVERLAY, showPerformanceOverlay);
    settings.setValue(modeKey(SER_AUDIOCFG), static_cast<int>(audioConfig));
    settings.setValue(modeKey(SER_HDR), enableHdr);
    settings.setValue(modeKey(SER_YUV444), enableYUV444);
    settings.setValue(modeKey(SER_VIDEOCFG), static_cast<int>(videoCodecConfig));
    settings.setValue(SER_VIDEODEC, static_cast<int>(videoDecoderSelection));
    settings.setValue(SER_RENDERER, static_cast<int>(rendererSelection));
    settings.setValue(modeKey(SER_WINDOWMODE), static_cast<int>(windowMode));
    settings.setValue(SER_UIDISPLAYMODE, static_cast<int>(uiDisplayMode));
    settings.setValue(SER_LANGUAGE, static_cast<int>(language));
    settings.setValue(SER_DEFAULTVER, CURRENT_DEFAULT_VER);
    settings.setValue(SER_SWAPMOUSEBUTTONS, swapMouseButtons);
    settings.setValue(SER_MUTEONFOCUSLOSS, muteOnFocusLoss);
    settings.setValue(SER_BACKGROUNDGAMEPAD, backgroundGamepad);
    settings.setValue(SER_REVERSESCROLL, reverseScrollDirection);
    settings.setValue(SER_SWAPFACEBUTTONS, swapFaceButtons);
    settings.setValue(modeKey(SER_CAPTURESYSKEYS), captureSysKeysMode);
    settings.setValue(SER_KEEPAWAKE, keepAwake);
    settings.setValue(SER_BEAMVIEWONLY, beamViewOnly);
    settings.setValue(SER_BEAMOVERLAYBUTTON, beamOverlayButton);
    settings.setValue(SER_BEAMOVERLAYSIZE, beamOverlaySize);
    settings.setValue(SER_BEAMOVERLAYMARGIN, beamOverlayMargin);
    settings.setValue(SER_BEAMOVERLAYMODE, qBound(0, beamOverlayMode, 1));
    settings.setValue(SER_BEAMCOMPACTPOSITION, qBound(0, beamCompactPosition, 1));
    settings.setValue(SER_BEAMCOMPACTAUTOHIDE, beamCompactAutoHide);
    settings.setValue(SER_BEAMCOMPACTPINNED, beamCompactPinned);
    settings.setValue(SER_BEAMCOMPACTOPACITY, qBound(40, beamCompactOpacity, 100));
    settings.setValue(SER_BEAMDRAWINGCOLOR, qBound(0, beamDrawingColor, 0xffffff));
    settings.setValue(SER_BEAMDRAWINGWIDTH, qBound(1, beamDrawingWidth, 12));
    settings.setValue(SER_BEAMDRAWINGTOOL, qBound(0, beamDrawingTool, 1));
    settings.setValue(SER_BEAMDRAWINGOPACITY, qBound(20, beamDrawingOpacity, 100));
    settings.setValue(SER_BEAMDRAWINGLIFETIME, qBound(1, beamDrawingLifetime, 60));
    settings.setValue(SER_BEAMSTRETCH, beamStretch);
    settings.setValue(SER_BEAMPIP, beamPip);
    settings.setValue(SER_BEAMSTARTAUDIO, beamStartAudio);
    settings.setValue("beamSwissTheme", beamSwissTheme);
    settings.setValue("beamColorScheme", static_cast<int>(m_BeamColorScheme));
    // Preserve the effective appearance for older clients reading the same profile.
    settings.setValue("beamLightTheme", beamLightTheme);
    settings.remove("beamnetworkmode"); // Obsolete optimization profile; never used by transport.
    settings.setValue(modeKey(SER_BEAMCLIPBOARD), beamClipboard);
    settings.setValue("beamAdaptiveNetwork", beamAdaptiveNetwork);
}

int StreamingPreferences::beamOverlayCorner() const
{
    return QSettings().value(SER_BEAMOVERLAYCORNER, 0).toInt() & 3;
}

void StreamingPreferences::setBeamOverlayCorner(int corner)
{
    corner &= 3;
    QSettings settings;
    if (settings.contains(SER_BEAMOVERLAYCORNER) && settings.value(SER_BEAMOVERLAYCORNER).toInt() == corner) return;
    settings.setValue(SER_BEAMOVERLAYCORNER, corner);
    emit beamOverlayCornerChanged();
}

QRect StreamingPreferences::beamOverlayPreview(int width, int height) const
{
    // The same placement as in a session (BeamOverlayDrag), outside a drag.
    BeamOverlayDrag drag;
    drag.corner = static_cast<BeamOverlayDrag::Corner>(beamOverlayCorner());
    drag.marginPercent = beamOverlayMargin;
    const int size = BeamOverlayDrag::launcherSize(1.0f, width, height, beamOverlaySize);
    drag.anchor(width, height, size);
    return QRect(drag.position.x, drag.position.y, size, size);
}

static double compactPosition(const char *key)
{
    bool valid = false;
    const double value = QSettings().value(key, -1).toDouble(&valid);
    return valid && qIsFinite(value) && value >= 0 && value <= 1 ? value : -1;
}

int StreamingPreferences::beamCompactCorner() const
{
    return qBound(0, QSettings().value(SER_BEAMCOMPACTCORNER, 0).toInt(), 3);
}

double StreamingPreferences::beamCompactX() const { return compactPosition(SER_BEAMCOMPACTX); }
double StreamingPreferences::beamCompactY() const { return compactPosition(SER_BEAMCOMPACTY); }

int StreamingPreferences::beamCompactPositionRevision() const
{
    return qBound(0, QSettings().value(SER_BEAMCOMPACTREVISION, 0).toInt(), 1000000000);
}

static void changeCompactPositionRevision(QSettings &settings)
{
    const int previous = qBound(0, settings.value(SER_BEAMCOMPACTREVISION, 0).toInt(), 1000000000);
    settings.setValue(SER_BEAMCOMPACTREVISION, previous == 1000000000 ? 0 : previous + 1);
}

void StreamingPreferences::setBeamCompactCorner(int corner)
{
    QSettings settings;
    settings.setValue(SER_BEAMCOMPACTCORNER, qBound(0, corner, 3));
    settings.remove(SER_BEAMCOMPACTX); settings.remove(SER_BEAMCOMPACTY);
    changeCompactPositionRevision(settings);
    emit beamCompactPositionRevisionChanged();
}

static void storeCompactPosition(QSettings &settings, const char *key, double position)
{
    if (!qIsFinite(position) || position < 0) settings.remove(key);
    else settings.setValue(key, qBound(0.0, position, 1.0));
    changeCompactPositionRevision(settings);
}

void StreamingPreferences::setBeamCompactX(double position)
{
    QSettings settings; storeCompactPosition(settings, SER_BEAMCOMPACTX, position);
    emit beamCompactPositionRevisionChanged();
}

void StreamingPreferences::setBeamCompactY(double position)
{
    QSettings settings; storeCompactPosition(settings, SER_BEAMCOMPACTY, position);
    emit beamCompactPositionRevisionChanged();
}

void StreamingPreferences::resetBeamCompactPosition()
{
    setBeamCompactCorner(0);
}

int StreamingPreferences::getDefaultBitrate(int width, int height, int fps, bool yuv444)
{
    // Don't scale bitrate linearly beyond 60 FPS. It's definitely not a linear
    // bitrate increase for frame rate once we get to values that high.
    float frameRateFactor = (fps <= 60 ? fps : (qSqrt(fps / 60.f) * 60.f)) / 30.f;

    // TODO: Collect some empirical data to see if these defaults make sense.
    // We're just using the values that the Shield used, as we have for years.
    static const struct resTable {
        int pixels;
        int factor;
    } resTable[] {
        { 640 * 360, 1 },
        { 854 * 480, 2 },
        { 1280 * 720, 5 },
        { 1920 * 1080, 10 },
        { 2560 * 1440, 20 },
        { 3840 * 2160, 40 },
        { -1, -1 },
    };

    // Calculate the resolution factor by linear interpolation of the resolution table
    float resolutionFactor;
    int pixels = width * height;
    for (int i = 0;; i++) {
        if (pixels == resTable[i].pixels) {
            // We can bail immediately for exact matches
            resolutionFactor = resTable[i].factor;
            break;
        }
        else if (pixels < resTable[i].pixels) {
            if (i == 0) {
                // Never go below the lowest resolution entry
                resolutionFactor = resTable[i].factor;
            }
            else {
                // Interpolate between the entry greater than the chosen resolution (i) and the entry less than the chosen resolution (i-1)
                resolutionFactor = ((float)(pixels - resTable[i-1].pixels) / (resTable[i].pixels - resTable[i-1].pixels)) * (resTable[i].factor - resTable[i-1].factor) + resTable[i-1].factor;
            }
            break;
        }
        else if (resTable[i].pixels == -1) {
            // Never go above the highest resolution entry
            resolutionFactor = resTable[i-1].factor;
            break;
        }
    }

    if (yuv444) {
        // This is rough estimation based on the fact that 4:4:4 doubles the amount of raw YUV data compared to 4:2:0
        resolutionFactor *= 2;
    }

    return qRound(resolutionFactor * frameRateFactor) * 1000;
}
