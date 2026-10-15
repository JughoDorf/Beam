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
#include <QFile>
#include <QTest>
#include "gui/beamcomputerfilter.h"
#include <cstdio>
#include <cstdlib>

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
    app.setFont(QFont("Segoe UI", 10));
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
    require(!prefs->beamPip, "BeamPiP defaults off in a fresh profile");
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
            Material.theme: Material.Dark; Material.accent: "#3B82F6"; color: "#0F1115"
            Item { id: stackView }
            Beam.SettingsView { id: page; objectName: "settingsPage"; anchors.fill: parent }
        })").arg(QUrl::fromLocalFile(QString::fromLocal8Bit(argv[1])).toString()).toUtf8();
    engine.loadData(source);
    require(!engine.rootObjects().isEmpty(), "production settings page loads");
    auto window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    auto page = window->findChild<QObject*>("settingsPage");
    auto scroll = window->findChild<QQuickItem*>("sectionScroll");
    auto loader = window->findChild<QQuickItem*>("sectionLoader");
    require(page && scroll && loader, "adaptive settings shell exists");
    unchanged(prefs, original);
    for (auto size : {QSize(900,600), QSize(640,480), QSize(480,360)}) {
        window->resize(size);
        QTest::qWait(200);
        require(page->property("narrowLayout").toBool() == (size.width() < 800), "navigation adapts to width");
        for (int section = 0; section < 6; ++section) {
            require(QMetaObject::invokeMethod(page, "selectSection", Q_ARG(QVariant, section)), "category can be selected");
            QTest::qWait(100);
            auto content = qvariant_cast<QQuickItem*>(loader->property("item"));
            require(content && content->height() > 0, "selected category has content");
            checkHorizontalBounds(content, scroll);
            unchanged(prefs, original);
            auto children = content->childItems();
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
    auto slider = window->findChild<QObject*>("slider");
    require(slider, "bitrate slider exists");
    slider->setProperty("value", 42000);
    require(prefs->bitrateKbps == 37000, "programmatic slider initialization does not write preference");
    require(QMetaObject::invokeMethod(slider, "moved"), "user slider event available");
    require(prefs->bitrateKbps == 42000 && !prefs->autoAdjustBitrate, "user bitrate change applies");
    prefs->save(); prefs->reload();
    require(prefs->fps == 120 && prefs->bitrateKbps == 42000 && prefs->enableHdr && prefs->framePacing, "video settings persist");
    QMetaObject::invokeMethod(page, "selectSection", Q_ARG(QVariant, 4)); QTest::qWait(150);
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
    delete window;
    prefs->setBeamMode(StreamingPreferences::BM_WORK);
    prefs->width = 1366; prefs->height = 768; prefs->fps = 75; prefs->bitrateKbps = 23000;
    const auto workProfile = snapshot(prefs);
    engine.loadData(source); QTest::qWait(150);
    require(!engine.rootObjects().isEmpty(), "settings reload in Work profile");
    window = qobject_cast<QQuickWindow*>(engine.rootObjects().last());
    page = window->findChild<QObject*>("settingsPage");
    for (int section = 0; section < 6; ++section) {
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
            Material.theme: Material.Dark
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
    search->forceActiveFocus();
    search->setProperty("text","482 913 557");
    QTest::keyClick(window,Qt::Key_Return);
    search->setProperty("text","");
    auto summary=window->findChild<QQuickItem*>("beamStreamParameters");
    require(summary && window->findChild<QQuickItem*>("beamModesDivider"),"presets and mode divider exist");
    click(window,summary);
    QObject* presetMenu=nullptr;
    QQuickItem* preset=nullptr;
    for (auto object: window->findChildren<QObject*>())
        if (QByteArray(object->metaObject()->className()).contains("Menu") && object->property("count").toInt()==8) presetMenu=object;
    require(presetMenu,"six presets, separator and full settings are in the actual popup");
    // Repeater delegates belong to its model context; use the popup's public item API.
    for (int index=0;index<6;++index) {
        QQuickItem* item=nullptr;
        require(QMetaObject::invokeMethod(presetMenu,"itemAt",Q_RETURN_ARG(QQuickItem*,item),Q_ARG(int,index)),"popup item API exists");
        require(item && item->property("text").toString().contains("FPS"),"each preset is a real menu item");
        if(index==0) preset=item;
    }
    require(QMetaObject::invokeMethod(preset,"triggered"),"preset action exists");
    require(prefs->width==1280 && prefs->height==720 && prefs->fps==60,"preset updates next-connection resolution and FPS");
    const auto chosenBitrate=prefs->bitrateKbps+1234; prefs->bitrateKbps=chosenBitrate;
    QMetaObject::invokeMethod(preset,"triggered");
    require(prefs->bitrateKbps==chosenBitrate,"reselecting current preset preserves explicit bitrate");
    QMetaObject::invokeMethod(presetMenu,"close");
    click(window,pipSwitch);
    require(!prefs->beamPip,"preconnection BeamPiP can be disabled");
    prefs->reload(); require(!prefs->beamPip,"preconnection BeamPiP change is saved");
    click(window,audioSwitch);
    require(!prefs->beamStartAudio,"preconnection sound can be disabled");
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
            Material.theme:Material.Dark; color:beamStyle.background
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
                function wakeComputer(row) { window.lastAction=row }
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
                id:pcGrid;objectName:"cardGrid";anchors.fill:parent;clip:true
                topMargin:16;leftMargin:16;cellWidth:width-32;cellHeight:132
                property string searchText:""
                function search(text) { searchText=text }
                function quickLaunch(row,appId,name) { window.lastAction=row }
                function openDisplays(row,name) { window.lastAction=row }
                function openConnectDialog(address) {}
                model:BeamComputerFilter { sourceModel:fixture;query:pcGrid.searchText }
                %2
            }
            %3
        })").arg(cards.mid(buttonBegin,buttonEnd-buttonBegin),cards.mid(cardBegin,cardEnd-cardBegin),headerSource).toUtf8();
    engine.loadData(cardScene,QUrl::fromLocalFile(QString::fromLocal8Bit(argv[1])+"/cards_test.qml"));
    QTest::qWait(150);window=qobject_cast<QQuickWindow*>(engine.rootObjects().last());
    auto grid=window->findChild<QQuickItem*>("cardGrid");require(grid,"real card grid loads");
    for (int width:{640,760,900,1040,1280}) {
        window->resize(width,720);QTest::qWait(150);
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
    QTest::keyClick(window,Qt::Key_Escape);
    grid->setProperty("searchText","");

    // Render the production empty-list form, including its new scroll viewport.
    QFile pcFile(QString::fromLocal8Bit(argv[1])+"/PcView.qml");
    require(pcFile.open(QIODevice::ReadOnly),"production PC page source exists");
    const auto pcSource=QString::fromUtf8(pcFile.readAll()).replace("\r\n","\n");
    const int emptyBegin=pcSource.indexOf("    Flickable {\n        id: emptyViewport");
    const int emptyEnd=pcSource.indexOf("\n    Label {\n        anchors.centerIn: parent",emptyBegin);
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
            Material.theme:Material.Dark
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
