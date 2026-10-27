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

    // Beam: start streaming a screen. The host creates the virtual screen at the stream's
    // resolution and frame rate (the settings of the mode in use).
    function launchApp(index, viewOnly)
    {
        var info = appModel.beamAppInfo(index)
        var session = appModel.createSessionForApp(index)
        appModel.beamRememberLaunch(index)
        if (viewOnly) {
            // Beam: watch this display without sending any input
            session.setBeamViewOnly(true)
        }

        var title = info.virtual ? qsTr("Виртуальный экран")
                  : info.number > 0 ? qsTr("Экран %1").arg(info.number)
                  : info.name

        var component = Qt.createComponent("StreamSegue.qml")
        var segue = component.createObject(stackView, {
                                               "appName": title,
                                               "session": session
                                           })
        stackView.push(segue)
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
                radius: beamStyle.smallRadius
                color: beamStyle.monitor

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

                        BeamLabel {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: appGrid.virtualModeName(StreamingPreferences.height)
                            color: beamStyle.accentText
                            font.pixelSize: 26
                            font.weight: Font.DemiBold
                        }

                        BeamLabel {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: StreamingPreferences.fps + qsTr(" Гц")
                            color: beamStyle.accentText
                            font.pixelSize: 13
                        }
                    }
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
                            property bool selected: modelData.appid === card.cardAppId

                            x: map.offsetX + (modelData.x - map.minX) * map.ratio + 2
                            y: map.offsetY + (modelData.y - map.minY) * map.ratio + 2
                            width: Math.max(4, modelData.width * map.ratio - 4)
                            height: Math.max(4, modelData.height * map.ratio - 4)
                            radius: beamStyle.smallRadius
                            color: selected ? beamStyle.primary : beamStyle.monitor
                            border.width: 1
                            border.color: selected ? beamStyle.accentHover : beamStyle.monitorBorder

                            BeamLabel {
                                anchors.centerIn: parent
                                text: modelData.number > 0 ? modelData.number : ""
                                color: parent.selected ? beamStyle.primaryText : beamStyle.textSecondary
                                font.pixelSize: Math.max(10, Math.min(parent.height * 0.42, 26))
                                font.weight: Font.DemiBold
                            }
                        }
                    }

                    // No positions from the server: a single plain screen
                    Rectangle {
                        visible: map.layout.length === 0
                        anchors.centerIn: parent
                        width: Math.min(parent.width, parent.height * 16 / 9)
                        height: width * 9 / 16
                        radius: beamStyle.smallRadius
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

                    BeamLabel {
                        id: titleLabel
                        text: model.beamVirtual ? qsTr("Виртуальный экран")
                                            : (model.beamNumber > 0 ? qsTr("Экран %1").arg(model.beamNumber) : model.name)
                        color: beamStyle.text
                        font.pixelSize: 18
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                        width: Math.min(implicitWidth, parent.width - (primaryBadge.visible ? primaryBadge.width + 8 : 0))
                    }

                    Rectangle {
                        id: primaryBadge
                        visible: model.beamPrimary
                        anchors.verticalCenter: titleLabel.verticalCenter
                        height: 20
                        width: badgeLabel.implicitWidth + 14
                        radius: beamStyle.smallRadius
                        color: beamStyle.accentSoft

                        BeamLabel {
                            id: badgeLabel
                            anchors.centerIn: parent
                            text: qsTr("основной")
                            color: beamStyle.accentText
                            font.pixelSize: 11
                        }
                    }
                }

                BeamLabel {
                    width: parent.width
                    text: model.beamVirtual ? qsTr("Для игр: основной на время сеанса")
                                        : qsTr("Монитор")
                    color: beamStyle.textSecondary
                    font.pixelSize: 13
                    elide: Text.ElideRight
                }

                BeamLabel {
                    width: parent.width
                    visible: model.beamVirtual || model.beamWidth > 0
                    text: model.beamVirtual ? StreamingPreferences.width + " × " + StreamingPreferences.height + "  ·  " + StreamingPreferences.fps + qsTr(" Гц")
                                            : model.beamWidth + " × " + model.beamHeight + (model.beamRefresh > 0 ? "  ·  " + model.beamRefresh + qsTr(" Гц") : "")
                    color: beamStyle.textSecondary
                    font.pixelSize: 13
                    elide: Text.ElideRight
                }
            }
        }

        ToolTip.text: model.name
        ToolTip.delay: 1000
        ToolTip.timeout: 5000
        ToolTip.visible: hovered && model.beamNumber === 0 && !model.beamVirtual

        function launchOrResumeSelectedApp(quitExistingApp, viewOnly)
        {
            var runningId = appModel.getRunningAppId()
            if (model.beamNumber === 0 && !model.beamVirtual && runningId !== 0 && runningId !== model.appid) {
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

    BeamLabel {
        anchors.centerIn: parent
        width: Math.min(parent.width - 40, 520)
        visible: appGrid.count === 0
        text: qsTr("Нет доступных экранов: администратор не выдал доступ или экраны скрыты")
        color: beamStyle.textSecondary
        font.pixelSize: 18
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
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
