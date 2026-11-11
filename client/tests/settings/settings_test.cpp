#include "settings/streamingpreferences.h"
#include "backend/autoupdatechecker.h"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QQuickItem>
#include <QQuickStyle>
#include <QSettings>
#include <QTemporaryDir>
#include <QFontDatabase>
#include <QTranslator>
#include <QMetaProperty>
#include <QStyleHints>
#include <QSignalSpy>
#include <QQmlComponent>
#include <QFile>
#include <QTest>
#include "gui/beamcomputerfilter.h"
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace WMUtils { bool isRunningWayland() { return false; } bool isGpuSlow() { return false; } }

// No network, real EasyTier process, display changes, or installed user settings.
class Services : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool hasDesktopEnvironment READ yes CONSTANT)
    Q_PROPERTY(bool rendererAlwaysFullScreen READ no CONSTANT)
    Q_PROPERTY(bool supportsHdr READ no CONSTANT)
    Q_PROPERTY(bool isDarwin READ no CONSTANT)
    Q_PROPERTY(bool hasDiscordIntegration READ yes CONSTANT)
    Q_PROPERTY(bool usesMaterial3Theme READ yes CONSTANT)
    Q_PROPERTY(QSize maximumResolution READ maximumResolution CONSTANT)
    Q_PROPERTY(QString versionString READ versionString CONSTANT)
    Q_PROPERTY(QVariantMap state READ state CONSTANT)
    Q_PROPERTY(QObject* discovery READ discovery CONSTANT)
    Q_PROPERTY(bool busy READ no CONSTANT)
    Q_PROPERTY(bool refreshing READ refreshing NOTIFY refreshChanged)
public:
    QObject* discovery() { return this; }
    bool refreshing() const { return m_Refreshing; }
    int refreshCalls = 0;
    Q_INVOKABLE bool refreshComputers() { if(m_Refreshing)return false; ++refreshCalls; m_Refreshing=true;emit refreshChanged();return true; }
    Q_INVOKABLE void cancelRefresh() { m_Refreshing=false;emit refreshChanged(); }
    bool yes() const { return true; }
    QString versionString() const { return "test"; }
    bool no() const { return false; }
    QSize maximumResolution() const { return QSize(7680, 4320); }
    QVariantMap state() const {
        const QVariantList nodes {
            QVariantMap {{"uri", "tcp://easytier.weiai.org.cn:11010"}, {"reachable", true}, {"latency_ms", 82}},
            QVariantMap {{"uri", "tcp://backup.example:11010"}, {"reachable", false}, {"latency_ms", 0}},
            QVariantMap {{"uri", "udp://us01.225284.xyz:11010"}, {"reachable", true}, {"latency_ms", 0}}
        };
        return {{"installed", false}, {"configured", false}, {"running", false}, {"busy", false},
                {"node_check", QVariantMap {{"checking", false}, {"nodes", nodes}, {"recommended", "tcp://easytier.weiai.org.cn:11010"}}}};
    }
    Q_INVOKABLE void refreshDisplays() {}
    Q_INVOKABLE QRect getNativeResolution(int index) { return index == 0 ? QRect(0,0,1920,1080) : QRect(); }
    Q_INVOKABLE QRect getSafeAreaResolution(int index) { return getNativeResolution(index); }
    Q_INVOKABLE double getRefreshRate(int index) { return index == 0 ? 240 : 0; }
    Q_INVOKABLE int getConnectedGamepads() { return 0; }
    Q_INVOKABLE void setUiNavMode(bool) {}
    Q_INVOKABLE void startPolling() {}
    Q_INVOKABLE void stopPollingAsync() {}
    Q_INVOKABLE void addNewHostManually(const QString&) {}
    Q_INVOKABLE void importInvitation(const QString&) {}
    Q_INVOKABLE void start() {}
    Q_INVOKABLE void stop() {}
    Q_INVOKABLE void checkNodes() {}
    Q_INVOKABLE QString idForAddress(const QString&) { return {}; }
    Q_INVOKABLE QString addressForId(const QString&) { return {}; }
signals:
    void refreshChanged();
private:
    bool m_Refreshing = false;
};

static void require(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
static QVariantMap snapshot(StreamingPreferences* prefs) {
    QVariantMap result;
    for (int i = QObject::staticMetaObject.propertyCount(); i < prefs->metaObject()->propertyCount(); ++i) {
        auto property = prefs->metaObject()->property(i);
        result[property.name()] = property.read(prefs);
    }
    return result;
}
static void unchanged(StreamingPreferences* prefs, const QVariantMap& before) {
    auto after = snapshot(prefs);
    for (auto it = before.begin(); it != before.end(); ++it) {
        if (after[it.key()] != it.value()) {
            std::fprintf(stderr, "Preference changed while browsing: %s\n", qPrintable(it.key()));
            require(false, "browsing settings preserves every preference");
        }
    }
}
static int itemCount(QQuickItem* item) {
    int count = 1;
    for (auto child : item->childItems()) count += itemCount(child);
    return count;
}
// Repeater delegates are visual children only, so QObject::findChild does not see them.
static QQuickItem* visualChild(QQuickItem* item, const QString& name)
{
    if (item->objectName() == name) return item;
    for (auto child : item->childItems())
        if (auto found = visualChild(child, name)) return found;
    return nullptr;
}

static void checkHorizontalBounds(QQuickItem* item, QQuickItem* viewport) {
    const QByteArray kind = item->metaObject()->className();
    if (item->isVisible() && (kind.contains("CheckBox") || kind.contains("ComboBox") || kind.contains("Slider"))) {
        const auto point = item->mapToItem(viewport, QPointF());
        if (point.x() < -1 || point.x() + item->width() > viewport->width() + 1) {
            std::fprintf(stderr, "Overflow: %s x=%.1f width=%.1f viewport=%.1f\n",
                         qPrintable(item->objectName()), point.x(), item->width(), viewport->width());
            require(false, "controls stay inside the page horizontally");
        }
    }
    for (auto child : item->childItems()) checkHorizontalBounds(child, viewport);
}
static void click(QQuickWindow* window, QQuickItem* control) {
    require(control && control->isEnabled(), "clickable control exists");
    const auto position = control->mapToScene(QPointF(20, control->height()/2));
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, position.toPoint());
    QTest::qWait(100);
}
static void choose(QQuickWindow* window, QQuickItem* combo, int index) {
    click(window, combo);
    auto popup=combo->property("popup").value<QObject*>();
    require(popup && QTest::qWaitFor([&]{return popup->property("opened").toBool();},2000),"choice popup finishes opening before keyboard input");
    QTest::keyClick(window, Qt::Key_Home);
    QTest::qWait(50);
    for (int i=0; i<index; ++i) QTest::keyClick(window, Qt::Key_Down);
    QTest::keyClick(window, Qt::Key_Return);
    require(QTest::qWaitFor([&]{return !popup->property("visible").toBool();},2000),"choice popup finishes closing before the next action");
    QTest::qWait(50);
}

static void nativeSchemeNotification(Qt::ColorScheme scheme) {
    // Exercise the production native-notification connection without changing
    // Windows settings or QStyleHints' platform scheme/override.
    require(QMetaObject::invokeMethod(QGuiApplication::styleHints(), "colorSchemeChanged",
            Qt::DirectConnection, Q_ARG(Qt::ColorScheme, scheme)), "native scheme notification is available");
}

