import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

import ComputerModel 1.0

import ComputerManager 1.0
import StreamingPreferences 1.0
import SystemProperties 1.0
import SdlGamepadKeyNavigation 1.0

CenteredGridView {
    property ComputerModel computerModel : createModel()

    id: pcGrid
    focus: true
    activeFocusOnTab: true
    topMargin: 24
    bottomMargin: 8
    cellWidth: 356; cellHeight: 334;
    objectName: qsTr("Серверы")

    BeamStyle { id: beamStyle }

    // Beam: the server streamed from last (ComputerModel.beamRecent), for "Продолжить"
    property var recent: ({})

    function refreshRecent()
    {
        recent = computerModel.beamRecent()
    }

    // "Wi-Fi · 3 мс", "Radmin VPN · 45 мс"
    function linkText(link, ping)
    {
        var parts = []
        if (link !== "") {
            parts.push(link)
        }
        if (ping >= 0 && link !== qsTr("Этот компьютер")) {
            parts.push(ping < 1 ? qsTr("<1 мс") : qsTr("%1 мс").arg(ping))
        }
        return parts.join(" · ")
    }

    // The screen the big button opens: the one streamed last, else the primary one
    function mainDisplay(displays, lastApp)
    {
        var primary = 0, first = 0
        for (var i = 0; i < displays.length; i++) {
            var display = displays[i]
            if (display.appid === lastApp) {
                return lastApp
            }
            if (display.all || display.virtual) {
                continue
            }
            if (first === 0) {
                first = display.appid
            }
            if (display.primary && primary === 0) {
                primary = display.appid
            }
        }
        return primary !== 0 ? primary : first
    }

    // Small buttons on the card: up to three numbered screens, "Все", the virtual one
    function displayChips(displays)
    {
        var chips = []
        var numbered = 0
        for (var i = 0; i < displays.length; i++) {
            var display = displays[i]
            if (display.all) {
                chips.push({appid: display.appid, label: qsTr("Все"), tip: qsTr("Все экраны")})
            }
            else if (display.virtual) {
                chips.push({appid: display.appid, label: qsTr("Вирт."), tip: qsTr("Виртуальный экран")})
            }
            else if (display.number > 0 && numbered < 3) {
                numbered++
                chips.push({appid: display.appid, label: String(display.number), tip: display.name})
            }
        }
        // A single screen is what the big button opens anyway
        return chips.length > 1 ? chips : []
    }

    // Beam: stream a screen straight from the start screen, as the screens page does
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
        var segue = component.createObject(stackView, {"appName": title, "session": session})
        stackView.push(segue)
    }

    // A compact button for the cards and the banner
    component BeamButton: AbstractButton {
        id: beamButton
        property bool primary: false
        property bool current: false
        property string tip: ""

        // An inline component does not see the page's ids
        BeamStyle { id: buttonStyle }

        implicitHeight: 34
        implicitWidth: Math.max(36, buttonLabel.implicitWidth + 24)
        hoverEnabled: true

        background: Rectangle {
            radius: buttonStyle.smallRadius
            color: beamButton.primary ? (beamButton.hovered ? buttonStyle.accentHover : buttonStyle.accent)
                                      : (beamButton.hovered ? buttonStyle.surfaceHover : buttonStyle.background)
            border.width: beamButton.primary ? 0 : 1
            border.color: beamButton.current ? buttonStyle.accent : buttonStyle.border
        }

        contentItem: Label {
            id: buttonLabel
            text: beamButton.text
            color: beamButton.primary ? "white" : (beamButton.current ? buttonStyle.accentText : buttonStyle.text)
            font.pixelSize: 14
            font.bold: beamButton.primary
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }

        ToolTip.text: tip
        ToolTip.delay: 600
        ToolTip.visible: hovered && tip !== ""
    }

    Connections {
        target: computerModel
        function onDataChanged() { pcGrid.refreshRecent() }
        function onModelReset() { pcGrid.refreshRecent() }
    }

    // Beam: "Продолжить" — back to the screen streamed last, in one click
    header: Item {
        width: pcGrid.width - pcGrid.leftMargin - pcGrid.rightMargin
        height: continueBanner.visible ? continueBanner.height + 20 : 0

        // The view keeps the first card in place when the banner comes: scroll up to it
        onHeightChanged: Qt.callLater(function() { pcGrid.contentY = pcGrid.originY - pcGrid.topMargin })

        Rectangle {
            id: continueBanner
            // Only for a server that can be streamed from now
            visible: pcGrid.recent.index !== undefined && pcGrid.recent.found === true &&
                     pcGrid.recent.online === true && pcGrid.recent.paired === true
            // Edge to edge with the cards under it (at least two cards wide)
            width: Math.min(columns, Math.max(2, pcGrid.count)) * pcGrid.cellWidth - (pcGrid.cellWidth - 340)
            property int columns: Math.max(1, Math.floor(parent.width / pcGrid.cellWidth))
            height: 112
            radius: beamStyle.radius
            color: continueArea.containsMouse ? beamStyle.surfaceHover : beamStyle.surface
            border.width: 1
            border.color: beamStyle.accent

            MouseArea {
                id: continueArea
                anchors.fill: parent
                hoverEnabled: true
                onClicked: pcGrid.quickLaunch(pcGrid.recent.index, pcGrid.recent.appid, pcGrid.recent.name)
            }

            Rectangle {
                id: continuePreview
                visible: continueBanner.width >= 560
                x: 12; y: 12
                width: visible ? 157 : 0; height: 88
                radius: beamStyle.smallRadius
                color: beamStyle.monitor
                border.width: 1
                border.color: beamStyle.monitorBorder
                clip: true

                Image {
                    id: continueImage
                    anchors.fill: parent
                    anchors.margins: 1
                    source: pcGrid.recent.beamSnapshot !== undefined ? pcGrid.recent.beamSnapshot : ""
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    cache: false
                    visible: status === Image.Ready
                }
                Image {
                    anchors.centerIn: parent
                    source: "qrc:/res/desktop_windows-48px.svg"
                    sourceSize.width: 32
                    sourceSize.height: 32
                    opacity: 0.5
                    visible: continueImage.status !== Image.Ready
                }
            }

            Column {
                anchors.left: continuePreview.right
                anchors.leftMargin: 18
                anchors.right: continueButton.left
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                spacing: 3

                Label {
                    text: qsTr("Продолжить")
                    color: beamStyle.accentText
                    font.pixelSize: 13
                    font.bold: true
                }
                Label {
                    width: parent.width
                    text: pcGrid.recent.name !== undefined ? pcGrid.recent.name + " · " + pcGrid.recent.title : ""
                    color: beamStyle.text
                    font.pixelSize: 20
                    font.bold: true
                    elide: Text.ElideRight
                }
                Label {
                    width: parent.width
                    text: pcGrid.recent.beamLink !== undefined ? pcGrid.linkText(pcGrid.recent.beamLink, pcGrid.recent.beamPing) : ""
                    color: beamStyle.textSecondary
                    font.pixelSize: 13
                    elide: Text.ElideRight
                }
            }

            BeamButton {
                id: continueButton
                anchors.right: parent.right
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                implicitHeight: 40
                implicitWidth: 150
                primary: true
                text: qsTr("Подключиться")
                onClicked: pcGrid.quickLaunch(pcGrid.recent.index, pcGrid.recent.appid, pcGrid.recent.name)
            }
        }
    }

    Component.onCompleted: {
        // Don't show any highlighted item until interacting with them.
        // We do this here instead of onActivated to avoid losing the user's
        // selection when backing out of a different page of the app.
        currentIndex = -1
        refreshRecent()
    }

    // Note: Any initialization done here that is critical for streaming must
    // also be done in CliStartStreamSegue.qml, since this code does not run
    // for command-line initiated streams.
    StackView.onActivated: {
        // Setup signals on CM
        ComputerManager.computerAddCompleted.connect(addComplete)

        // Back from a stream: it is the one to continue now
        refreshRecent()

        // Highlight the first item if a gamepad is connected
        if (currentIndex === -1 && SdlGamepadKeyNavigation.getConnectedGamepads() > 0) {
            currentIndex = 0
        }
    }

    StackView.onDeactivating: {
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

    // Beam: add a server by address and log in, from the start screen or the "+" button
    function connectTo(address, user, password)
    {
        loginDialog.pcName = address
        loggingInDialog.open()
        ComputerManager.addNewHostAndLogin(address, user, password)
    }

    function openConnectDialog()
    {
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
    Column {
        anchors.centerIn: parent
        spacing: 18
        visible: pcGrid.count === 0

        Rectangle {
            width: 420
            height: startColumn.implicitHeight + 64
            radius: 16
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

                Label {
                    text: "Beam"
                    color: beamStyle.text
                    font.pixelSize: 26
                    font.bold: true
                    Layout.alignment: Qt.AlignHCenter
                    Layout.topMargin: 4
                }

                Label {
                    text: qsTr("Подключение к удалённому компьютеру")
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
            anchors.horizontalCenter: parent.horizontalCenter
            visible: StreamingPreferences.enableMdns

            BusyIndicator {
                id: searchSpinner
                width: 22
                height: 22
                running: parent.visible
            }

            Label {
                height: searchSpinner.height
                text: qsTr("Серверы Beam в локальной сети появятся здесь сами")
                color: beamStyle.textSecondary
                verticalAlignment: Text.AlignVCenter
            }
        }
    }

    model: computerModel

    delegate: NavigableItemDelegate {
        id: pcCard
        width: 340; height: 318;
        grid: pcGrid
        padding: 0

        property alias pcContextMenu : pcContextMenuLoader.item
        property bool emphasized: hovered || highlighted
        property int pcIndex: index
        property string pcName: model.name

        // Beam: streaming straight from the card needs a logged-in Beam server
        property bool ready: model.online && model.paired && model.beamServer
        property var displays: model.beamDisplays
        property int mainApp: pcGrid.mainDisplay(displays, model.beamLastApp)
        property bool waking: false

        // One line under the name: can the user connect, how the route goes, as whom
        property string link: pcGrid.linkText(model.beamLink, model.beamPing)
        property string statusText: model.statusUnknown ? qsTr("Проверка…")
                                  : !model.online ? qsTr("Не в сети")
                                  : !model.beamServer ? qsTr("Не сервер Beam")
                                  : !model.paired ? qsTr("Нужен вход")
                                  : [link !== "" ? link : qsTr("В сети"), model.beamUser].filter(function(part) { return part !== "" }).join(" · ")
        property color statusColor: model.statusUnknown || !model.online ? beamStyle.offline
                                  : (!model.beamServer || !model.paired) ? beamStyle.warning
                                  : beamStyle.online

        background: Rectangle {
            radius: beamStyle.radius
            color: pcCard.emphasized ? beamStyle.surfaceHover : beamStyle.surface
            border.width: 1
            border.color: pcCard.emphasized ? beamStyle.accent : beamStyle.border
        }

        contentItem: Item {
            // What the server's screen shows (a fresh picture about every 20 s)
            Rectangle {
                id: preview
                x: 12; y: 12
                width: parent.width - 24
                height: 176
                radius: beamStyle.smallRadius
                color: beamStyle.monitor
                border.width: 1
                border.color: beamStyle.monitorBorder
                clip: true

                Image {
                    id: snapshotImage
                    anchors.fill: parent
                    anchors.margins: 1
                    source: model.beamSnapshot
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    cache: false
                    smooth: true
                    visible: status === Image.Ready
                    // An offline server shows its last picture, dimmed
                    opacity: model.online ? 1.0 : 0.35
                }

                Image {
                    anchors.centerIn: parent
                    source: "qrc:/res/desktop_windows-48px.svg"
                    sourceSize.width: 44
                    sourceSize.height: 44
                    opacity: 0.45
                    visible: snapshotImage.status !== Image.Ready
                }

                // Who streams from this server now
                Rectangle {
                    visible: model.beamStreaming !== undefined && model.beamStreaming !== ""
                    x: 8; y: 8
                    height: 24
                    width: Math.min(streamingRow.implicitWidth + 20, preview.width - 16)
                    radius: 12
                    color: "#D90F1115"

                    Row {
                        id: streamingRow
                        anchors.centerIn: parent
                        spacing: 6

                        Rectangle {
                            width: 8; height: 8
                            radius: 4
                            color: beamStyle.online
                            anchors.verticalCenter: parent.verticalCenter
                        }
                        Label {
                            text: qsTr("Сейчас: %1").arg(model.beamStreaming)
                            color: beamStyle.text
                            font.pixelSize: 12
                        }
                    }
                }
            }

            Label {
                id: pcNameText
                anchors.top: preview.bottom
                anchors.topMargin: 12
                x: 16
                width: parent.width - 32
                text: model.name
                color: beamStyle.text
                font.pixelSize: 18
                font.bold: true
                elide: Text.ElideRight
            }

            Row {
                id: statusRow
                anchors.top: pcNameText.bottom
                anchors.topMargin: 3
                x: 16
                width: parent.width - 32
                spacing: 8

                BusyIndicator {
                    width: 16; height: 16
                    visible: model.statusUnknown
                    running: visible
                    anchors.verticalCenter: parent.verticalCenter
                }

                Rectangle {
                    width: 9; height: 9
                    radius: 4.5
                    color: pcCard.statusColor
                    visible: !model.statusUnknown
                    anchors.verticalCenter: parent.verticalCenter
                }

                Label {
                    width: parent.width - 20
                    text: pcCard.statusText
                    color: beamStyle.textSecondary
                    font.pixelSize: 13
                    elide: Text.ElideRight
                    anchors.verticalCenter: parent.verticalCenter
                }
            }

            RowLayout {
                x: 16
                width: parent.width - 32
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 14
                spacing: 6

                // The screen streamed last from here, or the primary one
                BeamButton {
                    visible: pcCard.ready && pcCard.mainApp !== 0
                    Layout.fillWidth: true
                    primary: true
                    text: qsTr("Подключиться")
                    onClicked: pcGrid.quickLaunch(pcCard.pcIndex, pcCard.mainApp, pcCard.pcName)
                }

                Repeater {
                    model: pcCard.ready ? pcGrid.displayChips(pcCard.displays) : []
                    delegate: BeamButton {
                        text: modelData.label
                        tip: modelData.tip
                        current: modelData.appid === pcCard.mainApp
                        onClicked: pcGrid.quickLaunch(pcCard.pcIndex, modelData.appid, pcCard.pcName)
                    }
                }

                BeamButton {
                    visible: !model.online && !model.statusUnknown && model.wakeable
                    Layout.fillWidth: true
                    text: pcCard.waking ? qsTr("Будим… (до минуты)") : qsTr("Разбудить")
                    tip: qsTr("Включить компьютер по сети (Wake-on-LAN)")
                    onClicked: {
                        computerModel.wakeComputer(pcCard.pcIndex)
                        pcCard.waking = true
                        wakeTimer.restart()
                    }
                }

                BeamButton {
                    visible: model.online && model.beamServer && !model.paired
                    Layout.fillWidth: true
                    primary: true
                    text: qsTr("Войти")
                    onClicked: {
                        loginDialog.pcIndex = pcCard.pcIndex
                        loginDialog.pcName = pcCard.pcName
                        loginDialog.open()
                    }
                }
            }

            Timer {
                id: wakeTimer
                interval: 60000
                onTriggered: pcCard.waking = false
            }
        }

        Loader {
            id: pcContextMenuLoader
            asynchronous: true
            sourceComponent: NavigableMenu {
                id: pcContextMenu
                initiator: pcContextMenuLoader.parent
                MenuItem {
                    text: qsTr("PC Status: %1").arg(model.online ? qsTr("Online") : qsTr("Offline"))
                    font.bold: true
                    enabled: false
                }
                MenuItem {
                    text: qsTr("Пользователь: %1").arg(model.beamUser)
                    enabled: false
                    visible: model.paired && model.beamUser !== ""
                }
                NavigableMenuItem {
                    text: qsTr("Выйти")
                    onTriggered: computerModel.logoutComputer(index)
                    visible: model.online && model.paired
                }
                NavigableMenuItem {
                    text: qsTr("View All Apps")
                    onTriggered: {
                        var component = Qt.createComponent("AppView.qml")
                        var appView = component.createObject(stackView, {"computerIndex": index, "objectName": model.name, "showHiddenGames": true})
                        stackView.push(appView)
                    }
                    visible: model.online && model.paired
                }
                NavigableMenuItem {
                    text: qsTr("Wake PC")
                    onTriggered: computerModel.wakeComputer(index)
                    visible: !model.online && model.wakeable
                }
                NavigableMenuItem {
                    text: qsTr("Test Network")
                    onTriggered: {
                        computerModel.testConnectionForComputer(index)
                        testConnectionDialog.open()
                    }
                }

                NavigableMenuItem {
                    text: qsTr("Rename PC")
                    onTriggered: {
                        renamePcDialog.pcIndex = index
                        renamePcDialog.originalName = model.name
                        renamePcDialog.open()
                    }
                }
                NavigableMenuItem {
                    text: qsTr("Delete PC")
                    onTriggered: {
                        deletePcDialog.pcIndex = index
                        deletePcDialog.pcName = model.name
                        deletePcDialog.open()
                    }
                }
                NavigableMenuItem {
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
                    openDisplays(index, model.name)
                }
                else if (!model.beamServer) {
                    errorDialog.text = qsTr("%1 не является сервером Beam. Клиент Beam подключается только к серверу Beam.").arg(model.name)
                    errorDialog.helpText = ""
                    errorDialog.open()
                }
                else {
                    loginDialog.pcIndex = index
                    loginDialog.pcName = model.name
                    loginDialog.open()
                }
            } else if (!model.online) {
                // Using open() here because it may be activated by keyboard
                pcContextMenu.open()
            }
        }

        onPressAndHold: {
            // popup() ensures the menu appears under the mouse cursor
            if (pcContextMenu.popup) {
                pcContextMenu.popup()
            }
            else {
                // Qt 5.9 doesn't have popup()
                pcContextMenu.open()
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
            // We must use open() here so the menu is positioned on
            // the ItemDelegate and not where the mouse cursor is
            pcContextMenu.open()
        }

        Keys.onDeletePressed: {
            deletePcDialog.pcIndex = index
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
            Label {
                text: qsTr("Имя пользователя")
                font.bold: true
            }

            TextField {
                id: loginUser
                Layout.fillWidth: true
                Layout.minimumWidth: 300

                Keys.onReturnPressed: loginPassword.forceActiveFocus()
                Keys.onEnterPressed: loginPassword.forceActiveFocus()
            }

            Label {
                text: qsTr("Пароль")
                font.bold: true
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
            Label {
                text: renamePcDialog.label
                font.bold: true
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
