import QtQuick 2.9
import QtQuick.Controls 2.5
import QtQuick.Layouts 1.3
import QtQuick.Window 2.15

import ComputerModel 1.0

import ComputerManager 1.0
import BeamEasyTier 1.0
import StreamingPreferences 1.0
import SystemProperties 1.0
import SdlGamepadKeyNavigation 1.0

// Beam: compact computer cards with status and idle-only previews
GridView {
    property ComputerModel computerModel : createModel()
    property string searchText: ""
    property bool tileLayout: true
    readonly property int columns: beamStyle.swiss && tileLayout ? Math.max(1, Math.floor((width - 40) / 400)) : 1
    function search(text) { searchText = text }
    BeamComputerFilter { id: computerFilter; sourceModel: computerModel; query: pcGrid.searchText; addressMatch: BeamEasyTier.addressForId(pcGrid.searchText) }

    id: pcGrid
    property bool previewsActive: StackView.status === StackView.Active && Qt.application.state === Qt.ApplicationActive
    onPreviewsActiveChanged: ComputerManager.setBeamPreviewEnabled(previewsActive)

    focus: true
    activeFocusOnTab: true
    topMargin: 0
    bottomMargin: 8
    // Keep a pixel of slack so fractional DPI rounding cannot drop a column.
    cellWidth: beamStyle.swiss ? Math.max(1, Math.floor((width - 41) / columns)) : Math.min(1200, width - 32)
    cellHeight: beamStyle.swiss ? (columns > 1 ? 260 : 144) : 132
    clip: true
    // Tile padding is independent of cell width: never centre one grid cell.
    leftMargin: beamStyle.swiss ? 20 : (width - cellWidth) / 2
    rightMargin: leftMargin
    onCellWidthChanged: Qt.callLater(pcGrid.forceLayout)
    boundsBehavior: Flickable.OvershootBounds
    objectName: qsTr("Серверы")

    // The view does not move its content when the margins change
    onLeftMarginChanged: contentX = originX - leftMargin

    BeamStyle { id: beamStyle }

    header: Item {
        width: pcGrid.width - 40
        height: beamStyle.swiss ? 76 : 64
        visible: pcGrid.count > 0
        RowLayout {
            anchors.fill: parent
            BeamLabel { text: qsTr("Компьютеры"); font.family: beamStyle.fontFamily; font.pixelSize: beamStyle.swiss ? 27 : 23; font.weight: Font.DemiBold; font.letterSpacing: -0.6; color: beamStyle.text }
            BeamLabel { text: "/ " + (pcGrid.count < 10 ? "0" : "") + pcGrid.count; font.family: beamStyle.fontFamily; font.pixelSize: 12; color: beamStyle.textSecondary }
            Item { Layout.fillWidth: true }
            BeamIconButton { visible: beamStyle.swiss; objectName: "beamGridLayoutButton"; Layout.preferredWidth: 36; Layout.preferredHeight: 36; iconSource: "qrc:/res/beam-grid.svg"; checked: pcGrid.tileLayout; onClicked: pcGrid.tileLayout = true; Accessible.name: qsTr("Показать сеткой"); ToolTip.visible: hovered; ToolTip.text: qsTr("Сетка") }
            BeamIconButton { visible: beamStyle.swiss; objectName: "beamListLayoutButton"; Layout.preferredWidth: 36; Layout.preferredHeight: 36; iconSource: "qrc:/res/beam-list.svg"; checked: !pcGrid.tileLayout; onClicked: pcGrid.tileLayout = false; Accessible.name: qsTr("Показать списком"); ToolTip.visible: hovered; ToolTip.text: qsTr("Список") }
        }
    }

    // Beam: stream a screen straight from the list, as the screens page does
    function quickLaunch(pcIndex, appId, pcName)
    {
        var info = computerModel.beamAppInfo(pcIndex, appId)
        var session = computerModel.createBeamSession(pcIndex, appId)
        if (session === null || info.name === undefined) {
            // The screen is gone (the list changed): choose on the screens page
            openDisplays(pcIndex, pcName)
            return
        }
        computerModel.beamRememberLaunch(pcIndex, appId)

        var title = info.virtual ? qsTr("Виртуальный экран")
                  : info.number > 0 ? qsTr("Экран %1").arg(info.number)
                  : info.name
        var component = Qt.createComponent("StreamSegue.qml")
        var segue = component.createObject(stackView, {"appName": title, "session": session})
        stackView.push(segue)
    }

    // A compact button for the rows
    component BeamButton: AbstractButton {
        id: beamButton
        property bool primary: false
        property string tip: ""

        // An inline component does not see the page's ids
        BeamStyle { id: buttonStyle; objectName: "beamActionStyle" }

        implicitHeight: 34
        implicitWidth: Math.max(100, buttonLabel.implicitWidth + 28)
        hoverEnabled: true
        topInset: 0; bottomInset: 0; leftInset: 0; rightInset: 0
        padding: 0

        background: Rectangle {
            radius: buttonStyle.smallRadius
            color: beamButton.primary ? (beamButton.hovered ? buttonStyle.primaryHover : buttonStyle.primary)
                                      : (beamButton.hovered ? buttonStyle.surfaceHover : buttonStyle.background)
            border.width: beamButton.primary ? 0 : 1
            border.color: buttonStyle.border
        }

        contentItem: BeamLabel {
            id: buttonLabel
            text: beamButton.text
            color: beamButton.primary ? buttonStyle.primaryText : buttonStyle.text
            font.weight: Font.Medium
            font.family: buttonStyle.fontFamily
            font.pixelSize: 13
            font.capitalization: Font.MixedCase
            font.letterSpacing: 0
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }

        ToolTip.text: tip
        ToolTip.delay: 600
        ToolTip.visible: hovered && tip !== ""
    }

    component ComputerAction: NavigableMenuItem {
        implicitHeight: 32
        leftPadding: 12; rightPadding: 12
        topPadding: 4; bottomPadding: 4
    }

    Component.onCompleted: {
        // Don't show any highlighted item until interacting with them.
        // We do this here instead of onActivated to avoid losing the user's
        // selection when backing out of a different page of the app.
        currentIndex = -1
    }

    // Note: Any initialization done here that is critical for streaming must
    // also be done in CliStartStreamSegue.qml, since this code does not run
    // for command-line initiated streams.
    StackView.onActivated: {
        // Setup signals on CM
        ComputerManager.computerAddCompleted.connect(addComplete)

        // Highlight the first item if a gamepad is connected
        if (currentIndex === -1 && SdlGamepadKeyNavigation.getConnectedGamepads() > 0) {
            currentIndex = 0
        }
    }

    StackView.onDeactivating: {
        ComputerManager.cancelRefresh()
        discoveryDialog.close()
        ComputerManager.discovery.cancel()
        ComputerManager.computerAddCompleted.disconnect(addComplete)
    }

    function pairingComplete(error, computerIndex)
    {
        // Close the login progress dialog
        loggingInDialog.close()

        // Display a failed dialog if we got an error
        if (error !== undefined) {
            errorDialog.text = error
            errorDialog.helpText = ""
            errorDialog.open()
        }
        else if (computerIndex >= 0) {
            // Logged in: go straight to the host's displays
            openDisplays(computerIndex, computerModel.computerName(computerIndex))
        }
    }

    // Beam: add a server by address and log in, from the start screen or the "+" button.
    // A Beam ID first joins the host's EasyTier network, then logs in at the host's address.
    function connectTo(address, user, password)
    {
        if (BeamEasyTier.isBeamId(address)) {
            idDialog.begin(address, user, password)
            return
        }
        loginDialog.pcName = address
        loggingInDialog.open()
        ComputerManager.addNewHostAndLogin(address, user, password)
    }

    function openDiscoveryDialog() { discoveryDialog.open() }

    BeamDiscoveryDialog { id: discoveryDialog; parent: Overlay.overlay }

    function openConnectDialog(address)
    {
        if (address) connectForm.address = address
        connectDialog.open()
    }

    function openDisplays(pcIndex, pcName)
    {
        var component = Qt.createComponent("AppView.qml")
        var appView = component.createObject(stackView, {"computerIndex": pcIndex, "objectName": pcName})
        stackView.push(appView)
    }

    function addComplete(success, detectedPortBlocking)
    {
        if (!success) {
            loggingInDialog.close()
            errorDialog.text = qsTr("Не удалось связаться с сервером по этому адресу. Проверьте адрес и что сервер Beam запущен.")

            if (detectedPortBlocking) {
                errorDialog.text += "\n\n" + qsTr("This PC's Internet connection is blocking Moonlight. Streaming over the Internet may not work while connected to this network.")
            }
            else {
                errorDialog.helpText = qsTr("Click the Help button for possible solutions.")
            }

            errorDialog.open()
        }
    }

    function createModel()
    {
        var model = Qt.createQmlObject('import ComputerModel 1.0; ComputerModel {}', parent, '')
        model.initialize(ComputerManager)
        model.pairingCompleted.connect(pairingComplete)
        model.connectionTestCompleted.connect(testConnectionDialog.connectionTestComplete)
        return model
    }

    // Beam: the start screen is the connection form; servers found on the
    // local network appear in the grid instead once there are any.
    Flickable {
        id: emptyViewport
        anchors.fill: parent
        visible: pcGrid.count === 0 && pcGrid.searchText.trim() === ""
        clip: true
        contentWidth: width
        contentHeight: Math.max(height, startPanel.height + 32)
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { }
        Window.onActiveFocusItemChanged: {
            var focused = Window.activeFocusItem
            var ancestor = focused
            while (ancestor && ancestor !== startPanel) ancestor = ancestor.parent
            if (!visible || ancestor !== startPanel) return
            var pos = focused.mapToItem(contentItem, 0, 0)
            var next = contentY
            if (pos.y < next + 12) next = pos.y - 12
            else if (pos.y + focused.height > next + height - 12) next = pos.y + focused.height + 12 - height
            contentY = Math.max(0, Math.min(next, Math.max(0, contentHeight - height)))
        }

        Column {
        id: startPanel
        width: Math.min(420, emptyViewport.width - 32)
        x: (emptyViewport.width - width) / 2
        y: Math.max(16, (emptyViewport.height - height) / 2)
        spacing: 18

        Rectangle {
            width: parent.width
            height: startColumn.implicitHeight + 64
            radius: beamStyle.smallRadius
            color: beamStyle.surface
            border.width: 1
            border.color: beamStyle.border

            ColumnLayout {
                id: startColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: 32
                spacing: 6

                Image {
                    source: "qrc:/res/moonlight.svg"
                    sourceSize.width: 56
                    sourceSize.height: 56
                    Layout.alignment: Qt.AlignHCenter
                }

                BeamLabel {
                    text: "Beam"
                    color: beamStyle.text
                    font.pixelSize: 26
                    font.weight: Font.DemiBold
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 4
                }

                BeamLabel {
                    text: qsTr("Подключение к удалённому компьютеру")
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.WordWrap
                    color: beamStyle.textSecondary
                    font.pixelSize: 14
                    Layout.alignment: Qt.AlignHCenter
                    Layout.bottomMargin: 14
                }

                BeamConnectForm {
                    id: startForm
                    Layout.fillWidth: true
                    onSubmitted: function(address, user, password) {
                        connectTo(address, user, password)
                    }
                }
            }
        }

        Row {
            spacing: 8
            width: parent.width
            visible: StreamingPreferences.enableMdns

            BusyIndicator {
                id: searchSpinner
                width: 22
                height: 22
                running: emptyViewport.visible && ComputerManager.refreshing
            }

            BeamLabel {
                width: parent.width - searchSpinner.width - parent.spacing
                text: qsTr("Серверы Beam в локальной сети появятся здесь сами")
                color: beamStyle.textSecondary
                wrapMode: Text.WordWrap
                height: Math.max(searchSpinner.height, implicitHeight)
                verticalAlignment: Text.AlignVCenter
            }
        }
        }
    }

    BeamLabel {
        anchors.centerIn: parent
        visible: pcGrid.count === 0 && pcGrid.searchText.trim() !== ""
        text: qsTr("Компьютеры не найдены. Измените поиск или добавьте сервер кнопкой +.")
        width: parent.width - 48; wrapMode: Text.Wrap
        horizontalAlignment: Text.AlignHCenter
        color: beamStyle.textSecondary
    }

    model: computerFilter

    delegate: NavigableItemDelegate {
        id: pcCard
        width: pcGrid.cellWidth; height: tile ? 260 : beamStyle.swiss ? 144 : 120
        readonly property bool tile: beamStyle.swiss && pcGrid.width >= 840 && pcGrid.tileLayout !== false
        grid: pcGrid
        padding: tile ? 6 : 0

        function showContext(atCursor) {
            pcContextMenuLoader.active = true
            if (atCursor && pcContextMenuLoader.item.popup) pcContextMenuLoader.item.popup()
            else {
                pcMoreButton.forceActiveFocus(Qt.PopupFocusReason)
                pcContextMenuLoader.item.open()
            }
        }
        property bool emphasized: hovered || highlighted
        readonly property bool offline: !model.online && !model.statusUnknown
        opacity: offline ? (emphasized ? 0.88 : 0.68) : 1
        Behavior on opacity { NumberAnimation { duration: 120 } }
        property int pcIndex: model.sourceRow
        property string pcName: model.name
        property bool waking: false
        property var targetScreen: model.beamTarget
        // A computer first reached by its Beam ID: offline until its EasyTier network runs.
        property string beamId: BeamEasyTier.idForAddress(model.address)

        // Streaming straight from the list needs a logged-in Beam server
        property bool ready: model.online && model.paired && model.beamServer && model.beamMainApp !== 0

        // Can the user connect, and as whom
        property string statusText: model.statusUnknown ? qsTr("Проверка…")
                                  : !model.online ? (waking ? qsTr("Будим… (до минуты)") : qsTr("Не в сети"))
                                  : !model.beamServer ? qsTr("Не сервер Beam")
                                  : !model.paired ? qsTr("Нужен вход")
                                  : model.beamUser !== "" ? qsTr("В сети · %1").arg(model.beamUser)
                                  : qsTr("В сети")
        property color statusColor: model.statusUnknown || !model.online ? beamStyle.offline
                                  : (!model.beamServer || !model.paired) ? beamStyle.warning
                                  : beamStyle.online

        background: Item {
            Rectangle {
                anchors.fill: parent; anchors.margins: pcCard.tile ? 6 : 0
                radius: beamStyle.radius
                color: pcCard.emphasized ? beamStyle.surfaceHover : beamStyle.surface
                border.width: 1
                border.color: pcCard.emphasized ? beamStyle.accent : beamStyle.border
                Rectangle { visible: beamStyle.swiss && pcCard.emphasized; x: 18; y: 0; width: 28; height: 2; color: beamStyle.selectionLine }
                Behavior on color { ColorAnimation { duration: 120 } }
            }
        }

        contentItem: Item {
            RowLayout {
                visible: pcCard.tile
                x: 18; y: 12; width: parent.width - 36; height: 16
                BeamLabel { text: (index + 1 < 10 ? "0" : "") + (index + 1) + " / BEAM"; font.family: beamStyle.monoFamily; font.pixelSize: 10; font.letterSpacing: 0.8; color: beamStyle.textSecondary }
                Item { Layout.fillWidth: true }
                BeamLabel { text: pcCard.offline ? qsTr("НЕ В СЕТИ") : model.statusUnknown ? qsTr("ПРОВЕРКА") : !model.paired ? qsTr("НУЖЕН ВХОД") : qsTr("В СЕТИ"); font.family: beamStyle.monoFamily; font.pixelSize: 10; font.letterSpacing: 0.8; color: pcCard.statusColor }
            }
            Rectangle { visible: pcCard.tile; x: 0; y: 40; width: parent.width; height: 1; color: beamStyle.border }
            Rectangle {
                id: previewTile
                objectName: "beamCardPreview"
                x: beamStyle.swiss ? 18 : 14
                y: pcCard.tile ? 62 : (parent.height - height) / 2
                width: pcCard.tile ? 96 : pcCard.width < 700 ? 108 : 152
                height: pcCard.tile ? 68 : 90
                radius: beamStyle.smallRadius
                color: beamStyle.swiss ? beamStyle.monitor : beamStyle.background
                clip: true
                Image {
                    anchors.fill: parent
                    source: model.beamPreview
                    fillMode: Image.PreserveAspectFit
                    cache: false
                    asynchronous: true
                    sourceSize.width: 304; sourceSize.height: 180
                    visible: model.online && model.paired && source.toString() !== ""
                }
                Column {
                    anchors.centerIn: parent
                    spacing: 5
                    visible: !model.online || !model.paired || model.beamPreview === ""
                    Image {
                        anchors.horizontalCenter: parent.horizontalCenter
                        objectName: "beamCardStatusIcon"
                        source: beamStyle.icon(pcCard.offline ? "qrc:/res/beam-sleep.svg" : "qrc:/res/desktop_windows-48px.svg")
                        sourceSize.width: 32; sourceSize.height: 32
                        opacity: pcCard.offline ? 0.9 : 0.4
                    }
                    BeamLabel {
                        width: previewTile.width - 10
                        text: !model.online ? qsTr("Не в сети") : !model.paired ? qsTr("Нужен вход")
                              : model.busy ? qsTr("Идёт сеанс") : qsTr("Превью экрана")
                        color: beamStyle.textSecondary
                        font.pixelSize: 10
                        horizontalAlignment: Text.AlignHCenter
                        elide: Text.ElideRight
                    }
                }
            }

            Column {
                x: previewTile.x + previewTile.width + 16
                y: pcCard.tile ? previewTile.y : (parent.height - height) / 2
                width: Math.max(0, (pcCard.tile ? parent.width - 18 : actionButton.x - 16) - x)
                spacing: 5

                Row {
                    width: parent.width
                    spacing: 8
                    Rectangle {
                        width: 9; height: 9; radius: 5
                        anchors.verticalCenter: parent.verticalCenter
                        color: pcCard.statusColor
                    }
                    BeamLabel {
                        width: parent.width - 17
                        text: model.name
                        color: beamStyle.text
                        font.pixelSize: beamStyle.swiss ? 22 : 18
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }
                }
                BeamLabel {
                    width: parent.width
                    text: pcCard.statusText + (model.address !== "" ? "  ·  " + model.address : "")
                    color: beamStyle.textSecondary
                    font.pixelSize: 12
                    elide: Text.ElideRight
                }
                BeamLabel {
                    width: parent.width
                    text: (model.online && model.beamPingMs >= 0 ? qsTr("Пинг: %1 мс").arg(model.beamPingMs) : qsTr("Пинг: —"))
                          + (model.online && model.paired ? "  ·  " + (model.busy ? qsTr("Сеанс активен") : qsTr("Готов к подключению")) : "")
                    color: model.online && model.beamPingMs >= 150 ? beamStyle.warning : beamStyle.textSecondary
                    font.pixelSize: 12
                    elide: Text.ElideRight
                }
                BeamLabel {
                    width: parent.width
                    visible: model.online && model.paired
                    text: (model.beamControl ? qsTr("Клавиатура и мышь") : (model.beamGamepad ? qsTr("Просмотр + геймпад") : qsTr("Только просмотр"))) + "  ·  " + qsTr("Экранов: %1").arg(model.beamScreenCount)
                          + (pcCard.targetScreen.refresh > 0 ? "  ·  " + pcCard.targetScreen.refresh + qsTr(" Гц") : "")
                    color: beamStyle.textSecondary
                    font.pixelSize: 11
                    elide: Text.ElideRight
                }
            }

            // One action for the row: connect, log in or wake the computer up
            BeamButton {
                id: actionButton
                objectName: "beamCardAction"
                x: pcCard.tile ? 18 : parent.width - width - 48
                y: pcCard.tile ? parent.height - height - 18 : (parent.height - height) / 2
                width: pcCard.tile ? parent.width - 66 : implicitWidth
                height: beamStyle.swiss ? 38 : 34
                visible: pcCard.ready || (model.online && model.beamServer && !model.paired) ||
                         (!model.online && !model.statusUnknown && pcCard.beamId !== "") ||
                         (!model.online && !model.statusUnknown && model.wakeable && !pcCard.waking)
                primary: model.online || pcCard.beamId !== ""
                text: pcCard.ready ? qsTr("Подключиться")
                    : model.online ? qsTr("Войти")
                    : pcCard.beamId !== "" ? qsTr("Подключить по ID")
                    : qsTr("Разбудить")
                tip: model.online ? ""
                    : pcCard.beamId !== "" ? qsTr("Запустить сеть Beam через интернет к компьютеру с ID %1").arg(pcCard.beamId)
                    : qsTr("Отправить Wake-on-LAN. Через WireGuard/Tailscale нужен включённый роутер или помощник в домашней сети.")
                onClicked: {
                    if (pcCard.ready) {
                        pcGrid.quickLaunch(pcCard.pcIndex, model.beamMainApp, pcCard.pcName)
                    }
                    else if (model.online) {
                        loginDialog.pcIndex = pcCard.pcIndex
                        loginDialog.pcName = pcCard.pcName
                        loginDialog.open()
                    }
                    else if (pcCard.beamId !== "") {
                        idDialog.begin(pcCard.beamId, "", "")
                    }
                    else {
                        computerModel.wakeComputer(pcCard.pcIndex)
                        pcCard.waking = true
                        wakeTimer.restart()
                    }
                }
            }

            BeamIconButton {
                id: pcMoreButton
                objectName: "beamCardMore"
                anchors.right: parent.right; anchors.rightMargin: 6
                anchors.verticalCenter: actionButton.verticalCenter
                width: 34; height: 38
                iconSource: "qrc:/res/beam-more.svg"
                Accessible.name: qsTr("Действия с компьютером %1").arg(pcCard.pcName)
                onClicked: pcCard.showContext(false)
                ToolTip.visible: hovered; ToolTip.text: qsTr("Действия с компьютером"); ToolTip.delay: 600
            }

            Timer {
                id: wakeTimer
                interval: 60000
                onTriggered: pcCard.waking = false
            }
        }

        Loader {
            id: pcContextMenuLoader
            objectName: "beamCardContext"
            active: false
            sourceComponent: NavigableMenu {
                id: pcContextMenu
                objectName: "beamComputerMenu"
                // A Loader belongs to the whole card. Anchor the popup to the
                // actual action button, with its right edge aligned inward.
                parent: pcMoreButton
                initiator: pcMoreButton
                width: Math.min(244, pcGrid.width - 16)
                x: parent.width - width
                y: parent.height + 4
                margins: 8
                padding: 4
                font.pixelSize: 13
                TextMetrics { id: actionTextMetrics }
                onAboutToShow: {
                    var widest = 0
                    var menuHeight = topPadding + bottomPadding
                    for (var i=0; i<count; ++i) {
                        var action = itemAt(i)
                        if (!action.visible) continue
                        menuHeight += action.height
                        actionTextMetrics.font = action.font
                        actionTextMetrics.text = action.text
                        widest = Math.max(widest, actionTextMetrics.width)
                    }
                    width = Math.min(pcGrid.width - 16, 248, Math.max(188, Math.ceil(widest) + 40))
                    var anchor = pcMoreButton.mapToItem(Overlay.overlay, 0, 0)
                    var above = Math.max(0, anchor.y - 8)
                    var below = Math.max(0, Overlay.overlay.height - anchor.y - pcMoreButton.height - 8)
                    var openBelow = below >= menuHeight || below >= above
                    height = Math.min(menuHeight, Math.max(64, (openBelow ? below : above) - 6))
                    y = openBelow ? pcMoreButton.height + 6 : -height - 6
                }
                background: Rectangle {
                    radius: beamStyle.smallRadius; color: beamStyle.toolbar
                    border.width: 1; border.color: beamStyle.border
                }
                // Keep the menu inside the client window on Qt 6.8+, too.
                Component.onCompleted: if ("popupType" in pcContextMenu) pcContextMenu.popupType = Popup.Item
                enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 90 } }
                exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 70 } }
                ComputerAction {
                    text: qsTr("PC Status: %1").arg(model.online ? qsTr("Online") : qsTr("Offline"))
                    font.weight: Font.DemiBold
                    enabled: false
                }
                ComputerAction {
                    text: qsTr("Пользователь: %1").arg(model.beamUser)
                    enabled: false
                    visible: model.paired && model.beamUser !== ""
                }
                ComputerAction {
                    text: qsTr("Выйти")
                    onTriggered: computerModel.logoutComputer(pcCard.pcIndex)
                    visible: model.online && model.paired
                }
                ComputerAction {
                    text: qsTr("Экраны сервера")
                    onTriggered: {
                        var component = Qt.createComponent("AppView.qml")
                        var appView = component.createObject(stackView, {"computerIndex": pcCard.pcIndex, "objectName": model.name, "showHiddenGames": true})
                        stackView.push(appView)
                    }
                    visible: model.online && model.paired
                }
                ComputerAction {
                    text: qsTr("Wake PC")
                    onTriggered: computerModel.wakeComputer(pcCard.pcIndex)
                    visible: !model.online && model.wakeable
                }
                ComputerAction {
                    text: qsTr("Test Network")
                    onTriggered: {
                        computerModel.testConnectionForComputer(pcCard.pcIndex)
                        testConnectionDialog.open()
                    }
                }

                ComputerAction {
                    text: qsTr("Rename PC")
                    onTriggered: {
                        renamePcDialog.pcIndex = pcCard.pcIndex
                        renamePcDialog.originalName = model.name
                        renamePcDialog.open()
                    }
                }
                ComputerAction {
                    text: qsTr("Delete PC")
                    onTriggered: {
                        deletePcDialog.pcIndex = pcCard.pcIndex
                        deletePcDialog.pcName = model.name
                        deletePcDialog.open()
                    }
                }
                ComputerAction {
                    text: qsTr("View Details")
                    onTriggered: {
                        showPcDetailsDialog.pcDetails = model.details
                        showPcDetailsDialog.open()
                    }
                }
            }
        }

        onClicked: {
            if (model.online) {
                if (!model.serverSupported) {
                    errorDialog.text = qsTr("The version of GeForce Experience on %1 is not supported by this build of Moonlight. You must update Moonlight to stream from %1.").arg(model.name)
                    errorDialog.helpText = ""
                    errorDialog.open()
                }
                else if (model.paired) {
                    // go to the host's displays
                    openDisplays(pcCard.pcIndex, model.name)
                }
                else if (!model.beamServer) {
                    errorDialog.text = qsTr("%1 не является сервером Beam. Клиент Beam подключается только к серверу Beam.").arg(model.name)
                    errorDialog.helpText = ""
                    errorDialog.open()
                }
                else {
                    loginDialog.pcIndex = pcCard.pcIndex
                    loginDialog.pcName = model.name
                    loginDialog.open()
                }
            } else if (!model.online) {
                // Using open() here because it may be activated by keyboard
                pcCard.showContext(false)
            }
        }

        onPressAndHold: pcCard.showContext(true)

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.RightButton;
            onClicked: {
                parent.pressAndHold()
            }
        }

        Keys.onMenuPressed: {
            // We must use open() here so the menu is positioned on
            // the ItemDelegate and not where the mouse cursor is
            pcCard.showContext(false)
        }

        Keys.onDeletePressed: {
            deletePcDialog.pcIndex = pcCard.pcIndex
            deletePcDialog.pcName = model.name
            deletePcDialog.open()
        }
    }

    ErrorMessageDialog {
        id: errorDialog

        // Using Setup-Guide here instead of Troubleshooting because it's likely that users
        // will arrive here by forgetting to enable GameStream or not forwarding ports.
        helpUrl: "https://github.com/moonlight-stream/moonlight-docs/wiki/Setup-Guide"
    }

    NavigableDialog {
        id: loginDialog
        property int pcIndex : -1
        property string pcName : ""

        title: qsTr("Вход на %1").arg(pcName)
        standardButtons: Dialog.Ok | Dialog.Cancel

        onOpened: {
            // Start typing right away; the user name is remembered between logins
            if (loginUser.text) {
                loginPassword.forceActiveFocus()
            }
            else {
                loginUser.forceActiveFocus()
            }
        }

        onClosed: {
            loginPassword.clear()
        }

        onAccepted: {
            if (loginUser.text && loginPassword.text) {
                computerModel.loginComputer(pcIndex, loginUser.text, loginPassword.text)
                loggingInDialog.open()
            }
        }

        ColumnLayout {
            BeamLabel {
                text: qsTr("Имя пользователя")
                font.weight: Font.DemiBold
            }

            TextField {
                id: loginUser
                Layout.fillWidth: true
                Layout.minimumWidth: 300

                Keys.onReturnPressed: loginPassword.forceActiveFocus()
                Keys.onEnterPressed: loginPassword.forceActiveFocus()
            }

            BeamLabel {
                text: qsTr("Пароль")
                font.weight: Font.DemiBold
            }

            TextField {
                id: loginPassword
                Layout.fillWidth: true
                echoMode: TextInput.Password
                inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText

                Keys.onReturnPressed: loginDialog.accept()
                Keys.onEnterPressed: loginDialog.accept()
            }
        }
    }

    NavigableDialog {
        id: connectDialog
        title: qsTr("Подключение к серверу Beam")
        standardButtons: Dialog.Ok | Dialog.Cancel

        onOpened: connectForm.focusFirst()
        onClosed: connectForm.clearPassword()
        onAccepted: connectForm.submit()

        BeamConnectForm {
            id: connectForm
            showButton: false
            onSubmitted: function(address, user, password) {
                connectDialog.close()
                connectTo(address, user, password)
            }
        }
    }

    // Beam ID: joins the host's EasyTier network (Windows asks to create the adapter),
    // waits until the host answers, then logs in like a typed address.
    NavigableDialog {
        id: idDialog
        title: qsTr("Подключение по ID %1").arg(beamId)
        standardButtons: Dialog.Cancel
        closePolicy: Popup.CloseOnEscape

        property string beamId: ""
        property string user: ""
        property string password: ""
        property bool waiting: false
        property bool stopWhenIdle: false
        property string failure: ""
        readonly property var network: BeamEasyTier.state

        function plain(text) { return String(text || "").replace(/[\s-]/g, "") }

        function begin(id, userName, pass)
        {
            beamId = BeamEasyTier.canonicalId(id); user = userName; password = pass
            failure = ""; stopWhenIdle = false; waiting = true
            idTimeout.stop()
            open()
            // Clear an earlier error / mark the new operation busy before refresh can notify us.
            BeamEasyTier.connectId(beamId)
            BeamEasyTier.active = true
            if (waiting) { idTimeout.restart(); check() }
        }

        function finish(success)
        {
            waiting = false; idTimeout.stop()
            password = ""
            if (!success) {
                // Never leave a network running for a computer that did not answer.
                stopWhenIdle = true
                check()
            }
        }

        function check()
        {
            if (stopWhenIdle && !network.busy) {
                stopWhenIdle = false
                BeamEasyTier.stop()
            }
            if (!waiting || network.busy) return
            if (network.error) {
                failure = network.error
                finish(false)
            }
            else if (network.running && network.ready && network.server_connected && plain(network.id) === plain(beamId)) {
                var address = network.address, name = user, secret = password
                finish(true)
                close()
                if (name !== "") {
                    connectTo(address, name, secret)
                }
                else {
                    // Known computer: poll it now; the card turns online and offers "Подключиться".
                    ComputerManager.addNewHostManually(address)
                }
            }
        }

        onNetworkChanged: check()
        onRejected: if (waiting) finish(false)
        onClosed: {
            if (waiting) finish(false)
            password = ""
            BeamEasyTier.active = false
        }

        Timer {
            id: idTimeout
            interval: 90000
            onTriggered: {
                if (idDialog.waiting) {
                    idDialog.failure = qsTr("Компьютер с ID %1 не ответил. Проверьте ID и что на нём включена сеть в разделе «Интернет» панели Beam.").arg(idDialog.beamId)
                    idDialog.finish(false)
                }
            }
        }

        ColumnLayout {
            spacing: 10
            RowLayout {
                spacing: 10
                visible: idDialog.waiting
                BusyIndicator { running: idDialog.waiting; Layout.preferredWidth: 28; Layout.preferredHeight: 28 }
                BeamLabel {
                    Layout.maximumWidth: 420
                    wrapMode: Text.Wrap
                    text: idDialog.network.busy ? qsTr("Подтвердите запрос Windows: Beam создаёт сетевой адаптер для соединения через интернет.")
                        : !idDialog.network.running || !idDialog.network.ready ? qsTr("Запускаем сеть Beam…")
                        : !idDialog.network.server_connected ? qsTr("Ищем компьютер через общие узлы. Обычно это занимает до минуты.")
                        : qsTr("Компьютер найден: %1").arg(idDialog.network.route)
                }
            }
            BeamLabel {
                visible: idDialog.failure !== ""
                Layout.maximumWidth: 460
                wrapMode: Text.Wrap
                color: beamStyle.warning
                text: idDialog.failure
            }
            BeamLabel {
                Layout.maximumWidth: 460
                wrapMode: Text.Wrap
                font.pixelSize: 12
                color: beamStyle.textSecondary
                text: qsTr("ID — это адрес компьютера, а не пароль: дальше нужен вход пользователя Beam. Сеть работает, пока открыт клиент.")
            }
        }
    }

    NavigableMessageDialog {
        id: loggingInDialog
        closePolicy: Popup.NoAutoClose
        showSpinner: true
        text: qsTr("Вход на %1…").arg(loginDialog.pcName)
        standardButtons: Dialog.NoButton
    }

    NavigableMessageDialog {
        id: deletePcDialog
        // don't allow edits to the rest of the window while open
        property int pcIndex : -1
        property string pcName : ""
        text: qsTr("Are you sure you want to remove '%1'?").arg(pcName)
        standardButtons: Dialog.Yes | Dialog.No

        onAccepted: {
            computerModel.deleteComputer(pcIndex)
        }
    }

    NavigableMessageDialog {
        id: testConnectionDialog
        closePolicy: Popup.CloseOnEscape
        standardButtons: Dialog.Ok

        onAboutToShow: {
            testConnectionDialog.text = qsTr("Moonlight is testing your network connection to determine if any required ports are blocked.") + "\n\n" + qsTr("This may take a few seconds…")
            showSpinner = true
        }

        function connectionTestComplete(result, blockedPorts)
        {
            if (result === -1) {
                text = qsTr("The network test could not be performed because none of Moonlight's connection testing servers were reachable from this PC. Check your Internet connection or try again later.")
                imageSrc = "qrc:/res/baseline-warning-24px.svg"
            }
            else if (result === 0) {
                text = qsTr("This network does not appear to be blocking Moonlight. If you still have trouble connecting, check your PC's firewall settings.") + "\n\n" + qsTr("If you are trying to stream over the Internet, install the Moonlight Internet Hosting Tool on your gaming PC and run the included Internet Streaming Tester to check your gaming PC's Internet connection.")
                imageSrc = "qrc:/res/baseline-check_circle_outline-24px.svg"
            }
            else {
                text = qsTr("Your PC's current network connection seems to be blocking Moonlight. Streaming over the Internet may not work while connected to this network.") + "\n\n" + qsTr("The following network ports were blocked:") + "\n"
                text += blockedPorts
                imageSrc = "qrc:/res/baseline-error_outline-24px.svg"
            }

            // Stop showing the spinner and show the image instead
            showSpinner = false
        }
    }

    NavigableDialog {
        id: renamePcDialog
        property string label: qsTr("Enter the new name for this PC:")
        property string originalName
        property int pcIndex : -1;

        standardButtons: Dialog.Ok | Dialog.Cancel

        onOpened: {
            // Force keyboard focus on the textbox so keyboard navigation works
            editText.forceActiveFocus()
        }

        onClosed: {
            editText.clear()
        }

        onAccepted: {
            if (editText.text) {
                computerModel.renameComputer(pcIndex, editText.text)
            }
        }

        ColumnLayout {
            BeamLabel {
                text: renamePcDialog.label
                font.weight: Font.DemiBold
            }

            TextField {
                id: editText
                placeholderText: renamePcDialog.originalName
                Layout.fillWidth: true
                focus: true

                Keys.onReturnPressed: {
                    renamePcDialog.accept()
                }

                Keys.onEnterPressed: {
                    renamePcDialog.accept()
                }
            }
        }
    }

    NavigableMessageDialog {
        id: showPcDetailsDialog
        property string pcDetails : "";
        text: showPcDetailsDialog.pcDetails
        imageSrc: "qrc:/res/baseline-help_outline-24px.svg"
        standardButtons: Dialog.Ok
    }

    ScrollBar.vertical: ScrollBar {}
}
