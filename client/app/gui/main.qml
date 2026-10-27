import QtQuick 2.15
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3
import QtQuick.Window 2.2
import QtQuick.Controls.Material 2.2

import ComputerManager 1.0
import AutoUpdateChecker 1.0
import StreamingPreferences 1.0
import SystemProperties 1.0
import SdlGamepadKeyNavigation 1.0

ApplicationWindow {
    // The hidden PiP launcher must never become a second taskbar entry,
    // including transient dialogs before the SDL preview attaches.
    flags: beamPipHelper ? Qt.Tool : Qt.Window
    property bool pollingActive: false

    // Set by SettingsView to force the back operation to pop all
    // pages except the initial view. This is required when doing
    // a retranslate() because AppView breaks for some reason.
    property bool clearOnBack: false

    id: window
    width: 900
    height: 600
    minimumWidth: 640
    minimumHeight: 480

    BeamStyle { id: beamStyle }
    font.family: beamStyle.fontFamily
    Material.theme: beamStyle.dark ? Material.Dark : Material.Light
    Material.accent: beamStyle.accent
    Material.primary: beamStyle.toolbar
    Material.foreground: beamStyle.text
    Material.background: beamStyle.background

    // This function runs prior to creation of the initial StackView item
    function doEarlyInit() {
        SdlGamepadKeyNavigation.enable()
    }

    Component.onCompleted: {
        // Show the window according to the user's preferences
        if (beamPipHelper) {
            window.visible = false
        } else if (SystemProperties.hasDesktopEnvironment) {
            if (StreamingPreferences.uiDisplayMode == StreamingPreferences.UI_MAXIMIZED) {
                window.showMaximized()
            }
            else if (StreamingPreferences.uiDisplayMode == StreamingPreferences.UI_FULLSCREEN) {
                window.showFullScreen()
            }
            else {
                window.show()
            }
        } else {
            window.showFullScreen()
        }
        if (!beamPipHelper) updateCheckTimer.start()

        // Display any modal dialogs for configuration warnings
        if (runConfigChecks) {
            if (SystemProperties.isWow64) {
                wow64Dialog.open()
            }

            // Hardware acceleration and unmapped gamepads are checked asynchronously
            SystemProperties.hasHardwareAccelerationChanged.connect(hasHardwareAccelerationChanged)
            SystemProperties.unmappedGamepadsChanged.connect(hasUnmappedGamepadsChanged)
            SystemProperties.startAsyncLoad()
        }
    }

    Timer {
        id: updateCheckTimer
        interval: 3000
        onTriggered: AutoUpdateChecker.start()
    }

    Timer {
        interval: 60 * 60 * 1000
        repeat: true
        running: window.visible
        onTriggered: AutoUpdateChecker.start()
    }

    function hasHardwareAccelerationChanged() {
        if (!SystemProperties.hasHardwareAcceleration && StreamingPreferences.videoDecoderSelection !== StreamingPreferences.VDS_FORCE_SOFTWARE) {
            if (SystemProperties.isRunningXWayland) {
                xWaylandDialog.open()
            }
            else {
                noHwDecoderDialog.open()
            }
        }
    }

    function hasUnmappedGamepadsChanged() {
        if (SystemProperties.unmappedGamepads) {
            unmappedGamepadDialog.unmappedGamepads = SystemProperties.unmappedGamepads
            unmappedGamepadDialog.open()
        }
    }

    // It would be better to use TextMetrics here, but it always lays out
    // the text slightly more compactly than real Text does in ToolTip,
    // causing unexpected line breaks to be inserted
    Text {
        id: tooltipTextLayoutHelper
        visible: false
        font: ToolTip.toolTip.font
        text: ToolTip.toolTip.text
    }

    // This configures the maximum width of the singleton attached QML ToolTip. If left unconstrained,
    // it will never insert a line break and just extend on forever.

    function goBack() {
        if (clearOnBack) {
            // Pop all items except the first one
            stackView.pop(null)
            clearOnBack = false
        }
        else {
            stackView.pop()
        }
    }

    StackView {
        id: stackView
        anchors.fill: parent
        focus: true

        Component.onCompleted: {
            // Perform our early initialization before constructing
            // the initial view and pushing it to the StackView
            doEarlyInit()
            push(initialView)
        }

        onCurrentItemChanged: {
            // Pause update traffic before the stream takes over the Qt event loop.
            var streaming = currentItem instanceof StreamSegue || currentItem instanceof CliStartStreamSegue
            AutoUpdateChecker.setSessionActive(streaming)
            if (streaming) updateCheckTimer.stop()
            else updateCheckTimer.restart()
            // Ensure focus travels to the next view when going back
            if (currentItem) {
                currentItem.forceActiveFocus()
            }
        }

        Keys.onEscapePressed: {
            if (depth > 1) {
                goBack()
            }
            else {
                quitConfirmationDialog.open()
            }
        }

        Keys.onBackPressed: {
            if (depth > 1) {
                goBack()
            }
            else {
                quitConfirmationDialog.open()
            }
        }

        Keys.onMenuPressed: {
            settingsButton.clicked()
        }

        // This is a keypress we've reserved for letting the
        // SdlGamepadKeyNavigation object tell us to show settings
        // when Menu is consumed by a focused control.
        Keys.onHangupPressed: {
            settingsButton.clicked()
        }
    }

    // This timer keeps us polling for 5 minutes of inactivity
    // to allow the user to work with Moonlight on a second display
    // while dealing with configuration issues. This will ensure
    // machines come online even if the input focus isn't on Moonlight.
    Timer {
        id: inactivityTimer
        interval: 5 * 60000
        onTriggered: {
            if (!active && pollingActive) {
                ComputerManager.stopPollingAsync()
                pollingActive = false
            }
        }
    }

    onVisibleChanged: {
        // When we become invisible while streaming is going on,
        // stop polling immediately.
        if (!visible) {
            inactivityTimer.stop()

            if (pollingActive) {
                ComputerManager.stopPollingAsync()
                pollingActive = false
            }
        }
        else if (active) {
            // When we become visible and active again, start polling
            inactivityTimer.stop()

            // Restart polling if it was stopped
            if (!pollingActive) {
                ComputerManager.startPolling()
                pollingActive = true
            }
        }

        // Poll for gamepad input only when the window is in focus
        SdlGamepadKeyNavigation.notifyWindowFocus(visible && active)
    }

    onActiveChanged: {
        if (active) {
            // Stop the inactivity timer
            inactivityTimer.stop()

            // Restart polling if it was stopped
            if (!pollingActive) {
                ComputerManager.startPolling()
                pollingActive = true
            }
        }
        else {
            // Start the inactivity timer to stop polling
            // if focus does not return within a few minutes.
            inactivityTimer.restart()
        }

        // Poll for gamepad input only when the window is in focus
        SdlGamepadKeyNavigation.notifyWindowFocus(visible && active)
    }

    function navigateTo(url, objectType)
    {
        var existingItem = stackView.find(function(item, index) {
            return item instanceof objectType
        })

        if (existingItem !== null) {
            // Pop to the existing item
            stackView.pop(existingItem)
        }
        else {
            // Create a new item
            stackView.push(url)
        }
    }

    footer: ToolBar {
        visible: beamStyle.swiss && toolBar.showModes
        height: visible ? 30 : 0
        background: Rectangle {
            color: beamStyle.toolbar
            Rectangle { width: parent.width; height: 1; color: beamStyle.border }
        }
        RowLayout {
            anchors.fill: parent; anchors.leftMargin: 20; anchors.rightMargin: 20
            BeamLabel { text: "PROJECT BEAM / DESKTOP"; color: beamStyle.textSecondary; font.family: beamStyle.monoFamily; font.pixelSize: 10; font.letterSpacing: 1 }
            Item { Layout.fillWidth: true }
            BeamLabel { text: SystemProperties.versionString; color: beamStyle.textSecondary; font.family: beamStyle.monoFamily; font.pixelSize: 10 }
        }
    }

    header: ToolBar {
        id: toolBar
        ToolTip.toolTip.contentWidth: Math.min(tooltipTextLayoutHelper.width, 400)
        property bool showModes: stackView.currentItem instanceof PcView || stackView.currentItem instanceof AppView
        property int navigationHeight: beamStyle.swiss ? 64 : 58
        height: showModes ? navigationHeight + modesFlow.height + 12 : navigationHeight
        background: Rectangle {
            color: beamStyle.toolbar
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: beamStyle.toolbarBorder }
        }
        RowLayout {
            id: navigationRow
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.leftMargin: 12; anchors.rightMargin: 12
            height: toolBar.navigationHeight; spacing: 6
            BeamIconButton {
                visible: stackView.depth > 1
                Layout.preferredWidth: 38; Layout.preferredHeight: 38
                iconSource: "qrc:/res/arrow_left.svg"
                onClicked: goBack()
            }
            Row {
                visible: stackView.depth <= 1; spacing: 8
                Image { source: "qrc:/res/moonlight.svg"; width: 26; height: 26; anchors.verticalCenter: parent.verticalCenter }
                BeamLabel { text: beamStyle.swiss ? "BEAM" : "Beam"; color: beamStyle.text; font.pixelSize: beamStyle.swiss ? 24 : 21; font.weight: Font.Medium; font.letterSpacing: beamStyle.swiss ? -0.8 : 0 }
                Rectangle { visible: beamStyle.swiss && window.width >= 1000; width: 1; height: 28; color: beamStyle.border }
                BeamLabel { visible: beamStyle.swiss && window.width >= 1000; text: "PROJECT BEAM"; font.family: beamStyle.monoFamily; font.pixelSize: 10; font.letterSpacing: 1.2; color: beamStyle.textSecondary; anchors.verticalCenter: parent.verticalCenter }
            }
            Item { visible: stackView.currentItem instanceof PcView; Layout.fillWidth: true }
            TextField {
                id: serverSearch
                objectName: "beamServerSearch"
                visible: stackView.currentItem instanceof PcView
                Layout.fillWidth: true; Layout.minimumWidth: 100; Layout.preferredWidth: 320; Layout.maximumWidth: 340
                Layout.preferredHeight: 34
                leftPadding: 32; rightPadding: 36; topPadding: 0; bottomPadding: 0
                topInset: 0; bottomInset: 0; leftInset: 0; rightInset: 0
                verticalAlignment: TextInput.AlignVCenter
                font.pixelSize: 13; color: beamStyle.text
                // Material's floating label escapes a compact custom background.
                // Keep the hint in the same text rectangle, including while focused.
                placeholderText: ""
                BeamLabel {
                    objectName: "beamSearchHint"
                    x: serverSearch.leftPadding; width: serverSearch.availableWidth
                    height: parent.height; verticalAlignment: Text.AlignVCenter
                    text: toolBar.width < 760 ? qsTr("Поиск или ID…") : qsTr("Поиск сервера или ID…")
                    font: serverSearch.font; color: beamStyle.textSecondary
                    visible: serverSearch.length === 0 && serverSearch.preeditText.length === 0
                    elide: Text.ElideRight
                }
                selectByMouse: true; maximumLength: 256
                background: Rectangle {
                    radius: beamStyle.smallRadius; color: beamStyle.background
                    border.width: 1; border.color: serverSearch.activeFocus ? beamStyle.accent : beamStyle.border
                }
                Image { x: 9; anchors.verticalCenter: parent.verticalCenter; width: 17; height: 17; source: beamStyle.icon("qrc:/res/search.svg"); opacity: 0.65 }
                BeamIconButton {
                    anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                    width: 32; height: 32; icon.width: 17; icon.height: 17
                    iconSource: "qrc:/res/ic_add_to_queue_white_48px.svg"
                    Accessible.name: qsTr("Найти компьютеры в LAN и VPN")
                    ToolTip.visible: hovered; ToolTip.text: qsTr("Поиск в LAN и VPN"); ToolTip.delay: 600
                    onClicked: stackView.currentItem.openDiscoveryDialog()
                }
                onTextChanged: if (stackView.currentItem instanceof PcView && stackView.currentItem.search) stackView.currentItem.search(text)
                onAccepted: if (text.trim() !== "") stackView.currentItem.openConnectDialog(text.trim())
                Accessible.name: qsTr("Поиск компьютера по имени, адресу или пользователю. Enter — добавить адрес или Beam ID.")
                Shortcut { sequence: "Ctrl+F"; enabled: serverSearch.visible; onActivated: { serverSearch.forceActiveFocus(); serverSearch.selectAll() } }
                Connections {
                    target: stackView
                    function onCurrentItemChanged() {
                        serverSearch.text = stackView.currentItem && stackView.currentItem.searchText !== undefined ? stackView.currentItem.searchText : ""
                    }
                }
            }
            BeamLabel {
                visible: !(stackView.currentItem instanceof PcView)
                Layout.fillWidth: true; Layout.minimumWidth: 0
                text: stackView.currentItem ? stackView.currentItem.objectName : ""
                color: beamStyle.text; font.pixelSize: 17; font.weight: Font.Medium
                horizontalAlignment: Text.AlignHCenter; elide: Text.ElideRight
            }
            Item { visible: stackView.currentItem instanceof PcView; Layout.fillWidth: true }
            BeamLabel {
                visible: stackView.currentItem instanceof SettingsView
                text: SystemProperties.versionString; color: beamStyle.textSecondary; font.pixelSize: 12
            }
            BeamIconButton {
                id: refreshComputersButton
                objectName: "refreshComputersButton"
                visible: stackView.currentItem instanceof PcView
                Layout.preferredWidth: 38; Layout.preferredHeight: 38
                iconSource: "qrc:/res/refresh.svg"
                working: ComputerManager.refreshing
                enabled: !working && !ComputerManager.discovery.busy
                onClicked: ComputerManager.refreshComputers()
                Accessible.name: qsTr("Обновить список компьютеров")
                ToolTip.visible: hovered; ToolTip.delay: 600
                ToolTip.text: working ? qsTr("Обновляем список и ищем новые устройства…") : qsTr("Обновить список и найти новые компьютеры в локальной сети")
                Shortcut { sequences: [StandardKey.Refresh]; enabled: refreshComputersButton.visible && refreshComputersButton.enabled; onActivated: refreshComputersButton.clicked() }
            }
            BeamIconButton {
                id: addPcButton
                visible: stackView.currentItem instanceof PcView
                Layout.preferredWidth: 38; Layout.preferredHeight: 38
                iconSource: "qrc:/res/ic_add_to_queue_white_48px.svg"
                onClicked: stackView.currentItem.openConnectDialog()
                ToolTip.visible: hovered; ToolTip.text: qsTr("Добавить сервер"); ToolTip.delay: 600
                Shortcut { sequences: [StandardKey.New]; onActivated: addPcButton.clicked() }
            }
            BeamIconButton {
                visible: AutoUpdateChecker.available
                Layout.preferredWidth: 38; Layout.preferredHeight: 38
                iconSource: "qrc:/res/update.svg"
                onClicked: {
                    navigateTo("qrc:/gui/SettingsView.qml", SettingsView)
                    stackView.currentItem.selectSection(5)
                }
                ToolTip.visible: hovered; ToolTip.text: qsTr("Доступно обновление Beam"); ToolTip.delay: 600
            }
            BeamIconButton {
                id: settingsButton
                Layout.preferredWidth: 38; Layout.preferredHeight: 38
                iconSource: "qrc:/res/settings.svg"
                onClicked: navigateTo("qrc:/gui/SettingsView.qml", SettingsView)
                ToolTip.visible: hovered; ToolTip.text: qsTr("Настройки"); ToolTip.delay: 600
                Shortcut { sequences: [StandardKey.Preferences]; onActivated: settingsButton.clicked() }
            }
        }
        Flow {
            id: modesFlow
            objectName: "beamModesFlow"
            visible: toolBar.showModes
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: navigationRow.bottom
            anchors.leftMargin: 12; anchors.rightMargin: 12; spacing: 6
            Row {
                id: beamModeSwitch
                height: 34; spacing: 2
                Repeater {
                    model: [
                        { mode: StreamingPreferences.BM_FULL, text: qsTr("Полный захват"), icon: "qrc:/res/ic_videogame_asset_white_48px.svg" },
                        { mode: StreamingPreferences.BM_WORK, text: qsTr("Рабочий"), icon: "qrc:/res/desktop_windows-48px.svg" }
                    ]
                    delegate: AbstractButton {
                        id: modeButton
                        property bool current: StreamingPreferences.beamMode === modelData.mode
                        implicitHeight: 34; implicitWidth: modeLabel.implicitWidth + 42; hoverEnabled: true
                        leftPadding: 8; rightPadding: 8
                        onClicked: StreamingPreferences.beamMode = modelData.mode
                        background: Rectangle {
                            radius: beamStyle.smallRadius; color: modeButton.current ? beamStyle.primary : modeButton.hovered ? beamStyle.surfaceHover : beamStyle.surface
                            border.width: 1; border.color: modeButton.visualFocus ? beamStyle.accentHover : modeButton.current ? beamStyle.primary : beamStyle.border
                        }
                        contentItem: Row {
                            spacing: 6
                            Image { width: 17; height: 17; source: beamStyle.icon(modelData.icon, modeButton.current); sourceSize.width: 17; sourceSize.height: 17; anchors.verticalCenter: parent.verticalCenter }
                            BeamLabel {
                                id: modeLabel; text: modelData.text; font.pixelSize: 12; font.weight: Font.Medium
                                color: modeButton.current ? beamStyle.primaryText : beamStyle.text
                                anchors.verticalCenter: parent.verticalCenter
                            }
                        }
                        ToolTip.visible: hovered; ToolTip.delay: 600
                        ToolTip.text: qsTr("У каждого режима свои настройки разрешения и FPS. Настройки открываются кнопкой справа вверху.")
                    }
                }
            }
            Item {
                objectName: "beamModesDivider"
                width: 12; height: 34
                Rectangle { anchors.centerIn: parent; width: 1; height: 22; color: beamStyle.monitorBorder }
            }
            BeamFeatureButton {
                id: viewOnlyCheckBox
                iconSource: "qrc:/res/beam-eye.svg"
                offIconSource: "qrc:/res/beam-control.svg"
                text: toolBar.width < 760 ? qsTr("Просмотр") : qsTr("Только просмотр")
                font.pixelSize: 12; checked: StreamingPreferences.beamViewOnly
                onToggled: { StreamingPreferences.beamViewOnly = checked; StreamingPreferences.save() }
                hint: qsTr("Подключаться без управления. Во время сеанса: Ctrl+Alt+Shift+O")
            }
            BeamFeatureButton {
                id: stretchSwitch
                iconSource: "qrc:/res/beam-expand.svg"
                offIconSource: "qrc:/res/beam-contain.svg"
                text: toolBar.width < 760 ? qsTr("Растянуть") : qsTr("Во весь экран")
                font.pixelSize: 12
                checked: StreamingPreferences.beamStretch
                onToggled: { StreamingPreferences.beamStretch = checked; StreamingPreferences.save() }
                hint: qsTr("Изображение заполняет окно сеанса без чёрных полос. Пропорции могут измениться; применяется при следующем подключении.")
            }
            BeamFeatureButton {
                id: beamPipSwitch
                iconSource: "qrc:/res/beam-pip.svg"
                offIconSource: "qrc:/res/beam-pip-off.svg"
                objectName: "beamPipSwitch"
                text: "BeamPiP"; font.pixelSize: 12
                checked: StreamingPreferences.beamPip
                onToggled: { StreamingPreferences.beamPip = checked; StreamingPreferences.save() }
                hint: qsTr("При подключении к физическому экрану открыть второй монитор в миниатюре. Нужны два доступных физических монитора и новый сервер. Во время сеанса: меню Beam → BeamPiP.")
            }
            BeamFeatureButton {
                id: beamStartAudioSwitch
                iconSource: "qrc:/res/beam-sound.svg"
                offIconSource: "qrc:/res/beam-sound-off.svg"
                objectName: "beamStartAudioSwitch"
                text: qsTr("Звук"); font.pixelSize: 12
                checked: StreamingPreferences.beamStartAudio
                onToggled: { StreamingPreferences.beamStartAudio = checked; StreamingPreferences.save() }
                hint: qsTr("Начинать основной сеанс со звуком или без звука. Во время сеанса звук можно переключить через меню Beam. Миниатюра и дополнительные окна всегда без звука.")
            }
            BeamStreamParameters {
                objectName: "beamStreamParameters"
                onSettingsRequested: {
                    navigateTo("qrc:/gui/SettingsView.qml", SettingsView)
                    if (stackView.currentItem.selectSection) stackView.currentItem.selectSection(0)
                }
            }
        }
    }

    ErrorMessageDialog {
        id: noHwDecoderDialog
        text: qsTr("No functioning hardware accelerated video decoder was detected by Moonlight. " +
                   "Your streaming performance may be severely degraded in this configuration.")
        helpText: qsTr("Click the Help button for more information on solving this problem.")
        helpUrl: "https://github.com/moonlight-stream/moonlight-docs/wiki/Fixing-Hardware-Decoding-Problems"
    }

    ErrorMessageDialog {
        id: xWaylandDialog
        text: qsTr("Hardware acceleration doesn't work on XWayland. Continuing on XWayland may result in poor streaming performance. " +
                   "Try running with QT_QPA_PLATFORM=wayland or switch to X11.")
        helpText: qsTr("Click the Help button for more information.")
        helpUrl: "https://github.com/moonlight-stream/moonlight-docs/wiki/Fixing-Hardware-Decoding-Problems"
    }

    NavigableMessageDialog {
        id: wow64Dialog
        standardButtons: Dialog.Ok | Dialog.Cancel
        text: qsTr("This version of Moonlight isn't optimized for your PC. Please download the '%1' version of Moonlight for the best streaming performance.").arg(SystemProperties.friendlyNativeArchName)
        onAccepted: {
            Qt.openUrlExternally("https://github.com/moonlight-stream/moonlight-qt/releases");
        }
    }

    ErrorMessageDialog {
        id: unmappedGamepadDialog
        property string unmappedGamepads : ""
        text: qsTr("Moonlight detected gamepads without a mapping:") + "\n" + unmappedGamepads
        helpTextSeparator: "\n\n"
        helpText: qsTr("Click the Help button for information on how to map your gamepads.")
        helpUrl: "https://github.com/moonlight-stream/moonlight-docs/wiki/Gamepad-Mapping"
    }

    // This dialog appears when quitting via keyboard or gamepad button
    NavigableMessageDialog {
        id: quitConfirmationDialog
        standardButtons: Dialog.Yes | Dialog.No
        text: qsTr("Are you sure you want to quit?")
        // For keyboard/gamepad navigation
        onAccepted: Qt.quit()
    }

    // HACK: This belongs in StreamSegue but keeping a dialog around after the parent
    // dies can trigger bugs in Qt 5.12 that cause the app to crash. For now, we will
    // host this dialog in a QML component that is never destroyed.
    //
    // To repro: Start a stream, cut the network connection to trigger the "Connection
    // terminated" dialog, wait until the app grid times out back to the PC grid, then
    // try to dismiss the dialog.
    ErrorMessageDialog {
        id: streamSegueErrorDialog

        property bool quitAfter: false

        onClosed: {
            if (quitAfter) {
                Qt.quit()
            }

            // StreamSegue assumes its dialog will be re-created each time we
            // start streaming, so fake it by wiping out the text each time.
            text = ""
        }
    }

    NavigableDialog {
        id: addPcDialog
        property string label: qsTr("Enter the IP address of your host PC:")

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
                ComputerManager.addNewHostManually(editText.text.trim())
            }
        }

        ColumnLayout {
            BeamLabel {
                text: addPcDialog.label
                font.weight: Font.Medium
            }

            TextField {
                id: editText
                Layout.fillWidth: true
                focus: true

                Keys.onReturnPressed: {
                    addPcDialog.accept()
                }

                Keys.onEnterPressed: {
                    addPcDialog.accept()
                }
            }
        }
    }
}
