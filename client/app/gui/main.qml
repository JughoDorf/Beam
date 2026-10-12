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

    // This function runs prior to creation of the initial StackView item
    function doEarlyInit() {
        // Beam: the dark neutral background of BeamStyle
        Material.background = beamStyle.background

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

    header: ToolBar {
        id: toolBar
        ToolTip.toolTip.contentWidth: Math.min(tooltipTextLayoutHelper.width, 400)
        property bool showModes: stackView.currentItem instanceof PcView || stackView.currentItem instanceof AppView
        height: showModes ? 48 + modesFlow.height + 4 : 48
        background: Rectangle {
            color: beamStyle.toolbar
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: beamStyle.toolbarBorder }
        }
        RowLayout {
            id: navigationRow
            anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
            anchors.leftMargin: 12; anchors.rightMargin: 12
            height: 48; spacing: 8
            BeamIconButton {
                visible: stackView.depth > 1
                Layout.preferredWidth: 38; Layout.preferredHeight: 38
                iconSource: "qrc:/res/arrow_left.svg"
                onClicked: goBack()
            }
            Row {
                visible: stackView.depth <= 1; spacing: 8
                Image { source: "qrc:/res/moonlight.svg"; width: 26; height: 26 }
                Label { text: "Beam"; color: beamStyle.text; font.pixelSize: 19; font.bold: true }
            }
            Label {
                Layout.fillWidth: true; Layout.minimumWidth: 0
                text: stackView.currentItem ? stackView.currentItem.objectName : ""
                color: beamStyle.text; font.pixelSize: 17; font.bold: true
                horizontalAlignment: Text.AlignHCenter; elide: Text.ElideRight
            }
            Label {
                visible: stackView.currentItem instanceof SettingsView
                text: SystemProperties.versionString; color: beamStyle.textSecondary; font.pixelSize: 12
            }
            BeamIconButton {
                visible: stackView.currentItem instanceof PcView
                Layout.preferredWidth: 38; Layout.preferredHeight: 38
                iconSource: "qrc:/res/search.svg"
                onClicked: stackView.currentItem.openDiscoveryDialog()
                ToolTip.visible: hovered; ToolTip.text: qsTr("Поиск в LAN и VPN"); ToolTip.delay: 600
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
            anchors.leftMargin: 12; anchors.rightMargin: 12; spacing: 8
            Row {
                id: beamModeSwitch
                height: 34; spacing: 2
                Repeater {
                    model: [
                        { mode: StreamingPreferences.BM_FULL, text: qsTr("Полный захват") },
                        { mode: StreamingPreferences.BM_WORK, text: qsTr("Рабочий") }
                    ]
                    delegate: AbstractButton {
                        id: modeButton
                        property bool current: StreamingPreferences.beamMode === modelData.mode
                        implicitHeight: 34; implicitWidth: modeLabel.implicitWidth + 20; hoverEnabled: true
                        onClicked: StreamingPreferences.beamMode = modelData.mode
                        background: Rectangle {
                            radius: 9; color: modeButton.current ? beamStyle.accent : modeButton.hovered ? beamStyle.surfaceHover : beamStyle.surface
                            border.width: 1; border.color: modeButton.activeFocus ? beamStyle.accentHover : modeButton.current ? beamStyle.accent : beamStyle.border
                        }
                        contentItem: Label {
                            id: modeLabel; text: modelData.text; font.pixelSize: 12; font.bold: modeButton.current
                            color: modeButton.current ? "white" : beamStyle.text
                            horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                        }
                        ToolTip.visible: hovered; ToolTip.delay: 600
                        ToolTip.text: qsTr("У каждого режима свои настройки разрешения и FPS. Настройки открываются кнопкой справа вверху.")
                    }
                }
            }
            BeamFeatureButton {
                id: viewOnlyCheckBox
                text: toolBar.width < 760 ? qsTr("Просмотр") : qsTr("Только просмотр")
                font.pixelSize: 12; checked: StreamingPreferences.beamViewOnly
                onToggled: { StreamingPreferences.beamViewOnly = checked; StreamingPreferences.save() }
                hint: qsTr("Подключаться без управления. Во время сеанса: Ctrl+Alt+Shift+O")
            }
            BeamFeatureButton {
                id: stretchSwitch
                text: toolBar.width < 760 ? qsTr("Растянуть") : qsTr("Растянуть на весь экран")
                font.pixelSize: 12
                checked: StreamingPreferences.beamStretch
                onToggled: { StreamingPreferences.beamStretch = checked; StreamingPreferences.save() }
                hint: qsTr("Изображение заполняет окно сеанса без чёрных полос. Пропорции могут измениться; применяется при следующем подключении.")
            }
            BeamFeatureButton {
                id: beamPipSwitch
                objectName: "beamPipSwitch"
                text: "BeamPiP"; font.pixelSize: 12
                checked: StreamingPreferences.beamPip
                onToggled: { StreamingPreferences.beamPip = checked; StreamingPreferences.save() }
                hint: qsTr("При подключении к физическому экрану открыть второй монитор в миниатюре. Нужны два доступных физических монитора и новый сервер. Во время сеанса: меню Beam → BeamPiP.")
            }
            BeamFeatureButton {
                id: beamStartAudioSwitch
                objectName: "beamStartAudioSwitch"
                text: qsTr("Звук"); font.pixelSize: 12
                checked: StreamingPreferences.beamStartAudio
                onToggled: { StreamingPreferences.beamStartAudio = checked; StreamingPreferences.save() }
                hint: qsTr("Начинать основной сеанс со звуком или без звука. Во время сеанса звук можно переключить через меню Beam. Миниатюра и дополнительные окна всегда без звука.")
            }
            Label {
                height: 34; verticalAlignment: Text.AlignVCenter
                // Flow wraps this summary instead of hiding the selected stream settings.
                text: StreamingPreferences.width + " × " + StreamingPreferences.height + " · " + StreamingPreferences.fps + " FPS"
                color: beamStyle.accentText; font.pixelSize: 12
                ToolTip.visible: modeInfoHover.hovered; ToolTip.delay: 600
                ToolTip.text: qsTr("Параметры следующего подключения в выбранном режиме. Статистика работающего потока: Ctrl+Alt+Shift+S.")
                HoverHandler { id: modeInfoHover }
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
            Label {
                text: addPcDialog.label
                font.bold: true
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
