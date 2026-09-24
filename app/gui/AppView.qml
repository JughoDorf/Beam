import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Controls.Material 2.2
import QtQuick.Layouts 1.2

import AppModel 1.0
import ComputerManager 1.0
import SdlGamepadKeyNavigation 1.0
import StreamingPreferences 1.0

// Beam: the host's screens. Each card draws where the screens sit on the
// host's desktop with this one highlighted, its number, model and mode.
CenteredGridView {
    property int computerIndex
    property AppModel appModel : createModel()
    property bool activated
    property bool showHiddenGames
    property bool showGames

    // Positions of all the host's screens, for the layout on each card
    property var displayLayout: []

    id: appGrid
    focus: true
    activeFocusOnTab: true
    topMargin: 24
    bottomMargin: 8
    cellWidth: 300; cellHeight: 262;

    BeamStyle { id: beamStyle }

    function computerLost()
    {
        // Go back to the PC view on PC loss
        stackView.pop()
    }

    function refreshLayout()
    {
        var layout = appModel.beamLayout()

        // Servers before Beam 1.2 send no positions: put the screens in a row
        var placed = false
        for (var i = 0; i < layout.length; i++) {
            if (layout[i].x !== 0 || layout[i].y !== 0) {
                placed = true
            }
        }
        if (!placed && layout.length > 1) {
            var x = 0
            layout.sort(function(a, b) { return a.number - b.number })
            for (var j = 0; j < layout.length; j++) {
                layout[j].x = x
                x += layout[j].width
            }
        }

        displayLayout = layout
    }

    Component.onCompleted: {
        // Don't show any highlighted item until interacting with them.
        // We do this here instead of onActivated to avoid losing the user's
        // selection when backing out of a different page of the app.
        currentIndex = -1
        refreshLayout()
    }

    Connections {
        target: appModel
        function onModelReset() { refreshLayout() }
        function onRowsInserted() { refreshLayout() }
        function onRowsRemoved() { refreshLayout() }
        function onDataChanged() { refreshLayout() }
    }

    StackView.onActivated: {
        appModel.computerLost.connect(computerLost)
        activated = true

        // Highlight the first item if a gamepad is connected
        if (currentIndex === -1 && SdlGamepadKeyNavigation.getConnectedGamepads() > 0) {
            currentIndex = 0
        }

        if (!showGames && !showHiddenGames) {
            // Check if there's a direct launch app
            var directLaunchAppIndex = model.getDirectLaunchAppIndex();
            if (directLaunchAppIndex >= 0) {
                // Start the direct launch app if nothing else is running
                currentIndex = directLaunchAppIndex
                currentItem.launchOrResumeSelectedApp(false)

                // Set showGames so we will not loop when the stream ends
                showGames = true
            }
        }
    }

    StackView.onDeactivating: {
        appModel.computerLost.disconnect(computerLost)
        activated = false
    }

    function createModel()
    {
        var model = Qt.createQmlObject('import AppModel 1.0; AppModel {}', parent, '')
        model.initialize(ComputerManager, computerIndex, showHiddenGames)
        return model
    }

    // Beam: start streaming a screen. "All screens" comes as a wide picture that
    // scrolls sideways; the host creates the virtual screen at the size and
    // refresh rate chosen in its settings, and it is streamed at exactly that.
    function launchApp(index, viewOnly)
    {
        var info = appModel.beamAppInfo(index)
        var session = appModel.createSessionForApp(index)
        if (viewOnly) {
            // Beam: watch this display without sending any input
            session.setBeamViewOnly(true)
        }
        if (info.all) {
            session.setBeamPanorama(info.width, info.height)
        }
        else if (info.virtual) {
            session.setBeamStreamSize(StreamingPreferences.beamVirtualWidth, StreamingPreferences.beamVirtualHeight)
            session.setBeamFrameRate(StreamingPreferences.beamVirtualFps)
        }

        var title = info.all ? qsTr("Все экраны")
                  : info.virtual ? qsTr("Виртуальный экран")
                  : info.number > 0 ? qsTr("Экран %1").arg(info.number)
                  : info.name

        var component = Qt.createComponent("StreamSegue.qml")
        var segue = component.createObject(stackView, {
                                               "appName": title,
                                               "session": session,
                                               "relaunchFn": relaunchApp
                                           })
        stackView.push(segue)
    }

    // Beam: the stream ended to continue on another screen (a different stream size)
    function relaunchApp(appId, viewOnly)
    {
        var index = appModel.indexOfApp(appId)
        if (index >= 0) {
            launchApp(index, viewOnly)
        }
    }

    // Beam: "720p", "1080p", "4K" for the virtual screen's card
    function virtualModeName(height)
    {
        return height >= 2160 ? "4K" : height + "p"
    }

    model: appModel

    delegate: NavigableItemDelegate {
        id: card
        width: 284; height: 246
        grid: appGrid
        padding: 0

        property alias appContextMenu: appContextMenuLoader.item
        property bool emphasized: hovered || highlighted

        // The layout Repeater below has its own "model"; keep this card's values at hand
        property bool cardAll: model.beamAll
        property bool cardVirtual: model.beamVirtual
        property int cardAppId: model.appid

        // Dim the app if it's hidden
        opacity: model.hidden ? 0.4 : 1.0

        background: Rectangle {
            radius: beamStyle.radius
            color: card.emphasized ? beamStyle.surfaceHover : beamStyle.surface
            border.width: 1
            border.color: card.emphasized ? beamStyle.accent : beamStyle.border
        }

        contentItem: Item {
            // Where the screens sit on the host's desktop
            Rectangle {
                id: mapArea
                x: 12; y: 12
                width: parent.width - 24
                height: 132
                radius: 8
                color: "#12151B"

                // The virtual screen is not part of the desktop yet: a screen outline
                Rectangle {
                    visible: card.cardVirtual
                    anchors.centerIn: parent
                    width: 150; height: 84
                    radius: 6
                    color: beamStyle.accentSoft
                    border.width: 2
                    border.color: beamStyle.accent

                    Column {
                        anchors.centerIn: parent

                        Label {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: appGrid.virtualModeName(StreamingPreferences.beamVirtualHeight)
                            color: beamStyle.accentText
                            font.pixelSize: 26
                            font.bold: true
                        }

                        Label {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: StreamingPreferences.beamVirtualFps + qsTr(" Гц")
                            color: beamStyle.accentText
                            font.pixelSize: 13
                        }
                    }
                }

                // Resolution and refresh rate of the virtual screen
                ToolButton {
                    id: virtualSettingsButton
                    visible: card.cardVirtual
                    anchors.top: parent.top
                    anchors.right: parent.right
                    anchors.margins: 2
                    icon.source: "qrc:/res/settings.svg"
                    icon.color: beamStyle.textSecondary
                    icon.width: 20
                    icon.height: 20

                    onClicked: virtualDialog.open()

                    ToolTip.text: qsTr("Разрешение и частота виртуального экрана")
                    ToolTip.delay: 500
                    ToolTip.timeout: 3000
                    ToolTip.visible: hovered
                }

                Item {
                    id: map
                    visible: !card.cardVirtual
                    anchors.fill: parent
                    anchors.margins: 14

                    property var layout: appGrid.displayLayout
                    property real minX: bounds().minX
                    property real minY: bounds().minY
                    property real spanX: Math.max(1, bounds().maxX - minX)
                    property real spanY: Math.max(1, bounds().maxY - minY)
                    property real ratio: Math.min(width / spanX, height / spanY)
                    property real offsetX: (width - spanX * ratio) / 2
                    property real offsetY: (height - spanY * ratio) / 2

                    function bounds() {
                        var b = { minX: 0, minY: 0, maxX: 1, maxY: 1 }
                        for (var i = 0; i < layout.length; i++) {
                            var d = layout[i]
                            if (i === 0 || d.x < b.minX) b.minX = d.x
                            if (i === 0 || d.y < b.minY) b.minY = d.y
                            if (i === 0 || d.x + d.width > b.maxX) b.maxX = d.x + d.width
                            if (i === 0 || d.y + d.height > b.maxY) b.maxY = d.y + d.height
                        }
                        return b
                    }

                    Repeater {
                        model: map.layout

                        Rectangle {
                            property bool selected: card.cardAll || modelData.appid === card.cardAppId

                            x: map.offsetX + (modelData.x - map.minX) * map.ratio + 2
                            y: map.offsetY + (modelData.y - map.minY) * map.ratio + 2
                            width: Math.max(4, modelData.width * map.ratio - 4)
                            height: Math.max(4, modelData.height * map.ratio - 4)
                            radius: 4
                            color: selected ? beamStyle.accent : beamStyle.monitor
                            border.width: 1
                            border.color: selected ? beamStyle.accentHover : beamStyle.monitorBorder

                            Label {
                                anchors.centerIn: parent
                                text: modelData.number > 0 ? modelData.number : ""
                                color: parent.selected ? "white" : beamStyle.textSecondary
                                font.pixelSize: Math.max(10, Math.min(parent.height * 0.42, 26))
                                font.bold: true
                            }
                        }
                    }

                    // No positions from the server: a single plain screen
                    Rectangle {
                        visible: map.layout.length === 0
                        anchors.centerIn: parent
                        width: Math.min(parent.width, parent.height * 16 / 9)
                        height: width * 9 / 16
                        radius: 4
                        color: beamStyle.accent
                    }
                }
            }

            Column {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: mapArea.bottom
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                anchors.topMargin: 12
                spacing: 3

                Row {
                    spacing: 8
                    width: parent.width

                    Label {
                        id: titleLabel
                        text: model.beamAll ? qsTr("Все экраны")
                                            : model.beamVirtual ? qsTr("Виртуальный экран")
                                            : (model.beamNumber > 0 ? qsTr("Экран %1").arg(model.beamNumber) : model.name)
                        color: beamStyle.text
                        font.pixelSize: 18
                        font.bold: true
                        elide: Text.ElideRight
                        width: Math.min(implicitWidth, parent.width - (primaryBadge.visible ? primaryBadge.width + 8 : 0))
                    }

                    Rectangle {
                        id: primaryBadge
                        visible: model.beamPrimary
                        anchors.verticalCenter: titleLabel.verticalCenter
                        height: 20
                        width: badgeLabel.implicitWidth + 14
                        radius: 10
                        color: beamStyle.accentSoft

                        Label {
                            id: badgeLabel
                            anchors.centerIn: parent
                            text: qsTr("основной")
                            color: beamStyle.accentText
                            font.pixelSize: 11
                        }
                    }
                }

                Label {
                    width: parent.width
                    text: model.beamAll ? qsTr("Мониторов: %1 · листается полосой внизу").arg(appGrid.displayLayout.length)
                                        : model.beamVirtual ? qsTr("Для игр: основной на время сеанса")
                                        : (model.beamModel !== "" ? model.beamModel : qsTr("Монитор"))
                    color: beamStyle.textSecondary
                    font.pixelSize: 13
                    elide: Text.ElideRight
                }

                Label {
                    width: parent.width
                    visible: model.beamWidth > 0
                    text: model.beamVirtual ? StreamingPreferences.beamVirtualWidth + " × " + StreamingPreferences.beamVirtualHeight + "  ·  " + StreamingPreferences.beamVirtualFps + qsTr(" Гц")
                                            : model.beamWidth + " × " + model.beamHeight + (model.beamRefresh > 0 && !model.beamAll ? "  ·  " + model.beamRefresh + qsTr(" Гц") : "")
                    color: beamStyle.textSecondary
                    font.pixelSize: 13
                    elide: Text.ElideRight
                }
            }
        }

        ToolTip.text: model.name
        ToolTip.delay: 1000
        ToolTip.timeout: 5000
        ToolTip.visible: hovered && model.beamNumber === 0 && !model.beamAll && !model.beamVirtual

        function launchOrResumeSelectedApp(quitExistingApp, viewOnly)
        {
            var runningId = appModel.getRunningAppId()
            if (runningId !== 0 && runningId !== model.appid) {
                if (quitExistingApp) {
                    quitAppDialog.appName = appModel.getRunningAppName()
                    quitAppDialog.segueToStream = true
                    quitAppDialog.nextAppName = model.name
                    quitAppDialog.nextAppIndex = index
                    quitAppDialog.open()
                }

                return
            }

            appGrid.launchApp(index, viewOnly)
        }

        onClicked: {
            launchOrResumeSelectedApp(true)
        }

        onPressAndHold: {
            // popup() ensures the menu appears under the mouse cursor
            if (appContextMenu.popup) {
                appContextMenu.popup()
            }
            else {
                // Qt 5.9 doesn't have popup()
                appContextMenu.open()
            }
        }

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.RightButton;
            onClicked: {
                parent.pressAndHold()
            }
        }

        Keys.onMenuPressed: {
            // This will be keyboard/gamepad driven so use open() instead of popup()
            appContextMenu.open()
        }

        Loader {
            id: appContextMenuLoader
            asynchronous: true
            sourceComponent: NavigableMenu {
                id: appContextMenu
                initiator: appContextMenuLoader.parent
                NavigableMenuItem {
                    text: qsTr("Подключиться")
                    onTriggered: launchOrResumeSelectedApp(true)
                }
                NavigableMenuItem {
                    text: qsTr("Только просмотр")
                    onTriggered: launchOrResumeSelectedApp(true, true)
                }
                NavigableMenuItem {
                    visible: card.cardVirtual
                    height: visible ? implicitHeight : 0
                    text: qsTr("Разрешение и частота…")
                    onTriggered: virtualDialog.open()
                }
                NavigableMenuItem {
                    checkable: true
                    checked: model.directLaunch
                    text: qsTr("Подключаться сразу")
                    onTriggered: appModel.setAppDirectLaunch(model.index, !model.directLaunch)
                    enabled: !model.hidden

                    ToolTip.text: qsTr("Сразу показывать этот экран при выборе компьютера, без списка экранов.")
                    ToolTip.delay: 1000
                    ToolTip.timeout: 3000
                    ToolTip.visible: hovered
                }
                NavigableMenuItem {
                    checkable: true
                    checked: model.hidden
                    text: qsTr("Скрыть экран")
                    onTriggered: appModel.setAppHidden(model.index, !model.hidden)
                    enabled: model.hidden || !model.directLaunch

                    ToolTip.text: qsTr("Убрать экран из списка. Скрытые экраны видны через меню компьютера: %1.").arg(qsTr("View All Apps"))
                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                }
            }
        }
    }

    Label {
        anchors.centerIn: parent
        width: Math.min(parent.width - 40, 520)
        visible: appGrid.count === 0
        text: qsTr("Нет доступных экранов: администратор не выдал доступ или экраны скрыты")
        color: beamStyle.textSecondary
        font.pixelSize: 18
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
    }

    // Beam: the host creates the virtual screen at this size and refresh rate,
    // makes it the primary display for the session and removes it afterwards
    NavigableDialog {
        id: virtualDialog
        title: qsTr("Виртуальный экран")
        standardButtons: Dialog.Save | Dialog.Cancel

        function selectIndex(combo, match)
        {
            for (var i = 0; i < combo.model.count; i++) {
                if (match(combo.model.get(i))) {
                    return i
                }
            }
            return -1
        }

        onOpened: {
            var w = StreamingPreferences.beamVirtualWidth
            var h = StreamingPreferences.beamVirtualHeight
            var fps = StreamingPreferences.beamVirtualFps
            var r = selectIndex(virtualResolution, function(m) { return m.w === w && m.h === h })
            virtualResolution.currentIndex = r >= 0 ? r : 0
            var f = selectIndex(virtualRate, function(m) { return m.fps === fps })
            virtualRate.currentIndex = f >= 0 ? f : 1
            virtualResolution.forceActiveFocus()
        }

        onAccepted: {
            var mode = virtualResolution.model.get(virtualResolution.currentIndex)
            StreamingPreferences.beamVirtualWidth = mode.w
            StreamingPreferences.beamVirtualHeight = mode.h
            StreamingPreferences.beamVirtualFps = virtualRate.model.get(virtualRate.currentIndex).fps
            StreamingPreferences.save()
        }

        ColumnLayout {
            spacing: 8

            Label {
                text: qsTr("Разрешение")
                font.bold: true
            }

            ComboBox {
                id: virtualResolution
                Layout.fillWidth: true
                Layout.minimumWidth: 320
                textRole: "text"
                model: ListModel {
                    ListElement { text: "1280 × 720 (720p)"; w: 1280; h: 720 }
                    ListElement { text: "1280 × 800 (16:10)"; w: 1280; h: 800 }
                    ListElement { text: "1600 × 900 (900p)"; w: 1600; h: 900 }
                    ListElement { text: "1920 × 1080 (1080p)"; w: 1920; h: 1080 }
                    ListElement { text: "1920 × 1200 (16:10)"; w: 1920; h: 1200 }
                    ListElement { text: "2560 × 1440 (1440p)"; w: 2560; h: 1440 }
                    ListElement { text: "2560 × 1600 (16:10)"; w: 2560; h: 1600 }
                    ListElement { text: "3840 × 2160 (4K)"; w: 3840; h: 2160 }
                }
            }

            Label {
                text: qsTr("Частота обновления")
                font.bold: true
            }

            ComboBox {
                id: virtualRate
                Layout.fillWidth: true
                textRole: "text"
                model: ListModel {
                    ListElement { text: "30 Гц"; fps: 30 }
                    ListElement { text: "60 Гц"; fps: 60 }
                    ListElement { text: "75 Гц"; fps: 75 }
                    ListElement { text: "90 Гц"; fps: 90 }
                    ListElement { text: "120 Гц"; fps: 120 }
                    ListElement { text: "144 Гц"; fps: 144 }
                    ListElement { text: "165 Гц"; fps: 165 }
                    ListElement { text: "240 Гц"; fps: 240 }
                }
            }

            Label {
                Layout.fillWidth: true
                Layout.maximumWidth: 420
                text: qsTr("Экран создаётся на удалённом компьютере на время сеанса и становится основным, а потом прежние настройки мониторов возвращаются. Трансляция идёт с этой частотой кадров; выше частоты вашего монитора плавнее не станет.")
                wrapMode: Text.Wrap
                color: beamStyle.textSecondary
                font.pixelSize: 13
            }
        }
    }

    NavigableMessageDialog {
        id: quitAppDialog
        property string appName : ""
        property bool segueToStream : false
        property string nextAppName: ""
        property int nextAppIndex: 0
        text:qsTr("Are you sure you want to quit %1? Any unsaved progress will be lost.").arg(appName)
        standardButtons: Dialog.Yes | Dialog.No

        function quitApp() {
            var component = Qt.createComponent("QuitSegue.qml")
            var params = {"appName": appName, "quitRunningAppFn": function() { appModel.quitRunningApp() }}
            if (segueToStream) {
                // Store the session and app name if we're going to stream after
                // successfully quitting the old app.
                params.nextAppName = nextAppName
                params.nextSession = appModel.createSessionForApp(nextAppIndex)
            }
            else {
                params.nextAppName = null
                params.nextSession = null
            }

            stackView.push(component.createObject(stackView, params))
        }

        onAccepted: quitApp()
    }

    ScrollBar.vertical: ScrollBar {}
}