static void checkAppearancePreferences(StreamingPreferences* prefs, QQmlEngine& engine, const QString& guiPath) {
    using P = StreamingPreferences;
    require(!prefs->beamSwissTheme && prefs->getBeamColorScheme() == P::BCS_SYSTEM,
            "fresh clients default to Beam and the system color scheme");
    require(prefs->beamLightTheme != prefs->isBeamSystemDarkTheme(), "fresh effective color matches the system");
    QSettings settings;
    require(!settings.contains("beamSwissTheme") && !settings.contains("beamColorScheme") && !settings.contains("beamLightTheme"),
            "loading fresh appearance does not write preferences");
    const auto platformScheme = QGuiApplication::styleHints()->colorScheme();
    const bool platformSystemDark = prefs->isBeamSystemDarkTheme();
    auto removeAppearance = [&] {
        for (const char* key : {"beamSwissTheme", "beamLightTheme", "beamColorScheme"}) settings.remove(key);
    };
    for (bool swiss : {false, true}) {
        for (bool light : {false, true}) {
            removeAppearance();
            settings.setValue("beamSwissTheme", swiss);
            settings.setValue("beamLightTheme", light);
            prefs->reload();
            require(prefs->beamSwissTheme == swiss && prefs->beamLightTheme == light &&
                    prefs->getBeamColorScheme() == (light ? P::BCS_LIGHT : P::BCS_DARK),
                    "all stored classic/Swiss light/dark choices migrate unchanged");
            nativeSchemeNotification(light ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
            require(prefs->beamLightTheme == light, "migrated manual color ignores system changes");
            prefs->save(); prefs->reload();
            require(prefs->beamSwissTheme == swiss && prefs->beamLightTheme == light &&
                    settings.value("beamColorScheme").toInt() == static_cast<int>(light ? P::BCS_LIGHT : P::BCS_DARK),
                    "migrated appearance persists with the new scheme key");
        }
        removeAppearance();
        settings.setValue("beamSwissTheme", swiss);
        prefs->reload();
        require(prefs->beamSwissTheme == swiss && prefs->beamLightTheme == swiss &&
                prefs->getBeamColorScheme() == (swiss ? P::BCS_LIGHT : P::BCS_DARK),
                "style-only legacy profiles retain classic dark or the original light Swiss preview");
    }
    removeAppearance();
    settings.setValue("beamLightTheme", false);
    prefs->reload();
    require(!prefs->beamSwissTheme && !prefs->beamLightTheme && prefs->getBeamColorScheme() == P::BCS_DARK,
            "a stored legacy color is preserved even when no style key exists");
    settings.setValue("beamColorScheme", 99);
    prefs->reload();
    require(prefs->getBeamColorScheme() == P::BCS_DARK, "invalid stored schemes fall back to the legacy choice");

    // Opaque host/account state and both profiles must survive appearance edits.
    const QVariantMap preservedSettings {
        {"hosts/test/paired", true}, {"accounts/test/identity", QByteArray("account-fixture")},
        {"sessions/test/state", QByteArray("session-fixture")},
        {"modework/width", 1600}, {"modework/height", 900}, {"modework/fps", 75}, {"modework/bitrate", 17000},
        {"modefull/width", 2560}, {"modefull/height", 1440}, {"modefull/fps", 144}, {"modefull/bitrate", 45000}
    };
    for (auto it = preservedSettings.begin(); it != preservedSettings.end(); ++it) settings.setValue(it.key(), it.value());
    prefs->reload();
    const auto before = snapshot(prefs);
    QQmlComponent styleComponent(&engine);
    styleComponent.setData(QString("import QtQuick 2.15\nimport \"%1\" as Beam\nBeam.BeamStyle {}")
            .arg(QUrl::fromLocalFile(guiPath).toString()).toUtf8(), QUrl());
    const auto style = std::unique_ptr<QObject>(styleComponent.create());
    if (!style) std::fprintf(stderr, "%s\n", qPrintable(styleComponent.errorString()));
    require(style != nullptr, "production palette fixture loads");
    QSignalSpy effectiveChanges(prefs, &P::beamLightThemeChanged);
    for (bool swiss : {false, true}) {
        prefs->setProperty("beamSwissTheme", swiss);
        for (auto scheme : {P::BCS_SYSTEM, P::BCS_LIGHT, P::BCS_DARK}) {
            prefs->setBeamColorScheme(scheme);
            for (bool systemDark : {false, true, false}) {
                nativeSchemeNotification(systemDark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
                const bool light = scheme == P::BCS_LIGHT || (scheme == P::BCS_SYSTEM && !systemDark);
                require(prefs->beamLightTheme == light && prefs->isBeamSystemDarkTheme() == systemDark &&
                        prefs->getBeamColorScheme() == scheme, "system changes update only automatic colors");
                require(style->property("dark").toBool() != light && style->property("swiss").toBool() == swiss,
                        "native changes reach the production QML style immediately");
                require(style->property("background").value<QColor>() == QColor(swiss
                        ? (light ? "#F5F3EE" : "#151C19") : (light ? "#F2F5FA" : "#111823")),
                        "classic and Swiss use their correct manual and automatic palettes");
                const int changes = effectiveChanges.count();
                nativeSchemeNotification(systemDark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
                require(effectiveChanges.count() == changes, "duplicate native notifications cause no palette update");
            }
            prefs->save();
            prefs->setBeamColorScheme(scheme == P::BCS_DARK ? P::BCS_LIGHT : P::BCS_DARK);
            prefs->setProperty("beamSwissTheme", !swiss);
            prefs->reload();
            require(prefs->getBeamColorScheme() == scheme && prefs->beamSwissTheme == swiss,
                    "system and manual schemes persist independently of style");
            if (scheme == P::BCS_SYSTEM) {
                require(settings.value("beamColorScheme").toInt() == P::BCS_SYSTEM,
                        "saving automatic mode retains System despite the legacy effective bool");
            }
            for (auto it = preservedSettings.begin(); it != preservedSettings.end(); ++it)
                require(settings.value(it.key()) == it.value(), "appearance preserves hosts, accounts, sessions and both stream profiles");
            const auto after = snapshot(prefs);
            for (auto it = before.begin(); it != before.end(); ++it) {
                if (it.key() != "beamSwissTheme" && it.key() != "beamLightTheme" &&
                    it.key() != "beamColorScheme" && it.key() != "beamSystemDarkTheme")
                    require(after[it.key()] == it.value(), "appearance changes preserve all stream preferences");
            }
        }
    }
    nativeSchemeNotification(Qt::ColorScheme::Dark);
    prefs->setBeamLightTheme(true);
    require(prefs->getBeamColorScheme() == P::BCS_LIGHT && prefs->beamLightTheme,
            "legacy light property setter selects manual light");
    prefs->setBeamLightTheme(false);
    require(prefs->getBeamColorScheme() == P::BCS_DARK && !prefs->beamLightTheme,
            "legacy light property setter selects manual dark");
    prefs->setBeamColorScheme(static_cast<P::BeamColorScheme>(99));
    require(prefs->getBeamColorScheme() == P::BCS_DARK, "invalid runtime schemes are ignored");
    nativeSchemeNotification(platformScheme);
    require(prefs->isBeamSystemDarkTheme() == platformSystemDark, "fixture restores the observed native scheme");
    // Only this test's isolated temporary INI is cleared before the layout tests.
    settings.clear();
    prefs->reload();
    require(!prefs->beamSwissTheme && prefs->getBeamColorScheme() == P::BCS_SYSTEM,
            "clearing the isolated fixture restores fresh-install defaults");
    std::printf("PASS appearance defaults, legacy migration, native events, palettes and persistence\n");
}

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    require(argc >= 2, "pass production app/gui directory");
    QTemporaryDir temp;
    require(temp.isValid(), "isolated temporary preferences");
    QCoreApplication::setOrganizationName("BeamSettingsTest");
    QCoreApplication::setApplicationName("AdaptiveSettings");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    for (auto scope : {QSettings::UserScope, QSettings::SystemScope})
        QSettings::setPath(QSettings::IniFormat, scope, temp.path());
    require(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0, "offscreen test font");
    const int fontId=QFontDatabase::addApplicationFont(":/res/fonts/Onest-Variable.ttf");
    require(fontId>=0 && QFontDatabase::applicationFontFamilies(fontId).contains("Onest"),"bundled interface font loads");
    QFont uiFont("Onest");uiFont.setPixelSize(13);uiFont.setHintingPreference(QFont::PreferVerticalHinting);app.setFont(uiFont);
    QQuickStyle::setStyle("Material");
    QTranslator translator;
    if (argc > 2 && translator.load(QString::fromLocal8Bit(argv[2]))) app.installTranslator(&translator);
    Services services;
    AutoUpdateChecker updates;
    qmlRegisterSingletonInstance("AutoUpdateChecker", 1, 0, "AutoUpdateChecker", &updates);
    for (const char* module : {"SystemProperties", "ComputerManager", "SdlGamepadKeyNavigation", "BeamEasyTier"})
        qmlRegisterSingletonInstance(module, 1, 0, module, &services);
    qmlRegisterType<BeamComputerFilter>("ComputerModel",1,0,"BeamComputerFilter");
    QQmlApplicationEngine engine;
    auto prefs = StreamingPreferences::get(&engine);
    qmlRegisterSingletonInstance("StreamingPreferences", 1, 0, "StreamingPreferences", prefs);
    checkAppearancePreferences(prefs, engine, QString::fromLocal8Bit(argv[1]));
    if (app.arguments().contains("--appearance-only")) return 0;
    prefs->setProperty("beamSwissTheme",app.arguments().contains("--swiss"));
    prefs->setProperty("beamLightTheme",app.arguments().contains("--light"));
    prefs->save();prefs->reload();
    require(prefs->beamSwissTheme==app.arguments().contains("--swiss") && prefs->beamLightTheme==app.arguments().contains("--light"),"style and scheme persist independently");
    require(!prefs->beamPip, "BeamPiP defaults off in a fresh profile");
    require(prefs->beamAdaptiveNetwork, "network adaptation defaults on in a fresh profile");
    prefs->setBeamMode(StreamingPreferences::BM_FULL);
    prefs->fps = 120; prefs->width = 1920; prefs->height = 1080;
    prefs->bitrateKbps = 37000; prefs->autoAdjustBitrate = true;
    prefs->enableHdr = true; prefs->enableVsync = false; prefs->framePacing = true;
    prefs->videoCodecConfig = StreamingPreferences::VCC_FORCE_AV1;
    prefs->captureSysKeysMode = StreamingPreferences::CSK_ALWAYS;
    prefs->save();
    const auto original = snapshot(prefs);
    int qmlErrors = 0;
    QObject::connect(&engine, &QQmlEngine::warnings, [&](const QList<QQmlError>& warnings) {
        for (const auto& error : warnings) { ++qmlErrors; std::fprintf(stderr, "QML: %s\n", qPrintable(error.toString())); }
    });
    const auto source = QString(R"(
        import QtQuick 2.15
        import QtQuick.Controls 2.5
        import QtQuick.Controls.Material 2.5
        import "%1" as Beam
        ApplicationWindow {
            id: window; width: 900; height: 600; visible: true
            property bool clearOnBack: false
            property bool pollingActive: false
            Beam.BeamStyle { id: appearance }
            font.family: appearance.fontFamily
            Material.theme: appearance.dark ? Material.Dark : Material.Light
            Material.accent: appearance.accent; Material.foreground: appearance.text; color: appearance.background
            Item { id: stackView }
            Beam.SettingsView { id: page; objectName: "settingsPage"; anchors.fill: parent }
        })").arg(QUrl::fromLocalFile(QString::fromLocal8Bit(argv[1])).toString()).toUtf8();
    engine.loadData(source);
    require(!engine.rootObjects().isEmpty(), "production settings page loads");
    auto window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto page = window->findChild<QObject*>("settingsPage");
    // Sections come from the production page (video, sound, control, session, overlay, network, application).
    const int sectionCount = page ? page->property("sections").toList().size() : 0;
    require(sectionCount == 7, "settings have seven sections");
    auto scroll = window->findChild<QQuickItem*>("sectionScroll");
    auto loader = window->findChild<QQuickItem*>("sectionLoader");
    require(page && scroll && loader, "adaptive settings shell exists");
    require(window->findChild<QQuickItem*>("settingsProfileBadge"),"active stream profile is visible in settings");
    unchanged(prefs, original);
    for (auto size : {QSize(900,600), QSize(640,480), QSize(480,360)}) {
        window->resize(size);
        QTest::qWait(200);
        require(page->property("narrowLayout").toBool() == (size.width() < 800), "navigation adapts to width");
        for (int section = 0; section < sectionCount; ++section) {
            require(QMetaObject::invokeMethod(page, "selectSection", Q_ARG(QVariant, section)), "category can be selected");
            QTest::qWait(100);
            auto content = qvariant_cast<QQuickItem*>(loader->property("item"));
            require(content && content->height() > 0, "selected category has content");
            checkHorizontalBounds(content, scroll);
            unchanged(prefs, original);
            if (section==0) {
                auto resolution=window->findChild<QQuickItem*>("resolutionComboBox");
                auto fps=window->findChild<QQuickItem*>("fpsComboBox");
                require(resolution && fps && resolution->height()<=38 && fps->height()<=38,"quality selectors use compact consistent heights");
                require(resolution->property("displayText").toString()=="1920 × 1080","settings display the actual pixel dimensions");
                auto resPos=resolution->mapToItem(content,QPointF());
                auto fpsPos=fps->mapToItem(content,QPointF());
                if(size.width()==480) require(fpsPos.y()>resPos.y()+resolution->height(),"quality selectors stack in the smallest window");
                else require(qAbs(fpsPos.y()-resPos.y())<1 && fpsPos.x()>=resPos.x()+resolution->width(),"quality selectors align in two columns");
                require(window->findChild<QQuickItem*>("displaySettingsGroup"),"display behavior is in a separate card");
            }
            // Hidden groups (e.g. the classic button card in panel mode) are not laid out by the Column.
            QList<QQuickItem*> children;
            for (auto child : content->childItems()) if (child->isVisible()) children.append(child);
            for (int i = 1; i < children.size(); ++i)
                require(children[i]->y() + 1 >= children[i-1]->y() + children[i-1]->height(), "setting groups do not overlap");
            require((section == 0) == (window->findChild<QObject*>("resolutionComboBox") != nullptr), "inactive sections are unloaded");
            auto image = window->grabWindow();
            require(!image.isNull(), "settings render");
            require(image.save(QString("settings-%1x%2-%3.png").arg(size.width()).arg(size.height()).arg(section)), "screenshot saved");
            std::printf("PASS layout %dx%d section %d: %d visual items\n", size.width(), size.height(), section, itemCount(content));
        }
    }
    window->resize(900,600);
    QMetaObject::invokeMethod(page, "selectSection", Q_ARG(QVariant, 6)); QTest::qWait(100);
    auto appearanceChoice=window->findChild<QQuickItem*>("beamAppearanceChoice");
    require(appearanceChoice,"appearance can be selected from application settings");
    const bool selectedAppearance=prefs->beamSwissTheme;
    choose(window,appearanceChoice,selectedAppearance?0:1);
    require(prefs->beamSwissTheme!=selectedAppearance,"appearance changes immediately from the selector");
    require(prefs->beamLightTheme==original["beamLightTheme"].toBool(),"style changes preserve the selected color scheme");
    choose(window,appearanceChoice,selectedAppearance?1:0);
    const bool selectedLight=prefs->beamLightTheme;
    click(window,window->findChild<QQuickItem*>(selectedLight?"beamDarkChoice":"beamLightChoice"));
    require(prefs->beamLightTheme!=selectedLight && prefs->beamSwissTheme==selectedAppearance,"scheme changes immediately and preserves style");
    click(window,window->findChild<QQuickItem*>(selectedLight?"beamLightChoice":"beamDarkChoice"));
    const auto selectedScheme = prefs->getBeamColorScheme();
    auto systemChoice = window->findChild<QQuickItem*>("beamSystemChoice");
    click(window,systemChoice);
    require(prefs->getBeamColorScheme() == StreamingPreferences::BCS_SYSTEM && systemChoice->property("checked").toBool(),
            "system choice selects and displays automatic mode");
    nativeSchemeNotification(Qt::ColorScheme::Dark);
    require(!prefs->beamLightTheme && systemChoice->property("checked").toBool(), "system choice stays selected through a native dark transition");
    nativeSchemeNotification(Qt::ColorScheme::Light);
    require(prefs->beamLightTheme && systemChoice->property("checked").toBool(), "system choice stays selected through a native light transition");
    prefs->save(); prefs->setBeamColorScheme(StreamingPreferences::BCS_DARK); prefs->reload();
    require(prefs->getBeamColorScheme() == StreamingPreferences::BCS_SYSTEM && systemChoice->property("checked").toBool(),
            "automatic selection persists through reload");
    nativeSchemeNotification(original["beamSystemDarkTheme"].toBool() ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
    click(window,window->findChild<QQuickItem*>(selectedScheme == StreamingPreferences::BCS_LIGHT ? "beamLightChoice" : "beamDarkChoice"));
    unchanged(prefs,original);
    QMetaObject::invokeMethod(page, "selectSection", Q_ARG(QVariant, 2)); QTest::qWait(150);
    click(window, window->findChild<QQuickItem*>("captureSysKeysCheck"));
    require(prefs->captureSysKeysMode == StreamingPreferences::CSK_OFF, "user can disable keyboard capture");
    click(window, window->findChild<QQuickItem*>("captureSysKeysCheck"));
    require(prefs->captureSysKeysMode == StreamingPreferences::CSK_ALWAYS, "user can restore keyboard capture");
    auto lastControl = window->findChild<QQuickItem*>("clipboardCheck");
    if (!lastControl) lastControl = window->findChild<QQuickItem*>("beamClipboardCheck");
    require(lastControl, "last input control exists");
    lastControl->forceActiveFocus(Qt::TabFocusReason); QTest::qWait(200);
    const auto focusedPosition = lastControl->mapToItem(scroll, QPointF());
    require(focusedPosition.y() >= -1 && focusedPosition.y() + lastControl->height() <= scroll->height() + 1, "keyboard focus scrolls the last control into view");
    QMetaObject::invokeMethod(page, "selectSection", Q_ARG(QVariant, 0)); QTest::qWait(150);
    for (const char* dialogName:{"customResolutionDialog","customFpsDialog"}) {
        auto custom=window->findChild<QObject*>(dialogName);
        require(custom && QMetaObject::invokeMethod(custom,"open"),"custom quality dialog remains accessible");
        require(QTest::qWaitFor([&]{return custom->property("opened").toBool();},2000),"custom quality dialog opens");
        QMetaObject::invokeMethod(custom,"reject");
        require(QTest::qWaitFor([&]{return !custom->property("visible").toBool();},2000),"custom dialog closes before the next click");
        unchanged(prefs,original);
    }
    auto slider = window->findChild<QObject*>("slider");
    require(slider, "bitrate slider exists");
    slider->setProperty("value", 42000);
    require(prefs->bitrateKbps == 37000, "programmatic slider initialization does not write preference");
    require(QMetaObject::invokeMethod(slider, "moved"), "user slider event available");
    require(prefs->bitrateKbps == 42000 && !prefs->autoAdjustBitrate, "user bitrate change applies");
    auto automatic=window->findChild<QQuickItem*>("resetBitrateButton");
    require(automatic && automatic->isVisible() && !automatic->property("checked").toBool(),"automatic bitrate remains available after a manual change");
    click(window,automatic);
    require(prefs->autoAdjustBitrate && automatic->property("checked").toBool(),"automatic bitrate can be restored explicitly");
    require(prefs->bitrateKbps==StreamingPreferences::getDefaultBitrate(prefs->width,prefs->height,prefs->fps,prefs->enableYUV444),"automatic bitrate uses the current video mode");
    slider->setProperty("value",42000);QMetaObject::invokeMethod(slider,"moved");
    require(!prefs->autoAdjustBitrate && !automatic->property("checked").toBool(),"manual bitrate clears automatic state");
    prefs->save(); prefs->reload();
    require(prefs->fps == 120 && prefs->bitrateKbps == 42000 && prefs->enableHdr && prefs->framePacing, "video settings persist");
    QMetaObject::invokeMethod(page, "selectSection", Q_ARG(QVariant, 5)); QTest::qWait(150);
    auto adaptation = window->findChild<QQuickItem*>("adaptiveNetwork");
    require(adaptation && adaptation->property("checked").toBool(), "network control reflects the stored default");
    click(window, adaptation);
    require(!prefs->beamAdaptiveNetwork, "network adaptation can be disabled");
    prefs->save(); prefs->beamAdaptiveNetwork = true; prefs->reload();
    require(!prefs->beamAdaptiveNetwork && prefs->fps == 120 && prefs->bitrateKbps == 42000,
            "network choice persists without overwriting video settings");
    click(window, adaptation);
    require(prefs->beamAdaptiveNetwork, "network adaptation can be restored");
    auto dialog = window->findChild<QObject*>("easyTierDialog");
    require(dialog && QMetaObject::invokeMethod(dialog, "open"), "EasyTier dialog remains accessible");
    QTest::qWait(150);
    require(dialog->property("visible").toBool(), "EasyTier dialog opens");
    QMetaObject::invokeMethod(dialog, "close");
    QMetaObject::invokeMethod(page, "selectSection", Q_ARG(QVariant, 3)); QTest::qWait(150);
    click(window, window->findChild<QQuickItem*>("beamPipCheck"));
    require(prefs->beamPip, "BeamPiP setting can be enabled");
    prefs->save(); prefs->beamPip = false; prefs->reload();
    require(prefs->beamPip && prefs->fps == 120 && prefs->bitrateKbps == 42000,
            "BeamPiP persists without changing primary video settings");
    // Beam button (section "Оверлей"): the preview uses the session placement; corner has its own key, size and margin persist.
    QMetaObject::invokeMethod(page, "selectSection", Q_ARG(QVariant, 4)); QTest::qWait(150);
    auto preview = window->findChild<QObject*>("beamButtonPreview");
    require(preview && prefs->beamOverlaySize == 100 && prefs->beamOverlayMargin == 100 && prefs->beamOverlayCorner() == 0,
            "Beam button settings start with defaults");
    require(preview->property("button").toRect() == QRect(59, 59, 59, 59), "preview: 1080p button 59 px, 59 px from the edges");
    prefs->setProperty("beamOverlaySize", 150); prefs->setProperty("beamOverlayMargin", 200);
    require(QMetaObject::invokeMethod(visualChild(window->contentItem(), "beamButtonCorner3"), "clicked"), "corner choice can be clicked");
    QTest::qWait(50);
    require(QSettings().value("beamoverlay/corner").toInt() == 3, "corner is stored where the session reads it");
    require(preview->property("button").toRect() == QRect(1920 - 89 - 178, 1080 - 89 - 178, 89, 89), "preview follows size, margin and corner");
    prefs->save(); prefs->beamOverlaySize = 100; prefs->beamOverlayMargin = 100; prefs->reload();
    require(prefs->beamOverlaySize == 150 && prefs->beamOverlayMargin == 200 && prefs->beamOverlayCorner() == 3, "Beam button settings persist");
    QSettings().setValue("beamoverlay/corner", 1);  // moved by a drag in a session
    prefs->save();
    require(prefs->beamOverlayCorner() == 1, "saving settings keeps the corner chosen in a session");
    require(QMetaObject::invokeMethod(window->findChild<QObject*>("beamButtonReset"), "clicked"), "reset can be clicked");
    require(prefs->beamOverlaySize == 100 && prefs->beamOverlayMargin == 100 && prefs->beamOverlayCorner() == 1, "reset restores size and margin only");
    prefs->beamCompactPosition = 1; prefs->save(); prefs->beamCompactPosition = 0; prefs->reload();
    require(prefs->beamCompactPosition == 1, "compact panel position (bottom) persists");
    prefs->beamCompactPosition = 0;
    // Panel settings are independent of classic launcher settings and use the production geometry.
    prefs->setProperty("beamOverlayMode", 1); QTest::qWait(100);
    auto compactGroup = visualChild(window->contentItem(), "beamCompactGroup");
    auto compactPanel = visualChild(window->contentItem(), "beamCompactPreviewPanel");
    require(compactGroup && compactGroup->isVisible() && compactPanel, "compact panel settings show in compact mode");
    require(visualChild(window->contentItem(), "beamCompactAutoSizeCheck") && visualChild(window->contentItem(), "beamCompactReset"),
            "panel has automatic sizing and reset controls");
    require(!visualChild(window->contentItem(), "overlayButtonCheck")->isVisible(), "classic visibility checkbox does not disable the compact panel");
    auto compactPreview = compactPanel->parentItem();
    const auto centred = [&]() { return qAbs(compactPanel->x() * 2 + compactPanel->width() - compactPreview->width()) <= 1; };
    require(centred() && compactPanel->y() < compactPreview->height() / 2, "compact preview: top centre");
    prefs->setProperty("beamCompactPosition", 1); QTest::qWait(50);
    require(centred() && compactPanel->y() > compactPreview->height() / 2, "compact preview: bottom centre");
    for (const QSize size : {QSize(900,600), QSize(640,480), QSize(480,360)}) {
        window->resize(size); QTest::qWait(100);
        auto content = qvariant_cast<QQuickItem*>(loader->property("item"));
        checkHorizontalBounds(content, scroll);
        QList<QQuickItem*> groups;
        for (auto child : content->childItems()) if (child->isVisible()) groups.append(child);
        for (int i = 1; i < groups.size(); ++i)
            require(groups[i]->y()+1 >= groups[i-1]->y()+groups[i-1]->height(), "panel settings groups stay separate at every window size");
        require(window->grabWindow().save(QString("compact-settings-%1.png").arg(size.width())), "compact settings screenshot saved");
    }
    const auto compactAutoHeight = compactPanel->height();
    prefs->setProperty("beamCompactAutoSize", false);
    prefs->setProperty("beamCompactSize", 200);
    prefs->setProperty("beamCompactMargin", 80);
    prefs->setProperty("beamCompactPosition", 5); QTest::qWait(50);
    require(compactPanel->height() > compactAutoHeight, "manual panel size changes its production preview");
    require(compactPanel->x() + compactPanel->width()/2 > compactPreview->width()/2 &&
            compactPanel->y() + compactPanel->height()/2 > compactPreview->height()/2,
            "bottom-right position uses the right corner");
    prefs->save(); prefs->beamCompactPosition = 0; prefs->beamCompactAutoSize = true; prefs->beamCompactSize = 100; prefs->beamCompactMargin = 30;
    prefs->reload();
    require(prefs->beamCompactPosition == 5 && !prefs->beamCompactAutoSize && prefs->beamCompactSize == 200 && prefs->beamCompactMargin == 80,
            "all panel geometry preferences survive reload");
    require(prefs->beamOverlaySize == 100 && prefs->beamOverlayMargin == 100, "panel settings leave classic geometry intact");
    require(QMetaObject::invokeMethod(window->findChild<QObject*>("beamCompactReset"), "clicked"), "panel defaults can be restored");
    QTest::qWait(50);
    require(prefs->beamCompactPosition == 0 && prefs->beamCompactAutoSize && prefs->beamCompactSize == 100 &&
            prefs->beamCompactMargin == 30 && prefs->beamCompactOpacity == 90, "reset restores panel geometry and opacity");
    prefs->setProperty("beamCompactPosition", 0); prefs->setProperty("beamOverlayMode", 0); QTest::qWait(50);
    prefs->setBeamOverlayCorner(0);
    delete window;
    prefs->setBeamMode(StreamingPreferences::BM_WORK);
    prefs->width = 1366; prefs->height = 768; prefs->fps = 75; prefs->bitrateKbps = 23000;
    const auto workProfile = snapshot(prefs);
    engine.loadData(source); QTest::qWait(150);
    require(!engine.rootObjects().isEmpty(), "settings reload in Work profile");
    window = qobject_cast<QQuickWindow*>(engine.rootObjects().last());
    page = window->findChild<QObject*>("settingsPage");
    for (int section = 0; section < sectionCount; ++section) {
        QMetaObject::invokeMethod(page, "selectSection", Q_ARG(QVariant, section)); QTest::qWait(50);
        unchanged(prefs, workProfile);
    }
    prefs->save();
    delete window;
    prefs->setBeamMode(StreamingPreferences::BM_FULL);
    require(prefs->fps == 120 && prefs->bitrateKbps == 42000, "Full profile remains separate from Work");
    prefs->setBeamMode(StreamingPreferences::BM_WORK);
    require(prefs->fps == 75 && prefs->bitrateKbps == 23000, "Work profile persists separately");
    require(prefs->beamPip, "BeamPiP remains available across stream profiles");
    // Load the actual production header with harmless page stubs; no discovery or connections.
    QFile mainFile(QString::fromLocal8Bit(argv[1]) + "/main.qml");
    require(mainFile.open(QIODevice::ReadOnly), "production toolbar source exists");
    const auto mainSource = QString::fromUtf8(mainFile.readAll());
    const auto begin = mainSource.indexOf("    header: ToolBar {");
    const auto end = mainSource.indexOf("\n    ErrorMessageDialog {", begin);
    require(begin >= 0 && end > begin, "production header boundaries exist");
    auto headerSource = mainSource.mid(begin, end-begin);
    // Substitute only navigation predicates; the controls/layout/bindings remain production code.
    headerSource.replace("stackView.currentItem instanceof PcView", "true");
    headerSource.replace("stackView.currentItem instanceof AppView", "false");
    headerSource.replace("stackView.currentItem instanceof SettingsView", "false");
    const auto toolbarSource = QString(R"(
        import QtQuick 2.15
        import QtQuick.Controls 2.5
        import QtQuick.Controls.Material 2.5
        import QtQuick.Layouts 1.3
        import StreamingPreferences 1.0
        import AutoUpdateChecker 1.0
        import SystemProperties 1.0
        import ComputerManager 1.0
        import QtQuick.Window 2.15
        ApplicationWindow {
            width: 900; height: 600; visible: true
            Material.theme: beamStyle.dark ? Material.Dark : Material.Light
            Material.accent: beamStyle.accent; Material.foreground: beamStyle.text; color: beamStyle.background
            font.family: beamStyle.fontFamily
            component PcView: Item { objectName: "Серверы"; property string searchText: ""; property string added: ""; function search(text) { searchText=text } function openConnectDialog(address) { added=address || "" } }
            component AppView: Item {}
            component SettingsView: Item {}
            BeamStyle { id: beamStyle }
            Label { id: tooltipTextLayoutHelper; visible: false }
            Item { id: stackView; property int depth: 1; property Item currentItem: PcView {} }
            function goBack() {}
            function navigateTo(url, view) {}
            %1
        })").arg(headerSource).toUtf8();
    engine.loadData(toolbarSource, QUrl::fromLocalFile(QString::fromLocal8Bit(argv[1]) + "/toolbar_test.qml"));
    QTest::qWait(150);
    window = qobject_cast<QQuickWindow*>(engine.rootObjects().last());
    auto flow = window->findChild<QQuickItem*>("beamModesFlow");
    auto pipSwitch = window->findChild<QQuickItem*>("beamPipSwitch");
    require(flow && pipSwitch, "production preconnection BeamPiP switch loads");
    auto audioSwitch = window->findChild<QQuickItem*>("beamStartAudioSwitch");
    require(audioSwitch && prefs->beamStartAudio, "preconnection sound defaults to enabled");
    require(flow->isVisible() && flow->height() > 0, "preconnection controls are displayed");
    for (const int width : {640, 760, 900, 1040, 1280}) {
        window->resize(width,600); QTest::qWait(150);
        QList<QRectF> occupied;
        for (auto control : flow->childItems()) {
            if (!control->isVisible()) continue;
            const QRectF box(control->position(), control->size());
            require(box.left() >= 0 && box.right() <= flow->width()+1 && box.bottom() <= flow->height()+1,
                    "toolbar controls stay inside adaptive flow");
            for (const auto& other : occupied)
                require(!box.intersects(other), "preconnection controls do not overlap");
            occupied.append(box);
        }
        require(window->grabWindow().save(QString("toolbar-%1.png").arg(width)), "toolbar screenshot saved");
        std::printf("PASS production toolbar %d: BeamPiP visible, bounded and no overlap\n",width);
    }
    auto search=window->findChild<QQuickItem*>("beamServerSearch");
    require(search,"search field exists");
    require(search->width()<=340,"search stays compact on a wide window");
    auto hint=search->findChild<QQuickItem*>("beamSearchHint");
    require(hint && hint->isVisible(),"empty search has an inline hint");
    const auto hintPosition=hint->position();
    search->forceActiveFocus();
    QTest::qWait(150);
    require(hint->isVisible() && hint->position()==hintPosition && hint->y()>=0,
            "search hint does not float above the field on focus");
    search->setProperty("text","482 913 557");
    require(!hint->isVisible(),"search hint hides while typing");
    QTest::keyClick(window,Qt::Key_Return);
    search->setProperty("text","");
    auto summary=window->findChild<QQuickItem*>("beamStreamParameters");
    require(summary && window->findChild<QQuickItem*>("beamModesDivider"),"parameters and mode divider exist");
    prefs->setProperty("width",1600); prefs->setProperty("height",900); prefs->setProperty("fps",117); prefs->save();
    click(window,summary);
    auto panel=summary->findChild<QObject*>("beamParametersPopup");
    auto resolution=summary->findChild<QQuickItem*>("beamResolutionChoice");
    auto fps=summary->findChild<QQuickItem*>("beamFpsChoice");
    require(panel && resolution && fps && panel->property("visible").toBool(),"separate quality selectors open");
    require(resolution->property("displayText").toString()=="1600 × 900" && fps->property("displayText").toString()=="117 FPS",
            "custom resolution and FPS remain visible without changing them");
    require(resolution->y()<fps->y(),"resolution is above FPS");
    choose(window,resolution,0);
    require(prefs->width==1280 && prefs->height==720 && prefs->fps==117,"resolution choice preserves FPS");
    choose(window,fps,4);
    require(prefs->width==1280 && prefs->height==720 && prefs->fps==117,"reselecting a custom rate is supported");
    choose(window,fps,1);
    require(prefs->width==1280 && prefs->height==720 && prefs->fps==60,"FPS choice preserves resolution");
    auto bitrate=summary->findChild<QQuickItem*>("beamSelectedBitrate");
    require(bitrate && bitrate->property("text").toString().contains("Авто"),"quality panel shows automatic bitrate");
    const auto chosenBitrate=prefs->bitrateKbps+1234; prefs->setProperty("bitrateKbps",chosenBitrate);
    choose(window,resolution,0); choose(window,fps,1);
    require(prefs->bitrateKbps==chosenBitrate,"reselecting current values preserves explicit bitrate");
    prefs->setProperty("autoAdjustBitrate",false);
    choose(window,fps,4);
    require(prefs->fps==120 && prefs->bitrateKbps==chosenBitrate,"manual bitrate survives a changed FPS");
    require(bitrate->property("text").toString().contains("Вручную"),"quality panel labels manual bitrate");
    for (int width:{640,760,900,1040,1280}) {
        QMetaObject::invokeMethod(panel,"close");
        window->resize(width,480); QTest::qWait(100); click(window,summary);
        require(QTest::qWaitFor([&]{ return panel->property("opened").toBool(); },2000),"quality panel finishes opening");
        auto panelItem=panel->property("contentItem").value<QQuickItem*>();
        require(panelItem,"parameters have visible content");
        auto pos=panelItem->mapToScene(QPointF());
        require(pos.x()>=0 && pos.y()>=0 && pos.x()+panelItem->width()<=width && pos.y()+panelItem->height()<=480,
                "quality panel remains inside the minimum-height window");
        require(window->grabWindow().save(QString("parameters-%1.png").arg(width)),"quality screenshot saved");
        click(window,fps);
        auto fpsPopup=fps->property("popup").value<QObject*>();
        require(QTest::qWaitFor([&]{ return fpsPopup->property("opened").toBool(); },2000),"FPS dropdown opens");
        auto choices=fpsPopup->property("contentItem").value<QQuickItem*>();
        auto choicesPos=choices->mapToScene(QPointF());
        require(window->grabWindow().save(QString("fps-%1.png").arg(width)),"FPS dropdown screenshot saved");
        if (!fpsPopup->property("visible").toBool() || choicesPos.y()<0 || choicesPos.y()+choices->height()>480)
            std::fprintf(stderr,"FPS POPUP width %d visible %d y %.2f height %.2f\n",width,fpsPopup->property("visible").toBool(),choicesPos.y(),choices->height());
        require(fpsPopup->property("visible").toBool() && choicesPos.y()>=0 && choicesPos.y()+choices->height()<=480,
                "FPS dropdown remains inside a short window");
        QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);
    }
    QMetaObject::invokeMethod(panel,"close");
    click(window,pipSwitch);
    require(!prefs->beamPip,"preconnection BeamPiP can be disabled");
    prefs->reload(); require(!prefs->beamPip,"preconnection BeamPiP change is saved");
    click(window,audioSwitch);
    require(!prefs->beamStartAudio,"preconnection sound can be disabled");
    require(audioSwitch->hasActiveFocus() && !audioSwitch->property("visualFocus").toBool(),"mouse focus does not mimic an enabled feature");
    auto audioBackground=audioSwitch->property("background").value<QQuickItem*>();
    require(audioBackground && audioBackground->property("border").value<QObject*>()->property("color").value<QColor>()==QColor(prefs->beamSwissTheme ? (prefs->beamLightTheme ? "#D4D2C7" : "#374B3E") : (prefs->beamLightTheme ? "#D6DFEB" : "#314259")),
            "unchecked sound has a neutral border after clicking");
    auto audioIcon=audioSwitch->findChild<QQuickItem*>("beamFeatureIcon");
    require(audioIcon && audioIcon->property("source").toUrl().fileName()=="beam-sound-off.svg","disabled sound has a muted icon");
    search->forceActiveFocus();
    audioSwitch->forceActiveFocus(Qt::TabFocusReason);QTest::qWait(50);
    require(audioSwitch->property("visualFocus").toBool(),"keyboard focus remains visible on a disabled feature");
    prefs->reload(); require(!prefs->beamStartAudio,"preconnection sound choice persists");
    prefs->setBeamMode(StreamingPreferences::BM_FULL);
    require(!prefs->beamStartAudio,"sound choice remains explicit across profiles");
    click(window,audioSwitch);
    prefs->reload(); require(prefs->beamStartAudio,"preconnection sound can be enabled again");
    auto refreshButton=window->findChild<QQuickItem*>("refreshComputersButton");
    require(refreshButton,"refresh button visible on server list");
    click(window,refreshButton);
    require(services.refreshCalls==1&&services.refreshing()&&!refreshButton->isEnabled(),"refresh starts once and disables concurrent requests");
    services.cancelRefresh();QTest::qWait(50);
    require(refreshButton->isEnabled(),"refresh button returns to idle");
    QTest::keyClick(window,Qt::Key_F5);QTest::qWait(50);
    require(services.refreshCalls==2&&services.refreshing(),"F5 uses same refresh action");
    services.cancelRefresh();

    // Render the real cards and header with local fixtures; actions record their source row.
    QFile cardsFile(QString::fromLocal8Bit(argv[1])+"/PcView.qml");
    require(cardsFile.open(QFile::ReadOnly),"production cards exist");
    const auto cards=QString::fromUtf8(cardsFile.readAll()).replace("\r\n","\n");
    const int buttonBegin=cards.indexOf("    component BeamButton:");
    const int buttonEnd=cards.indexOf("\n    Component.onCompleted:",buttonBegin);
    const int cardBegin=cards.indexOf("    delegate: NavigableItemDelegate {");
    const int cardEnd=cards.indexOf("\n    ErrorMessageDialog {",cardBegin);
    const int columnsBegin=cards.indexOf("    property bool tileLayout:");
    const int columnsEnd=cards.indexOf("    function search",columnsBegin);
    const int geometryBegin=cards.indexOf("    topMargin:");
    const int geometryEnd=cards.indexOf("    boundsBehavior:",geometryBegin);
    const int marginBegin=cards.indexOf("    onLeftMarginChanged:");
    const int marginEnd=cards.indexOf('\n',marginBegin);
    require(columnsBegin>=0 && columnsEnd>columnsBegin && geometryBegin>=0 && geometryEnd>geometryBegin && marginBegin>=0,
            "computer fixture uses production columns, geometry and margin updates");
    const auto cardScene=QString(R"(
        import QtQuick 2.15
        import QtQuick.Controls 2.5
        import QtQuick.Controls.Material 2.5
        import QtQuick.Layouts 1.3
        import QtQuick.Window 2.15
        import StreamingPreferences 1.0
        import AutoUpdateChecker 1.0
        import SystemProperties 1.0
        import ComputerManager 1.0
        import ComputerModel 1.0
        import BeamEasyTier 1.0
        ApplicationWindow {
            id: window; width:1040;height:720;visible:true
            Material.theme:beamStyle.dark ? Material.Dark : Material.Light; Material.accent:beamStyle.accent; Material.foreground:beamStyle.text; color:beamStyle.background
            font.family:beamStyle.fontFamily
            property int lastAction:-1
            BeamStyle { id:beamStyle }
            Label { id:tooltipTextLayoutHelper;visible:false }
            component PcView: Item {}
            component AppView: Item {}
            component SettingsView: Item {}
            Item { id:stackView;property int depth:1;property Item currentItem:pcGrid }
            function goBack() {}
            function navigateTo(url,view) {}
            ListModel {
                id:fixture
                objectName:"computerFixture"
                function wakeComputer(row) { window.lastAction=row }
                function keepTwo() { while(count>2) remove(count-1) }
                Component.onCompleted: {
                    for (var i=0;i<4;i++) append({name:["Office","Studio","Gaming","Offline"][i],
                        address:"192.168.100."+(10+i),online:i<3,paired:i===1||i===2,statusUnknown:false,
                        beamServer:true,beamUser:i===1||i===2?"admin":"",beamPingMs:14+i*8,
                        beamPreview:"",busy:false,beamControl:true,beamScreenCount:2,beamTarget:{refresh:120},
                        beamMainApp:1,wakeable:true,serverSupported:true,details:"fixture"})
                }
            }
            property var computerModel:fixture
            %1
            GridView {
                id:pcGrid;objectName:"cardGrid";anchors.fill:parent
                %5
                %6
                %7
                property string searchText:""
                function search(text) { searchText=text }
                function quickLaunch(row,appId,name) { window.lastAction=row }
                function openDisplays(row,name) { window.lastAction=row }
                function openConnectDialog(address) {}
                model:BeamComputerFilter { sourceModel:fixture;query:pcGrid.searchText }
                %4
                %2
            }
            %3
        })").arg(cards.mid(buttonBegin,buttonEnd-buttonBegin),
                 cards.mid(cardBegin,cardEnd-cardBegin).replace("qsTr(","qsTranslate(\"PcView\", "),headerSource,
                 cards.mid(cards.indexOf("    header: Item {"),cards.indexOf("    // Beam: stream a screen")-cards.indexOf("    header: Item {")),
                 cards.mid(columnsBegin,columnsEnd-columnsBegin),cards.mid(geometryBegin,geometryEnd-geometryBegin),
                 cards.mid(marginBegin,marginEnd-marginBegin)).toUtf8();
    engine.loadData(cardScene,QUrl::fromLocalFile(QString::fromLocal8Bit(argv[1])+"/cards_test.qml"));
    QTest::qWait(150);window=qobject_cast<QQuickWindow*>(engine.rootObjects().last());
    auto grid=window->findChild<QQuickItem*>("cardGrid");require(grid,"real card grid loads");
    if(prefs->beamSwissTheme) {
        click(window,window->findChild<QQuickItem*>("beamListLayoutButton"));
        require(!grid->property("tileLayout").toBool() && grid->property("cellHeight").toInt()==144,"list button changes actual layout");
        require(window->grabWindow().save("computers-list.png"),"Swiss list screenshot saved");
        click(window,window->findChild<QQuickItem*>("beamGridLayoutButton"));
        require(grid->property("tileLayout").toBool() && grid->property("cellHeight").toInt()==260,"grid button restores actual layout");
    }
    for (int width:{640,760,840,900,1040,1280}) {
        window->resize(width,720);QTest::qWait(150);
        grid->setProperty("currentIndex",0);QTest::qWait(20);
        auto resizedCard=grid->property("currentItem").value<QQuickItem*>();
        require(resizedCard,"computer card survives layout changes");
        auto resizedAction=resizedCard->findChild<QQuickItem*>("beamCardAction");
        auto resizedPreview=resizedCard->findChild<QQuickItem*>("beamCardPreview");
        require(resizedAction && resizedPreview && resizedAction->height()<=40 &&
                resizedAction->mapToItem(resizedCard,QPointF()).y()+resizedAction->height()<=resizedCard->height(),
                "resizing never stretches the card action or moves it below its card");
        auto actionText=resizedAction->property("contentItem").value<QQuickItem*>();
        auto actionStyle=resizedAction->findChild<QObject*>("beamActionStyle");
        require(actionText && actionStyle,"primary action exposes its text and style");
        if(actionText && actionStyle) {
            const auto foreground=actionText->property("color").value<QColor>();
            const auto token=actionStyle->property("primaryText").value<QColor>();
            if(foreground!=token)std::fprintf(stderr,"ACTION COLOR: actual %s token %s\n",qPrintable(foreground.name()),qPrintable(token.name()));
            require(token==QColor(prefs->beamSwissTheme && !prefs->beamLightTheme ? "#1C2C20" : "#FFFFFF"),"primary text token matches the selected theme");
            require(foreground==token,"primary action text follows its contrast token");
        }
        if(resizedCard->property("tile").toBool())
            require(resizedPreview->y()>=60,"tile preview stays below its metadata separator after resizing");
        if(prefs->beamSwissTheme && grid->property("columns").toInt()>1) {
            QMetaObject::invokeMethod(grid,"forceLayout");
            QQuickItem* secondCard=nullptr;
            require(QMetaObject::invokeMethod(grid,"itemAtIndex",Q_RETURN_ARG(QQuickItem*,secondCard),Q_ARG(int,1)),"second grid delegate can be inspected without scrolling");
            require(secondCard,"second computer exists in grid mode");
            const auto first=QRectF(resizedCard->mapToScene(QPointF()),QSizeF(resizedCard->width(),resizedCard->height()));
            const auto second=QRectF(secondCard->mapToScene(QPointF()),QSizeF(secondCard->width(),secondCard->height()));
            const auto viewport=grid->mapToScene(QPointF());
            if(qAbs(first.top()-second.top())>=1 || second.left()<first.right()-1) {
                std::fprintf(stderr,"PAIR width=%d columns=%d first=%.1f,%.1f,%.1f,%.1f second=%.1f,%.1f,%.1f,%.1f contentY=%.1f\n",width,grid->property("columns").toInt(),first.x(),first.y(),first.width(),first.height(),second.x(),second.y(),second.width(),second.height(),grid->property("contentY").toDouble());
                window->grabWindow().save(QString("pair-failure-%1.png").arg(width));
            }
            require(qAbs(first.top()-second.top())<1 && second.left()>=first.right()-1,
                    "the first two computers share a row without overlap");
            require(first.left()>=viewport.x()-1 && second.right()<=viewport.x()+grid->width()+1,
                    "both computer columns are visible, including their margins");
            for(const char* name:{"beamGridLayoutButton","beamListLayoutButton"}) {
                auto layoutButton=grid->findChild<QQuickItem*>(name);
                require(layoutButton,"layout selector exists");
                const auto point=layoutButton->mapToScene(QPointF());
                require(point.x()>=0 && point.x()+layoutButton->width()<=width+1,"layout selectors stay inside the window");
            }
        }
        grid->setProperty("currentIndex",-1);
        require(window->grabWindow().save(QString("computers-%1.png").arg(width)),"cards screenshot saved");
    }
    grid->setProperty("searchText","Studio");QTest::qWait(100);
    auto card=grid->property("currentItem").value<QQuickItem*>();
    if (!card) { grid->setProperty("currentIndex",0);QTest::qWait(50);card=grid->property("currentItem").value<QQuickItem*>(); }
    require(card && card->property("pcIndex").toInt()==1,"filtered visible row points to original computer");
    auto lazyMenu=card->findChild<QObject*>("beamCardContext");
    require(lazyMenu && !lazyMenu->property("active").toBool(),"context menu is not constructed during list rendering");
    click(window,card->findChild<QQuickItem*>("beamCardAction"));
    require(window->property("lastAction").toInt()==1,"filtered connect opens the selected source computer");
    click(window,card->findChild<QQuickItem*>("beamCardMore"));
    require(lazyMenu->property("active").toBool(),"context menu loads on explicit request");
    auto context=card->findChild<QObject*>("beamComputerMenu");
    require(context && context->property("visible").toBool(),"computer menu opens");
    for (int width:{640,900,1280}) {
        QMetaObject::invokeMethod(context,"close");
        require(QTest::qWaitFor([&]{return !context->property("visible").toBool();},2000),"computer menu closes before resizing");
        window->resize(width,480);QTest::qWait(100);
        auto more=card->findChild<QQuickItem*>("beamCardMore");
        click(window,more);
        require(context->property("visible").toBool(),"computer menu reopens after resizing");
        require(context->property("width").toDouble()<=248,"computer menu measures its captions without excess blank width");
        auto menuContent=context->property("contentItem").value<QQuickItem*>();
        auto pos=menuContent->mapToScene(QPointF());
        auto buttonPos=more->mapToScene(QPointF());
        require(pos.x()>=0 && pos.x()<buttonPos.x() && pos.x()+menuContent->width()<=width &&
                qAbs(pos.x()+menuContent->width()-buttonPos.x()-more->width())<12,
                "three-dot menu stays beside its own button, including grid cards");
        require(pos.y()>=0 && pos.y()+menuContent->height()<=480,"computer menu fits minimum-height window");
        require(!QRectF(pos,QSizeF(menuContent->width(),menuContent->height())).intersects(QRectF(buttonPos,QSizeF(more->width(),more->height()))),
                "computer menu opens above or below its trigger without covering it");
        require(window->grabWindow().save(QString("context-%1.png").arg(width)),"anchored context menu screenshot saved");
    }
    QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);
    grid->setProperty("searchText","");
    grid->setProperty("currentIndex",3);QTest::qWait(100);
    auto offlineCard=grid->property("currentItem").value<QQuickItem*>();
    grid->setProperty("currentIndex",-1);
    QTest::mouseMove(window,QPoint(4,4));
    QTest::qWait(150);
    require(offlineCard && offlineCard->property("offline").toBool() && offlineCard->opacity()<0.9,
            "offline computers have a translucent card");
    auto sleepIcon=offlineCard->findChild<QQuickItem*>("beamCardStatusIcon");
    require(sleepIcon && sleepIcon->isVisible() && sleepIcon->property("source").toUrl().fileName()=="beam-sleep.svg",
            "offline computers have the sleeping monitor icon");
    window->resize(1040,720);QTest::qWait(150);
    QMetaObject::invokeMethod(grid,"positionViewAtBeginning");QTest::qWait(100);
    click(window,offlineCard->findChild<QQuickItem*>("beamCardMore"));
    auto offlineMenu=offlineCard->findChild<QObject*>("beamComputerMenu");
    require(offlineMenu && offlineMenu->property("visible").toBool() && offlineMenu->property("width").toDouble()<=248,"offline computer actions use the compact menu");
    require(window->grabWindow().save("offline-menu.png"),"offline computer menu screenshot saved");
    QTest::keyClick(window,Qt::Key_Escape);QTest::qWait(100);
    require(window->grabWindow().save("interface-preview.png"),"final interface screenshot saved");
    if(prefs->beamSwissTheme) {
        auto fixture=window->findChild<QObject*>("computerFixture");
        require(fixture && QMetaObject::invokeMethod(fixture,"keepTwo"),"two-computer fixture is available");
        require(QTest::qWaitFor([&]{return grid->property("count").toInt()==2;},2000),"grid updates to exactly two computers");
        for(int width:{900,1280}) {
            window->resize(width,600);QTest::qWait(150);
            QMetaObject::invokeMethod(grid,"positionViewAtBeginning");
            grid->setProperty("currentIndex",0);QTest::qWait(20);
            auto first=grid->property("currentItem").value<QQuickItem*>();require(first,"first computer exists");
            auto firstRect=QRectF(first->mapToScene(QPointF()),QSizeF(first->width(),first->height()));
            QMetaObject::invokeMethod(grid,"forceLayout");
            QQuickItem* second=nullptr;
            require(QMetaObject::invokeMethod(grid,"itemAtIndex",Q_RETURN_ARG(QQuickItem*,second),Q_ARG(int,1)) && second,"second computer exists");
            auto secondRect=QRectF(second->mapToScene(QPointF()),QSizeF(second->width(),second->height()));
            require(qAbs(firstRect.top()-secondRect.top())<1 && secondRect.left()>=firstRect.right()-1 && firstRect.left()>=0 && secondRect.right()<=width+1,
                    "exactly two computers fit side by side in the real production geometry");
            grid->setProperty("currentIndex",-1);QTest::mouseMove(window,QPoint(4,4));QTest::qWait(100);
            require(window->grabWindow().save(QString("two-computers-%1.png").arg(width)),"two-computer screenshot saved");
        }
    }

    // Render the production empty-list form, including its new scroll viewport.
    QFile pcFile(QString::fromLocal8Bit(argv[1])+"/PcView.qml");
    require(pcFile.open(QIODevice::ReadOnly),"production PC page source exists");
    const auto pcSource=QString::fromUtf8(pcFile.readAll()).replace("\r\n","\n");
    const int emptyBegin=pcSource.indexOf("    Flickable {\n        id: emptyViewport");
    const int emptyEnd=pcSource.indexOf("\n    BeamLabel {\n        anchors.centerIn: parent",emptyBegin);
    require(emptyBegin>=0&&emptyEnd>emptyBegin,"production empty viewport boundaries exist");
    const auto emptySource=QString(R"(
        import QtQuick 2.15
        import QtQuick.Controls 2.5
        import QtQuick.Controls.Material 2.5
        import QtQuick.Layouts 1.3
        import StreamingPreferences 1.0
        import ComputerManager 1.0
        import QtQuick.Window 2.15
        ApplicationWindow {
            width:640;height:480;visible:true
            Material.theme:beamStyle.dark ? Material.Dark : Material.Light; Material.accent:beamStyle.accent; Material.foreground:beamStyle.text; color:beamStyle.background
            font.family:beamStyle.fontFamily
            BeamStyle { id:beamStyle }
            Item { id:pcGrid;property int count:0;property string searchText:"" }
            function connectTo(address,user,password) {}
            %1
        })").arg(pcSource.mid(emptyBegin,emptyEnd-emptyBegin)).toUtf8();
    engine.loadData(emptySource,QUrl::fromLocalFile(QString::fromLocal8Bit(argv[1])+"/empty_test.qml"));
    QTest::qWait(150);window=qobject_cast<QQuickWindow*>(engine.rootObjects().last());
    for(auto size:{QSize(640,480),QSize(480,300),QSize(900,600)}) {
        window->resize(size);QTest::qWait(100);
        checkHorizontalBounds(window->contentItem(),window->contentItem());
        if(size.height()==300) {
            QQuickItem* password=nullptr;
            for(auto item:window->findChildren<QQuickItem*>())
                if(item->property("echoMode").toInt()==2&&item->metaObject()->indexOfProperty("echoMode")>=0) password=item;
            require(password,"password input exists");password->forceActiveFocus(Qt::TabFocusReason);QTest::qWait(50);
            const auto position=password->mapToScene(QPointF());
            require(position.y()>=0&&position.y()+password->height()<=window->height(),"focus scrolls password into view");
        }
        require(window->grabWindow().save(QString("empty-%1x%2.png").arg(size.width()).arg(size.height())),"empty form screenshot saved");
    }
    require(qmlErrors == 0, "no QML errors");
    std::puts("PASS preferences, user actions, persistence, lazy loading and EasyTier access");
}
#include "settings_test.moc"
