import QtQuick 2.15
import QtQuick.Controls 2.5
import QtQuick.Layouts 1.3
import QtQuick.Window 2.2

import StreamingPreferences 1.0
import ComputerManager 1.0
import SdlGamepadKeyNavigation 1.0
import SystemProperties 1.0
import AutoUpdateChecker 1.0

Item {
    id: settingsPage
    objectName: qsTr("Settings")
    property bool narrowLayout: width < 800
    property int sectionIndex: 0
    readonly property var sections: [
        { title: qsTr("Видео"), icon: "desktop_windows-48px.svg", description: qsTr("Разрешение, частота кадров и качество изображения"), page: videoPage },
        { title: qsTr("Звук"), icon: "beam-sound.svg", description: qsTr("Каналы и воспроизведение звука"), page: audioPage },
        { title: qsTr("Управление"), icon: "beam-control.svg", description: qsTr("Мышь, клавиатура, касания и геймпады"), page: inputPage },
        { title: qsTr("Сеанс"), icon: "beam-pip.svg", description: qsTr("BeamPiP, растяжение и поведение сеанса"), page: sessionPage },
        { title: qsTr("Оверлей"), icon: "settings.svg", description: qsTr("Режим показа панели Beam и инструменты рисования"), page: overlayPage },
        { title: qsTr("Сеть и интернет"), icon: "ic_add_to_queue_white_48px.svg", description: qsTr("Beam Connect и обнаружение компьютеров"), page: networkPage },
        { title: qsTr("Приложение"), icon: "settings.svg", description: qsTr("Язык, окно клиента и уведомления"), page: applicationPage }
    ]
    signal languageChanged()
    BeamStyle { id: settingsStyle }

    function drawingHex(value) { return "#" + ("000000" + Number(value).toString(16)).slice(-6) }

    function selectSection(index) {
        if (index < 0 || index >= sections.length || sectionIndex === index) return
        autoScrollAnimation.stop()
        sectionIndex = index
        sectionScroll.contentY = 0
    }

    function focusFirstControl() {
        if (sectionLoader.item && sectionLoader.item.firstControl)
            sectionLoader.item.firstControl.forceActiveFocus(Qt.TabFocus)
    }

    component SettingsLabel: BeamLabel {
        font.pixelSize: 13
        color: font.pixelSize <= 12 ? settingsStyle.textSecondary : settingsStyle.text
        wrapMode: Text.WordWrap
    }

    component SettingsCheckBox: CheckBox {
        id: check
        width: parent.width
        implicitHeight: Math.max(38, implicitContentHeight + 12)
        leftPadding: 8; rightPadding: 8; topPadding: 6; bottomPadding: 6
        spacing: 14
        font.pixelSize: 13
        hoverEnabled: true; activeFocusOnTab: true
        opacity: enabled ? 1 : 0.45
        background: Rectangle {
            radius: settingsStyle.smallRadius
            color: check.hovered ? settingsStyle.surfaceHover : "transparent"
            border.width: check.visualFocus ? 1 : 0
            border.color: settingsStyle.accent
        }
        indicator: Rectangle {
            implicitWidth: 34; implicitHeight: 20
            x: check.width - width - check.rightPadding; y: (check.height-height)/2
            radius: settingsStyle.smallRadius
            color: check.checked ? settingsStyle.primary : settingsStyle.border
            Rectangle {
                width: 14; height: 14; radius: settingsStyle.smallRadius; y: 3
                x: check.checked ? 17 : 3
                color: check.checked ? settingsStyle.primaryText : settingsStyle.textSecondary
                Behavior on x { NumberAnimation { duration: 90 } }
            }
        }
        contentItem: BeamLabel {
            text: check.text; font: check.font
            color: settingsStyle.text
            rightPadding: check.indicator.width + check.spacing
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.WordWrap
        }
    }

    component SettingsSlider: Slider {
        id: range
        implicitHeight: 36
        leftPadding: 8; rightPadding: 8
        background: Rectangle {
            x: range.leftPadding; y: (range.height-height)/2
            width: range.availableWidth; height: 4; radius: 2
            color: settingsStyle.border
            Rectangle { width: range.visualPosition * parent.width; height: parent.height; radius: 2; color: settingsStyle.accent }
        }
        handle: Rectangle {
            width: 16; height: 16; radius: 8
            x: range.leftPadding + range.visualPosition * (range.availableWidth-width)
            y: (range.height-height)/2
            color: range.pressed || range.hovered ? settingsStyle.accentHover : settingsStyle.accent
            border.width: range.visualFocus ? 2 : 0; border.color: settingsStyle.text
        }
    }

    function isChildOfSection(item) {
        while (item) {
            if (item === sectionLoader) return true
            item = item.parent
        }
        return false
    }

    Window.onActiveFocusItemChanged: {
        var item = Window.activeFocusItem
        if (!item || !isChildOfSection(item)) return
        var pos = item.mapToItem(sectionScroll.contentItem, 0, 0)
        var margin = Math.min(32, sectionScroll.height / 4)
        var target = sectionScroll.contentY
        if (pos.y - margin < target) target = pos.y - margin
        else if (pos.y + item.height + margin > target + sectionScroll.height)
            target = pos.y + item.height + margin - sectionScroll.height
        target = Math.max(0, Math.min(target, Math.max(0, sectionScroll.contentHeight - sectionScroll.height)))
        if (target !== sectionScroll.contentY) {
            autoScrollAnimation.from = sectionScroll.contentY
            autoScrollAnimation.to = target
            autoScrollAnimation.start()
        }
    }

    StackView.onActivated: {
        SdlGamepadKeyNavigation.setUiNavMode(true)
        if (SdlGamepadKeyNavigation.getConnectedGamepads() > 0) focusFirstControl()
    }
    StackView.onDeactivating: {
        SdlGamepadKeyNavigation.setUiNavMode(false)
        StreamingPreferences.save()
    }
    Component.onDestruction: StreamingPreferences.save()

    ColumnLayout {
        anchors.top: parent.top; anchors.bottom: parent.bottom
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.margins: 12
        width: Math.max(0, Math.min(1080, parent.width - 24))
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            BeamLabel { text: qsTr("Профиль"); font.pixelSize: 12; color: settingsStyle.textSecondary }
            BeamLabel {
                objectName: "settingsProfileBadge"
                text: StreamingPreferences.beamMode === StreamingPreferences.BM_FULL ? qsTr("Полный захват") : qsTr("Рабочий")
                font.pixelSize: 12; font.weight: Font.DemiBold
                color: settingsStyle.accentText
                leftPadding: 9; rightPadding: 9; topPadding: 5; bottomPadding: 5
                background: Rectangle { radius: settingsStyle.smallRadius; color: settingsStyle.accentSoft }
            }
            BeamIconButton {
                Layout.preferredWidth: 26; Layout.preferredHeight: 26
                iconSource: "qrc:/res/question_mark.svg"; icon.width: 16; icon.height: 16
                Accessible.name: qsTr("О профилях настроек")
                ToolTip.visible: hovered; ToolTip.delay: 500
                ToolTip.text: qsTr("Видео, звук и управление сохраняются отдельно для каждого профиля. Параметры интерфейса сеанса и приложения общие.")
            }
            Item { Layout.fillWidth: true }
            BeamLabel {
                visible: settingsPage.width >= 760
                text: qsTr("Изменения сохраняются автоматически")
                color: settingsStyle.textSecondary; font.pixelSize: 11
            }
        }
        BeamSettingsComboBox {
            id: sectionPicker
            objectName: "sectionPicker"
            Layout.fillWidth: true
            visible: settingsPage.narrowLayout
            model: settingsPage.sections
            textRole: "title"
            currentIndex: settingsPage.sectionIndex
            onActivated: settingsPage.selectSection(currentIndex)
            Accessible.name: qsTr("Раздел настроек")
        }
        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 14

            ListView {
                id: sectionNavigation
                objectName: "sectionNavigation"
                Layout.preferredWidth: 170
                Layout.fillHeight: true
                visible: !settingsPage.narrowLayout
                clip: true
                spacing: 4
                model: settingsPage.sections
                currentIndex: settingsPage.sectionIndex
                delegate: ItemDelegate {
                    id: sectionDelegate
                    width: sectionNavigation.width
                    height: 38
                    leftPadding: 10; rightPadding: 10
                    text: modelData.title
                    highlighted: index === settingsPage.sectionIndex
                    onClicked: settingsPage.selectSection(index)
                    background: Rectangle {
                        radius: settingsStyle.smallRadius
                        color: sectionDelegate.highlighted ? settingsStyle.accentSoft : (sectionDelegate.hovered ? settingsStyle.surfaceHover : "transparent")
                        border.width: sectionDelegate.visualFocus ? 1 : 0; border.color: settingsStyle.accent
                    }
                    contentItem: Row {
                        spacing: 9
                        Image {
                            width: 16; height: 16; source: settingsStyle.icon("qrc:/res/" + modelData.icon)
                            anchors.verticalCenter: parent.verticalCenter
                            opacity: sectionDelegate.highlighted ? 1 : 0.6
                        }
                        BeamLabel {
                            text: sectionDelegate.text
                            color: sectionDelegate.highlighted ? settingsStyle.accentText : settingsStyle.text
                            font.pixelSize: 13; font.weight: sectionDelegate.highlighted ? Font.Medium : Font.Normal
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 8
                BeamLabel {
                    Layout.fillWidth: true
                    visible: !settingsPage.narrowLayout
                    text: settingsPage.sections[settingsPage.sectionIndex].title
                    color: settingsStyle.text
                    font.pixelSize: settingsStyle.swiss ? 28 : 19
                    font.weight: Font.DemiBold
                }
                BeamLabel {
                    Layout.fillWidth: true
                    text: settingsPage.sections[settingsPage.sectionIndex].description
                    color: settingsStyle.textSecondary
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }
                Flickable {
                    id: sectionScroll
                    objectName: "sectionScroll"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    contentWidth: width
                    contentHeight: sectionLoader.height + 12
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                    NumberAnimation on contentY { id: autoScrollAnimation; duration: 100 }
                    Loader {
                        id: sectionLoader
                        objectName: "sectionLoader"
                        width: Math.max(0, Math.min(760, sectionScroll.width - 12))
                        sourceComponent: settingsPage.sections[settingsPage.sectionIndex].page
                    }
                }
            }
        }
    }

    Component {
        id: videoPage
        Column {
            property Item firstControl: resolutionComboBox
            spacing: 12
            BeamSettingsGroup {
                id: basicSettingsGroupBox
                objectName: "basicSettingsGroupBox"
                width: parent.width
                title: qsTr("Качество потока")
                font.pixelSize: 13

                Column {
                    anchors.fill: parent
                    spacing: 8

                    SettingsLabel {
                        width: parent.width
                        font.pixelSize: 12
                        text: qsTr("Разрешение и FPS применяются при следующем подключении.")
                    }

                    Grid {
                        width: parent.width
                        columns: width >= 420 ? 2 : 1
                        columnSpacing: 10; rowSpacing: 10
                        Column {
                            width: (parent.width - (parent.columns-1)*parent.columnSpacing) / parent.columns
                            spacing: 6
                            SettingsLabel { text: qsTr("Разрешение"); font.weight: Font.DemiBold }
                            BeamSettingsComboBox {
                                width: parent.width
                                property int lastIndexValue

                                function addDetectedResolution(friendlyNamePrefix, rect) {
                                    var indexToAdd = 0
                                    for (var j = 0; j < resolutionComboBox.count; j++) {
                                        var existing_width = parseInt(resolutionListModel.get(j).video_width);
                                        var existing_height = parseInt(resolutionListModel.get(j).video_height);

                                        if (rect.width === existing_width && rect.height === existing_height) {
                                            // Duplicate entry, skip
                                            indexToAdd = -1
                                            break
                                        }
                                        else if (rect.width * rect.height > existing_width * existing_height) {
                                            // Candidate entrypoint after this entry
                                            indexToAdd = j + 1
                                        }
                                    }

                                    // Insert this display's resolution if it's not a duplicate
                                    if (indexToAdd >= 0) {
                                        resolutionListModel.insert(indexToAdd,
                                                                   {
                                                                       "text": friendlyNamePrefix+" ("+rect.width+"x"+rect.height+")",
                                                                       "video_width": ""+rect.width,
                                                                       "video_height": ""+rect.height,
                                                                       "is_custom": false
                                                                   })
                                    }
                                }

                                // ignore setting the index at first, and actually set it when the component is loaded
                                Component.onCompleted: {
                                    // Refresh display data before using it to build the list
                                    SystemProperties.refreshDisplays()

                                    // Add native and safe area resolutions for all attached displays
                                    var done = false
                                    for (var displayIndex = 0; !done; displayIndex++) {
                                        var screenRect = SystemProperties.getNativeResolution(displayIndex);
                                        var safeAreaRect = SystemProperties.getSafeAreaResolution(displayIndex);

                                        if (screenRect.width === 0) {
                                            // Exceeded max count of displays
                                            done = true
                                            break
                                        }

                                        addDetectedResolution(qsTr("Native"), screenRect)
                                        addDetectedResolution(qsTr("Native (Excluding Notch)"), safeAreaRect)
                                    }

                                    // Prune resolutions that are over the decoder's maximum
                                    var max_pixels = SystemProperties.maximumResolution.width * SystemProperties.maximumResolution.height;
                                    if (max_pixels > 0) {
                                        for (var j = 0; j < resolutionComboBox.count; j++) {
                                            var existing_width = parseInt(resolutionListModel.get(j).video_width);
                                            var existing_height = parseInt(resolutionListModel.get(j).video_height);

                                            if (existing_width * existing_height > max_pixels) {
                                                resolutionListModel.remove(j)
                                                j--
                                            }
                                        }
                                    }

                                    // load the saved width/height, and iterate through the ComboBox until a match is found
                                    // and set it to that index.
                                    var saved_width = StreamingPreferences.width
                                    var saved_height = StreamingPreferences.height
                                    var index_set = false
                                    for (var i = 0; i < resolutionListModel.count; i++) {
                                        var el_width = parseInt(resolutionListModel.get(i).video_width);
                                        var el_height = parseInt(resolutionListModel.get(i).video_height);

                                        if (saved_width === el_width && saved_height === el_height) {
                                            currentIndex = i
                                            index_set = true
                                            break
                                        }
                                    }

                                    if (!index_set) {
                                        // We did not find a match. This must be a custom resolution.
                                        resolutionListModel.append({
                                                                       "text": qsTr("Custom")+" ("+StreamingPreferences.width+"x"+StreamingPreferences.height+")",
                                                                       "video_width": ""+StreamingPreferences.width,
                                                                       "video_height": ""+StreamingPreferences.height,
                                                                       "is_custom": true
                                                                   })
                                        currentIndex = resolutionListModel.count - 1
                                    }
                                    else {
                                        resolutionListModel.append({
                                                                       "text": qsTr("Custom"),
                                                                       "video_width": "",
                                                                       "video_height": "",
                                                                       "is_custom": true
                                                                   })
                                    }

                                    // Since we don't call activate() here, we need to trigger
                                    // width calculation manually
                                    recalculateWidth()

                                    lastIndexValue = currentIndex
                                }

                                id: resolutionComboBox
                                objectName: "resolutionComboBox"
                                displayText: {
                                    if (currentIndex < 0 || currentIndex >= resolutionListModel.count) return ""
                                    var size = resolutionListModel.get(currentIndex)
                                    return size.video_width + " × " + size.video_height
                                }
                                textRole: "text"
                                model: ListModel {
                                    id: resolutionListModel
                                    objectName: "resolutionListModel"
                                    // Other elements may be added at runtime
                                    // based on attached display resolution
                                    ListElement {
                                        text: qsTr("720p")
                                        video_width: "1280"
                                        video_height: "720"
                                        is_custom: false
                                    }
                                    ListElement {
                                        text: qsTr("1080p")
                                        video_width: "1920"
                                        video_height: "1080"
                                        is_custom: false
                                    }
                                    ListElement {
                                        text: qsTr("1440p")
                                        video_width: "2560"
                                        video_height: "1440"
                                        is_custom: false
                                    }
                                    ListElement {
                                        text: qsTr("4K")
                                        video_width: "3840"
                                        video_height: "2160"
                                        is_custom: false
                                    }
                                }

                                function updateBitrateForSelection() {
                                    var selectedWidth = parseInt(resolutionListModel.get(currentIndex).video_width)
                                    var selectedHeight = parseInt(resolutionListModel.get(currentIndex).video_height)

                                    // Only modify the bitrate if the values actually changed
                                    if (StreamingPreferences.width !== selectedWidth || StreamingPreferences.height !== selectedHeight) {
                                        StreamingPreferences.width = selectedWidth
                                        StreamingPreferences.height = selectedHeight

                                        if (StreamingPreferences.autoAdjustBitrate) {
                                            StreamingPreferences.bitrateKbps = StreamingPreferences.getDefaultBitrate(StreamingPreferences.width,
                                                                                                                      StreamingPreferences.height,
                                                                                                                      StreamingPreferences.fps,
                                                                                                                      StreamingPreferences.enableYUV444);
                                            slider.value = StreamingPreferences.bitrateKbps
                                        }
                                    }

                                    lastIndexValue = currentIndex
                                }

                                // ::onActivated must be used, as it only listens for when the index is changed by a human
                                onActivated : {
                                    if (resolutionListModel.get(currentIndex).is_custom) {
                                        customResolutionDialog.open()
                                    }
                                    else {
                                        updateBitrateForSelection()
                                    }
                                }

                                NavigableDialog {
                                    id: customResolutionDialog
                                    objectName: "customResolutionDialog"
                                    standardButtons: Dialog.Ok | Dialog.Cancel
                                    onOpened: {
                                        // Force keyboard focus on the textbox so keyboard navigation works
                                        widthField.forceActiveFocus()

                                        // standardButton() was added in Qt 5.10, so we must check for it first
                                        if (customResolutionDialog.standardButton) {
                                            customResolutionDialog.standardButton(Dialog.Ok).enabled = customResolutionDialog.isInputValid()
                                        }
                                    }

                                    onClosed: {
                                        widthField.clear()
                                        heightField.clear()
                                    }

                                    onRejected: {
                                        resolutionComboBox.currentIndex = resolutionComboBox.lastIndexValue
                                    }

                                    function isInputValid() {
                                        // If we have text in either textbox that isn't valid,
                                        // reject the input.
                                        if ((!widthField.acceptableInput && widthField.text) ||
                                                (!heightField.acceptableInput && heightField.text)) {
                                            return false
                                        }

                                        // The textboxes need to have text or placeholder text
                                        if ((!widthField.text && !widthField.placeholderText) ||
                                                (!heightField.text && !heightField.placeholderText)) {
                                            return false
                                        }

                                        return true
                                    }

                                    onAccepted: {
                                        // Reject if there's invalid input
                                        if (!isInputValid()) {
                                            reject()
                                            return
                                        }

                                        var width = widthField.text ? widthField.text : widthField.placeholderText
                                        var height = heightField.text ? heightField.text : heightField.placeholderText

                                        // Find and update the custom entry
                                        for (var i = 0; i < resolutionListModel.count; i++) {
                                            if (resolutionListModel.get(i).is_custom) {
                                                resolutionListModel.setProperty(i, "video_width", width)
                                                resolutionListModel.setProperty(i, "video_height", height)
                                                resolutionListModel.setProperty(i, "text", "Custom ("+width+"x"+height+")")

                                                // Now update the bitrate using the custom resolution
                                                resolutionComboBox.currentIndex = i
                                                resolutionComboBox.updateBitrateForSelection()

                                                // Update the combobox width too
                                                resolutionComboBox.recalculateWidth()
                                                break
                                            }
                                        }
                                    }

                                    ColumnLayout {
                                        SettingsLabel {
                                            text: qsTr("Custom resolutions are not officially supported by GeForce Experience, so it will not set your host display resolution. You will need to set it manually while in game.") + "\n\n" +
                                                  qsTr("Resolutions that are not supported by your client or host PC may cause streaming errors.") + "\n"
                                            wrapMode: Label.WordWrap
                                            Layout.maximumWidth: 300
                                        }

                                        SettingsLabel {
                                            text: qsTr("Enter a custom resolution:")
                                            font.weight: Font.DemiBold
                                        }

                                        RowLayout {
                                            TextField {
                                                id: widthField
                                                objectName: "widthField"
                                                maximumLength: 5
                                                inputMethodHints: Qt.ImhDigitsOnly
                                                placeholderText: resolutionListModel.get(resolutionComboBox.currentIndex).video_width
                                                validator: IntValidator{bottom:256; top:8192}
                                                focus: true

                                                onTextChanged: {
                                                    // standardButton() was added in Qt 5.10, so we must check for it first
                                                    if (customResolutionDialog.standardButton) {
                                                        customResolutionDialog.standardButton(Dialog.Ok).enabled = customResolutionDialog.isInputValid()
                                                    }
                                                }

                                                Keys.onReturnPressed: {
                                                    customResolutionDialog.accept()
                                                }

                                                Keys.onEnterPressed: {
                                                    customResolutionDialog.accept()
                                                }
                                            }

                                            SettingsLabel {
                                                text: "x"
                                                font.weight: Font.DemiBold
                                            }

                                            TextField {
                                                id: heightField
                                                objectName: "heightField"
                                                maximumLength: 5
                                                inputMethodHints: Qt.ImhDigitsOnly
                                                placeholderText: resolutionListModel.get(resolutionComboBox.currentIndex).video_height
                                                validator: IntValidator{bottom:256; top:8192}

                                                onTextChanged: {
                                                    // standardButton() was added in Qt 5.10, so we must check for it first
                                                    if (customResolutionDialog.standardButton) {
                                                        customResolutionDialog.standardButton(Dialog.Ok).enabled = customResolutionDialog.isInputValid()
                                                    }
                                                }

                                                Keys.onReturnPressed: {
                                                    customResolutionDialog.accept()
                                                }

                                                Keys.onEnterPressed: {
                                                    customResolutionDialog.accept()
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                        Column {
                            width: (parent.width - (parent.columns-1)*parent.columnSpacing) / parent.columns
                            spacing: 6
                            SettingsLabel { text: qsTr("Частота кадров"); font.weight: Font.DemiBold }
                            BeamSettingsComboBox {
                                width: parent.width
                                property int lastIndexValue

                                function updateBitrateForSelection() {
                                    // Only modify the bitrate if the values actually changed
                                    var selectedFps = parseInt(model.get(fpsComboBox.currentIndex).video_fps)
                                    if (StreamingPreferences.fps !== selectedFps) {
                                        StreamingPreferences.fps = selectedFps

                                        if (StreamingPreferences.autoAdjustBitrate) {
                                            StreamingPreferences.bitrateKbps = StreamingPreferences.getDefaultBitrate(StreamingPreferences.width,
                                                                                                                      StreamingPreferences.height,
                                                                                                                      StreamingPreferences.fps,
                                                                                                                      StreamingPreferences.enableYUV444);
                                            slider.value = StreamingPreferences.bitrateKbps
                                        }
                                    }

                                    lastIndexValue = currentIndex
                                }

                                NavigableDialog {
                                    function isInputValid() {
                                        // If we have text that isn't valid, reject the input.
                                        if (!fpsField.acceptableInput && fpsField.text) {
                                            return false
                                        }

                                        // The textbox needs to have text or placeholder text
                                        if (!fpsField.text && !fpsField.placeholderText) {
                                            return false
                                        }

                                        return true
                                    }

                                    id: customFpsDialog
                                    objectName: "customFpsDialog"
                                    standardButtons: Dialog.Ok | Dialog.Cancel
                                    onOpened: {
                                        // Force keyboard focus on the textbox so keyboard navigation works
                                        fpsField.forceActiveFocus()

                                        // standardButton() was added in Qt 5.10, so we must check for it first
                                        if (customFpsDialog.standardButton) {
                                            customFpsDialog.standardButton(Dialog.Ok).enabled = customFpsDialog.isInputValid()
                                        }
                                    }

                                    onClosed: {
                                        fpsField.clear()
                                    }

                                    onRejected: {
                                        fpsComboBox.currentIndex = fpsComboBox.lastIndexValue
                                    }

                                    onAccepted: {
                                        // Reject if there's invalid input
                                        if (!isInputValid()) {
                                            reject()
                                            return
                                        }

                                        var fps = fpsField.text ? fpsField.text : fpsField.placeholderText

                                        // Find and update the custom entry
                                        for (var i = 0; i < fpsListModel.count; i++) {
                                            if (fpsListModel.get(i).is_custom) {
                                                fpsListModel.setProperty(i, "video_fps", fps)
                                                fpsListModel.setProperty(i, "text", qsTr("Custom (%1 FPS)").arg(fps))

                                                // Now update the bitrate using the custom resolution
                                                fpsComboBox.currentIndex = i
                                                fpsComboBox.updateBitrateForSelection()

                                                // Update the combobox width too
                                                fpsComboBox.recalculateWidth()
                                                break
                                            }
                                        }
                                    }

                                    ColumnLayout {
                                        SettingsLabel {
                                            text: qsTr("Enter a custom frame rate:")
                                            font.weight: Font.DemiBold
                                        }

                                        RowLayout {
                                            TextField {
                                                id: fpsField
                                                objectName: "fpsField"
                                                maximumLength: 4
                                                inputMethodHints: Qt.ImhDigitsOnly
                                                placeholderText: fpsListModel.get(fpsComboBox.currentIndex).video_fps
                                                validator: IntValidator{bottom:10; top:9999}
                                                focus: true

                                                onTextChanged: {
                                                    // standardButton() was added in Qt 5.10, so we must check for it first
                                                    if (customFpsDialog.standardButton) {
                                                        customFpsDialog.standardButton(Dialog.Ok).enabled = customFpsDialog.isInputValid()
                                                    }
                                                }

                                                Keys.onReturnPressed: {
                                                    customFpsDialog.accept()
                                                }

                                                Keys.onEnterPressed: {
                                                    customFpsDialog.accept()
                                                }
                                            }
                                        }
                                    }
                                }

                                function addRefreshRateOrdered(fpsListModel, refreshRate, description, custom) {
                                    var indexToAdd = 0
                                    for (var j = 0; j < fpsListModel.count; j++) {
                                        var existing_fps = parseInt(fpsListModel.get(j).video_fps);

                                        if (refreshRate === existing_fps || (custom && fpsListModel.get(j).is_custom)) {
                                            // Duplicate entry, skip
                                            indexToAdd = -1
                                            break
                                        }
                                        else if (refreshRate > existing_fps) {
                                            // Candidate entrypoint after this entry
                                            indexToAdd = j + 1
                                        }
                                    }

                                    // Insert this frame rate if it's not a duplicate
                                    if (indexToAdd >= 0) {
                                        // Custom values always go at the end of the list
                                        if (custom) {
                                            indexToAdd = fpsListModel.count
                                        }

                                        fpsListModel.insert(indexToAdd,
                                                            {
                                                                "text": description,
                                                                "video_fps": ""+refreshRate,
                                                                "is_custom": custom
                                                            })
                                    }

                                    return indexToAdd
                                }

                                function reinitialize() {
                                    // Add native refresh rate for all attached displays
                                    var done = false
                                    for (var displayIndex = 0; !done; displayIndex++) {
                                        var refreshRate = SystemProperties.getRefreshRate(displayIndex);
                                        if (refreshRate === 0) {
                                            // Exceeded max count of displays
                                            done = true
                                            break
                                        }

                                        addRefreshRateOrdered(fpsListModel, refreshRate, qsTr("%1 FPS").arg(refreshRate), false)
                                    }

                                    var saved_fps = StreamingPreferences.fps
                                    var found = false
                                    for (var i = 0; i < model.count; i++) {
                                        var el_fps = parseInt(model.get(i).video_fps);

                                        // Look for a matching frame rate
                                        if (saved_fps === el_fps) {
                                            currentIndex = i
                                            found = true
                                            break
                                        }
                                    }

                                    // If we didn't find one, add a custom frame rate for the current value
                                    if (!found) {
                                        currentIndex = addRefreshRateOrdered(model, saved_fps, qsTr("Custom (%1 FPS)").arg(saved_fps), true)
                                    }
                                    else {
                                        addRefreshRateOrdered(model, "", qsTr("Custom"), true)
                                    }

                                    recalculateWidth()

                                    lastIndexValue = currentIndex
                                }

                                // ignore setting the index at first, and actually set it when the component is loaded
                                Component.onCompleted: {
                                    reinitialize()
                                    settingsPage.languageChanged.connect(reinitialize)
                                }

                                model: ListModel {
                                    id: fpsListModel
                                    objectName: "fpsListModel"
                                    // Other elements may be added at runtime
                                    ListElement {
                                        text: qsTr("30 FPS")
                                        video_fps: "30"
                                        is_custom: false
                                    }
                                    ListElement {
                                        text: qsTr("60 FPS")
                                        video_fps: "60"
                                        is_custom: false
                                    }
                                    ListElement { text: qsTr("120 FPS"); video_fps: "120"; is_custom: false }
                                    ListElement { text: qsTr("144 FPS"); video_fps: "144"; is_custom: false }
                                    ListElement { text: qsTr("240 FPS"); video_fps: "240"; is_custom: false }
                                }

                                id: fpsComboBox
                                objectName: "fpsComboBox"
                                textRole: "text"
                                // ::onActivated must be used, as it only listens for when the index is changed by a human
                                onActivated : {
                                    if (model.get(currentIndex).is_custom) {
                                        customFpsDialog.open()
                                    }
                                    else {
                                        updateBitrateForSelection()
                                    }
                                }
                            }
                        }
                    }

                    SettingsLabel {
                        width: parent.width
                        id: bitrateTitle
                        objectName: "bitrateTitle"
                        text: qsTr("Video bitrate:")
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }

                    SettingsLabel {
                        width: parent.width
                        id: bitrateDesc
                        objectName: "bitrateDesc"
                        text: StreamingPreferences.autoAdjustBitrate ? qsTr("Автоматический подбор под выбранные разрешение и FPS.") : qsTr("Задан вручную. Уменьшите битрейт при медленном соединении.")
                        font.pixelSize: 12
                        wrapMode: Text.Wrap
                    }

                    Flow {
                        width: parent.width
                        spacing: 8

                        SettingsSlider {
                            id: slider
                            objectName: "slider"

                            value: StreamingPreferences.bitrateKbps

                            stepSize: 500
                            from : 500
                            to: StreamingPreferences.unlockBitrate ? 500000 : 150000

                            snapMode: Slider.SnapOnRelease
                            // Keep the slider usable when a translated reset label is long.
                            width: Math.max(1, parent.width - (resetBitrateButton.visible && parent.width - resetBitrateButton.width - parent.spacing >= 260 ? resetBitrateButton.width + parent.spacing : 0))

                            onValueChanged: {
                                bitrateTitle.text = qsTr("Битрейт: %1 Мбит/с").arg((value / 1000).toLocaleString(Qt.locale(), "f", 1))
                            }

                            onMoved: {
                                StreamingPreferences.bitrateKbps = value
                                StreamingPreferences.autoAdjustBitrate = false
                            }

                            Component.onCompleted: {
                                // Refresh the text after translations change
                                settingsPage.languageChanged.connect(valueChanged)
                            }
                        }

                        BeamSettingsButton {
                            id: resetBitrateButton
                            objectName: "resetBitrateButton"
                            text: qsTr("Авто")
                            checked: StreamingPreferences.autoAdjustBitrate
                            Accessible.name: qsTr("Автоматический битрейт")
                            ToolTip.visible: hovered; ToolTip.delay: 600
                            ToolTip.text: qsTr("Подобрать битрейт: %1 Мбит/с").arg(StreamingPreferences.getDefaultBitrate(StreamingPreferences.width, StreamingPreferences.height, StreamingPreferences.fps, StreamingPreferences.enableYUV444) / 1000.0)
                            onClicked: {
                                var defaultBitrate = StreamingPreferences.getDefaultBitrate(StreamingPreferences.width, StreamingPreferences.height, StreamingPreferences.fps, StreamingPreferences.enableYUV444)
                                StreamingPreferences.bitrateKbps = defaultBitrate
                                StreamingPreferences.autoAdjustBitrate = true
                                slider.value = defaultBitrate
                            }
                        }
                    }

                }
            }

            BeamSettingsGroup {
                objectName: "displaySettingsGroup"
                width: parent.width
                title: qsTr("Изображение и окно сеанса")
                Column {
                    anchors.fill: parent
                    spacing: 8
                    SettingsLabel {
                        width: parent.width
                        id: windowModeTitle
                        objectName: "windowModeTitle"
                        text: qsTr("Display mode")
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                        visible: SystemProperties.hasDesktopEnvironment
                    }

                    BeamSettingsComboBox {
                        function createModel() {
                            var model = Qt.createQmlObject('import QtQuick 2.0; ListModel {}', parent, '')

                            model.append({
                                             text: qsTr("Fullscreen"),
                                             val: StreamingPreferences.WM_FULLSCREEN
                                         })

                            model.append({
                                             text: qsTr("Borderless windowed"),
                                             val: StreamingPreferences.WM_FULLSCREEN_DESKTOP
                                         })

                            model.append({
                                             text: qsTr("Windowed"),
                                             val: StreamingPreferences.WM_WINDOWED
                                         })


                            // Set the recommended option based on the OS
                            for (var i = 0; i < model.count; i++) {
                                var thisWm = model.get(i).val;
                                if (thisWm === StreamingPreferences.recommendedFullScreenMode) {
                                    model.get(i).text += " " + qsTr("(Recommended)")
                                    model.move(i, 0, 1)
                                    break
                                }
                            }

                            return model
                        }


                        // This is used on initialization and upon retranslation
                        function reinitialize() {
                            if (!visible) {
                                // Do nothing if the control won't even be visible
                                return
                            }

                            model = createModel()
                            currentIndex = 0

                            // Set the current value based on the saved preferences
                            var savedWm = StreamingPreferences.windowMode
                            for (var i = 0; i < model.count; i++) {
                                 var thisWm = model.get(i).val;
                                 if (savedWm === thisWm) {
                                     currentIndex = i
                                     break
                                 }
                            }

                            recalculateWidth()
                        }

                        Component.onCompleted: {
                            reinitialize()
                            settingsPage.languageChanged.connect(reinitialize)
                        }

                        id: windowModeComboBox
                        objectName: "windowModeComboBox"
                        visible: SystemProperties.hasDesktopEnvironment
                        enabled: !SystemProperties.rendererAlwaysFullScreen
                        hoverEnabled: true
                        textRole: "text"
                        onActivated: {
                            StreamingPreferences.windowMode = model.get(currentIndex).val
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Fullscreen generally provides the best performance, but borderless windowed may work better with features like macOS Spaces, Alt+Tab, screenshot tools, on-screen overlays, etc.")
                    }

                    Flow {
                        spacing: 8
                        width: parent.width

                        SettingsCheckBox {
                            id: vsyncCheck
                            objectName: "vsyncCheck"
                            hoverEnabled: true
                            text: qsTr("V-Sync")
                            font.pixelSize: 13
                            checked: StreamingPreferences.enableVsync
                            onToggled: {
                                StreamingPreferences.enableVsync = checked
                            }

                            ToolTip.delay: 1000
                            ToolTip.timeout: 5000
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Disabling V-Sync allows sub-frame rendering latency, but it can display visible tearing")
                        }

                        SettingsCheckBox {
                            id: framePacingCheck
                            objectName: "framePacingCheck"
                            hoverEnabled: true
                            text: qsTr("Frame pacing")
                            font.pixelSize: 13
                            enabled: StreamingPreferences.enableVsync
                            checked: StreamingPreferences.enableVsync && StreamingPreferences.framePacing
                            onToggled: {
                                StreamingPreferences.framePacing = checked
                            }
                            ToolTip.delay: 1000
                            ToolTip.timeout: 5000
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Frame pacing reduces micro-stutter by delaying frames that come in too early")
                        }
                    }

                    SettingsCheckBox {
                        id: enableHdr
                        objectName: "enableHdr"
                        width: parent.width
                        text: qsTr("Enable HDR")
                        font.pixelSize: 13

                        enabled: SystemProperties.supportsHdr
                        checked: enabled && StreamingPreferences.enableHdr
                        onToggled: {
                            StreamingPreferences.enableHdr = checked
                        }

                        // Updating StreamingPreferences.videoCodecConfig is handled above

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: enabled ?
                                          qsTr("The stream will be HDR-capable, but some games may require an HDR monitor on your host PC to enable HDR mode.")
                                        :
                                          qsTr("HDR streaming is not supported on this PC.")
                    }
                }
            }

            BeamSettingsGroup {
                width: parent.width
                title: qsTr("Кодек и декодирование")
                font.pixelSize: 13
                Column {
                    anchors.fill: parent
                    spacing: 8
                    SettingsLabel {
                        width: parent.width
                        id: resVDSTitle
                        objectName: "resVDSTitle"
                        text: qsTr("Video decoder")
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }

                    BeamSettingsComboBox {
                        // ignore setting the index at first, and actually set it when the component is loaded
                        Component.onCompleted: {
                            var saved_vds = StreamingPreferences.videoDecoderSelection
                            currentIndex = 0
                            for (var i = 0; i < decoderListModel.count; i++) {
                                var el_vds = decoderListModel.get(i).val;
                                if (saved_vds === el_vds) {
                                    currentIndex = i
                                    break
                                }
                            }
                            recalculateWidth()
                        }

                        id: decoderComboBox
                        objectName: "decoderComboBox"
                        textRole: "text"
                        model: ListModel {
                            id: decoderListModel
                            objectName: "decoderListModel"
                            ListElement {
                                text: qsTr("Automatic (Recommended)")
                                val: StreamingPreferences.VDS_AUTO
                            }
                            ListElement {
                                text: qsTr("Force software decoding")
                                val: StreamingPreferences.VDS_FORCE_SOFTWARE
                            }
                            ListElement {
                                text: qsTr("Force hardware decoding")
                                val: StreamingPreferences.VDS_FORCE_HARDWARE
                            }
                        }
                        // ::onActivated must be used, as it only listens for when the index is changed by a human
                        onActivated: {
                            if (enabled) {
                                StreamingPreferences.videoDecoderSelection = decoderListModel.get(currentIndex).val
                            }
                        }
                    }

                    SettingsLabel {
                        width: parent.width
                        id: resVCCTitle
                        objectName: "resVCCTitle"
                        text: qsTr("Video codec")
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }

                    BeamSettingsComboBox {
                        // ignore setting the index at first, and actually set it when the component is loaded
                        Component.onCompleted: {
                            var saved_vcc = StreamingPreferences.videoCodecConfig

                            // Default to Automatic (relevant if HDR is enabled,
                            // where we will match none of the codecs in the list)
                            currentIndex = 0

                            for(var i = 0; i < codecListModel.count; i++) {
                                var el_vcc = codecListModel.get(i).val;
                                if (saved_vcc === el_vcc) {
                                    currentIndex = i
                                    break
                                }
                            }

                            recalculateWidth()
                        }

                        id: codecComboBox
                        objectName: "codecComboBox"
                        textRole: "text"
                        model: ListModel {
                            id: codecListModel
                            objectName: "codecListModel"
                            ListElement {
                                text: qsTr("Automatic (Recommended)")
                                val: StreamingPreferences.VCC_AUTO
                            }
                            ListElement {
                                text: qsTr("H.264")
                                val: StreamingPreferences.VCC_FORCE_H264
                            }
                            ListElement {
                                text: qsTr("HEVC (H.265)")
                                val: StreamingPreferences.VCC_FORCE_HEVC
                            }
                            ListElement {
                                text: qsTr("AV1")
                                val: StreamingPreferences.VCC_FORCE_AV1
                            }
                        }
                        // ::onActivated must be used, as it only listens for when the index is changed by a human
                        onActivated : {
                            if (enabled) {
                                StreamingPreferences.videoCodecConfig = codecListModel.get(currentIndex).val
                            }
                        }
                    }

                    SettingsLabel {
                        width: parent.width
                        id: rendererTitle
                        objectName: "rendererTitle"
                        text: qsTr("Renderer")
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                        visible: SystemProperties.isDarwin
                    }

                    BeamSettingsComboBox {
                        // ignore setting the index at first, and actually set it when the component is loaded
                        Component.onCompleted: {
                            var saved_rs = StreamingPreferences.rendererSelection

                            // Default to Automatic
                            currentIndex = 0

                            for(var i = 0; i < rendererListModel.count; i++) {
                                var el_rs = rendererListModel.get(i).val;
                                if (saved_rs === el_rs) {
                                    currentIndex = i
                                    break
                                }
                            }

                            recalculateWidth()
                        }

                        id: rendererComboBox
                        objectName: "rendererComboBox"
                        visible: SystemProperties.isDarwin
                        textRole: "text"
                        model: ListModel {
                            id: rendererListModel
                            objectName: "rendererListModel"
                            ListElement {
                                text: qsTr("Automatic (Recommended)")
                                val: StreamingPreferences.RS_AUTO
                            }
                            ListElement {
                                text: "Vulkan"
                                val: StreamingPreferences.RS_VULKAN
                            }
                            ListElement {
                                text: "Metal"
                                val: StreamingPreferences.RS_METAL
                            }
                            ListElement {
                                text: "AVSampleBufferDisplayLayer"
                                val: StreamingPreferences.RS_AVSBDL
                            }
                        }
                        // ::onActivated must be used, as it only listens for when the index is changed by a human
                        onActivated : {
                            StreamingPreferences.rendererSelection = rendererListModel.get(currentIndex).val
                        }
                    }

                    SettingsCheckBox {
                        id: enableYUV444
                        objectName: "enableYUV444"
                        width: parent.width
                        text: qsTr("Enable YUV 4:4:4")
                        font.pixelSize: 13

                        checked: StreamingPreferences.enableYUV444
                        onToggled: {
                            // Change bitrate only for a user toggle when automatic bitrate is enabled.
                            if (StreamingPreferences.enableYUV444 != checked) {
                                StreamingPreferences.enableYUV444 = checked
                                if (StreamingPreferences.autoAdjustBitrate) {
                                    StreamingPreferences.bitrateKbps = StreamingPreferences.getDefaultBitrate(StreamingPreferences.width,
                                                                                                              StreamingPreferences.height,
                                                                                                              StreamingPreferences.fps,
                                                                                                              StreamingPreferences.enableYUV444);
                                    slider.value = StreamingPreferences.bitrateKbps
                                }
                            }
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: enabled ?
                                          qsTr("Good for streaming desktop and text-heavy games, but not recommended for fast-paced games.")
                                        :
                                          qsTr("YUV 4:4:4 is not supported on this PC.")
                    }

                    SettingsCheckBox {
                        id: unlockBitrate
                        objectName: "unlockBitrate"
                        width: parent.width
                        text: qsTr("Unlock bitrate limit (Experimental)")
                        font.pixelSize: 13

                        checked: StreamingPreferences.unlockBitrate
                        onToggled: {
                            StreamingPreferences.unlockBitrate = checked
                            StreamingPreferences.bitrateKbps = Math.min(StreamingPreferences.bitrateKbps, slider.to)
                            slider.value = StreamingPreferences.bitrateKbps
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("This unlocks extremely high video bitrates for use with Sunshine hosts. It should only be used when streaming over an Ethernet LAN connection.")
                    }
                }
            }
        }
    }

    Component {
        id: audioPage
        Column {
            property Item firstControl: audioComboBox
            spacing: 12
            BeamSettingsGroup {

                id: audioSettingsGroupBox
                objectName: "audioSettingsGroupBox"
                width: parent.width
                title: qsTr("Воспроизведение звука")
                font.pixelSize: 13

                Column {
                    anchors.fill: parent
                    spacing: 8

                    SettingsLabel {
                        width: parent.width
                        id: resAudioTitle
                        objectName: "resAudioTitle"
                        text: qsTr("Audio configuration")
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }

                    BeamSettingsComboBox {
                        // ignore setting the index at first, and actually set it when the component is loaded
                        Component.onCompleted: {
                            var saved_audio = StreamingPreferences.audioConfig
                            currentIndex = 0
                            for (var i = 0; i < audioListModel.count; i++) {
                                var el_audio = audioListModel.get(i).val;
                                if (saved_audio === el_audio) {
                                    currentIndex = i
                                    break
                                }
                            }
                            recalculateWidth()
                        }

                        id: audioComboBox
                        objectName: "audioComboBox"
                        textRole: "text"
                        model: ListModel {
                            id: audioListModel
                            objectName: "audioListModel"
                            ListElement {
                                text: qsTr("Stereo")
                                val: StreamingPreferences.AC_STEREO
                            }
                            ListElement {
                                text: qsTr("5.1 surround sound")
                                val: StreamingPreferences.AC_51_SURROUND
                            }
                            ListElement {
                                text: qsTr("7.1 surround sound")
                                val: StreamingPreferences.AC_71_SURROUND
                            }
                        }
                        // ::onActivated must be used, as it only listens for when the index is changed by a human
                        onActivated : {
                            StreamingPreferences.audioConfig = audioListModel.get(currentIndex).val
                        }
                    }


                    SettingsCheckBox {
                        id: audioPcCheck
                        objectName: "audioPcCheck"
                        width: parent.width
                        text: qsTr("Mute host PC speakers while streaming")
                        font.pixelSize: 13
                        checked: !StreamingPreferences.playAudioOnHost
                        onToggled: {
                            StreamingPreferences.playAudioOnHost = !checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("You must restart any game currently in progress for this setting to take effect")
                    }

                    SettingsCheckBox {
                        id: muteOnFocusLossCheck
                        objectName: "muteOnFocusLossCheck"
                        width: parent.width
                        text: qsTr("Mute audio stream when Moonlight is not the active window")
                        font.pixelSize: 13
                        visible: SystemProperties.hasDesktopEnvironment
                        checked: StreamingPreferences.muteOnFocusLoss
                        onToggled: {
                            StreamingPreferences.muteOnFocusLoss = checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Mutes Moonlight's audio when you Alt+Tab out of the stream or click on a different window.")
                    }
                }
            }
        }
    }

    Component {
        id: inputPage
        Column {
            property Item firstControl: absoluteMouseCheck
            spacing: 12
            BeamSettingsGroup {
                id: inputSettingsGroupBox
                objectName: "inputSettingsGroupBox"
                width: parent.width
                title: qsTr("Мышь, клавиатура и касания")
                font.pixelSize: 13

                Column {
                    anchors.fill: parent
                    spacing: 8

                    SettingsCheckBox {
                        id: absoluteMouseCheck
                        objectName: "absoluteMouseCheck"
                        hoverEnabled: true
                        width: parent.width
                        text: qsTr("Optimize mouse for remote desktop instead of games")
                        font.pixelSize: 13
                        checked: StreamingPreferences.absoluteMouseMode
                        onToggled: {
                            StreamingPreferences.absoluteMouseMode = checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 10000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("This enables seamless mouse control without capturing the client's mouse cursor. It is ideal for remote desktop usage but will not work in most games.") + " " +
                                      qsTr("You can toggle this while streaming using Ctrl+Alt+Shift+M.") + "\n\n" +
                                      qsTr("NOTE: Due to a bug in GeForce Experience, this option may not work properly if your host PC has multiple monitors.")
                    }

                    Flow {
                        spacing: 8
                        width: parent.width

                        SettingsCheckBox {
                            id: captureSysKeysCheck
                            objectName: "captureSysKeysCheck"
                            hoverEnabled: true
                            text: qsTr("Capture system keyboard shortcuts")
                            font.pixelSize: 13
                            enabled: SystemProperties.hasDesktopEnvironment
                            checked: StreamingPreferences.captureSysKeysMode !== StreamingPreferences.CSK_OFF || !SystemProperties.hasDesktopEnvironment
                            onToggled: captureSysKeysComboBox.updatePref()

                            ToolTip.delay: 1000
                            ToolTip.timeout: 10000
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("This enables the capture of system-wide keyboard shortcuts like Alt+Tab that would normally be handled by the client OS while streaming.") + "\n\n" +
                                          qsTr("NOTE: Certain keyboard shortcuts like Ctrl+Alt+Del on Windows cannot be intercepted by any application, including Moonlight.")
                        }

                        BeamSettingsComboBox {
                            id: captureSysKeysComboBox
                            objectName: "captureSysKeysComboBox"
                            // ignore setting the index at first, and actually set it when the component is loaded
                            Component.onCompleted: {
                                if (!visible) {
                                    // Do nothing if the control won't even be visible
                                    return
                                }

                                var saved_syskeysmode = StreamingPreferences.captureSysKeysMode
                                currentIndex = 0
                                for (var i = 0; i < captureSysKeysModeListModel.count; i++) {
                                    var el_syskeysmode = captureSysKeysModeListModel.get(i).val;
                                    if (saved_syskeysmode === el_syskeysmode) {
                                        currentIndex = i
                                        break
                                    }
                                }

                                recalculateWidth()
                            }

                            enabled: captureSysKeysCheck.checked && captureSysKeysCheck.enabled
                            textRole: "text"
                            model: ListModel {
                                id: captureSysKeysModeListModel
                                objectName: "captureSysKeysModeListModel"
                                ListElement {
                                    text: qsTr("in fullscreen")
                                    val: StreamingPreferences.CSK_FULLSCREEN
                                }
                                ListElement {
                                    text: qsTr("always")
                                    val: StreamingPreferences.CSK_ALWAYS
                                }
                            }

                            function updatePref() {
                                if (!enabled) {
                                    StreamingPreferences.captureSysKeysMode = StreamingPreferences.CSK_OFF
                                }
                                else {
                                    StreamingPreferences.captureSysKeysMode = captureSysKeysModeListModel.get(currentIndex).val
                                }
                            }

                            // ::onActivated must be used, as it only listens for when the index is changed by a human
                            onActivated: {
                                updatePref()
                            }

                        }
                    }

                    SettingsCheckBox {
                        id: absoluteTouchCheck
                        objectName: "absoluteTouchCheck"
                        hoverEnabled: true
                        width: parent.width
                        text: qsTr("Use touchscreen as a virtual trackpad")
                        font.pixelSize: 13
                        checked: !StreamingPreferences.absoluteTouchMode
                        onToggled: {
                            StreamingPreferences.absoluteTouchMode = !checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("When checked, the touchscreen acts like a trackpad. When unchecked, the touchscreen will directly control the mouse pointer.")
                    }

                    SettingsCheckBox {
                        id: swapMouseButtonsCheck
                        objectName: "swapMouseButtonsCheck"
                        hoverEnabled: true
                        width: parent.width
                        text: qsTr("Swap left and right mouse buttons")
                        font.pixelSize: 13
                        checked: StreamingPreferences.swapMouseButtons
                        onToggled: {
                            StreamingPreferences.swapMouseButtons = checked
                        }
                    }

                    SettingsCheckBox {
                        id: reverseScrollButtonsCheck
                        objectName: "reverseScrollButtonsCheck"
                        hoverEnabled: true
                        width: parent.width
                        text: qsTr("Reverse mouse scrolling direction")
                        font.pixelSize: 13
                        checked: StreamingPreferences.reverseScrollDirection
                        onToggled: {
                            StreamingPreferences.reverseScrollDirection = checked
                        }
                    }
                }
            }

            BeamSettingsGroup {
                id: gamepadSettingsGroupBox
                objectName: "gamepadSettingsGroupBox"
                width: parent.width
                title: qsTr("Геймпады")
                font.pixelSize: 13

                Column {
                    anchors.fill: parent
                    spacing: 8

                    SettingsCheckBox {
                        id: swapFaceButtonsCheck
                        objectName: "swapFaceButtonsCheck"
                        width: parent.width
                        text: qsTr("Swap A/B and X/Y gamepad buttons")
                        font.pixelSize: 13
                        checked: StreamingPreferences.swapFaceButtons
                        onToggled: {
                            StreamingPreferences.swapFaceButtons = checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("This switches gamepads into a Nintendo-style button layout")
                    }

                    SettingsCheckBox {
                        id: singleControllerCheck
                        objectName: "singleControllerCheck"
                        width: parent.width
                        text: qsTr("Force gamepad #1 always connected")
                        font.pixelSize: 13
                        checked: !StreamingPreferences.multiController
                        onToggled: {
                            StreamingPreferences.multiController = !checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Forces a single gamepad to always stay connected to the host, even if no gamepads are actually connected to this PC.") + " " +
                                      qsTr("Only enable this option when streaming a game that doesn't support gamepads being connected after startup.")
                    }

                    SettingsCheckBox {
                        id: gamepadMouseCheck
                        objectName: "gamepadMouseCheck"
                        hoverEnabled: true
                        width: parent.width
                        text: qsTr("Enable mouse control with gamepads by holding the 'Start' button")
                        font.pixelSize: 13
                        checked: StreamingPreferences.gamepadMouse
                        onToggled: {
                            StreamingPreferences.gamepadMouse = checked
                        }
                    }

                    SettingsCheckBox {
                        id: backgroundGamepadCheck
                        objectName: "backgroundGamepadCheck"
                        width: parent.width
                        text: qsTr("Process gamepad input when Moonlight is in the background")
                        font.pixelSize: 13
                        visible: SystemProperties.hasDesktopEnvironment
                        checked: StreamingPreferences.backgroundGamepad
                        onToggled: {
                            StreamingPreferences.backgroundGamepad = checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Allows Moonlight to capture gamepad inputs even if it's not the current window in focus")
                    }
                }
            }

            BeamSettingsGroup {
                width: parent.width
                title: qsTr("Буфер обмена")
                font.pixelSize: 13
                Column {
                    anchors.fill: parent
                    spacing: 8
                    SettingsCheckBox {
                        id: beamClipboardCheck
                        objectName: "beamClipboardCheck"
                        width: parent.width
                        text: qsTr("Общий буфер обмена с сервером")
                        font.pixelSize: 13
                        checked: StreamingPreferences.beamClipboard
                        onToggled: {
                            StreamingPreferences.beamClipboard = checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 8000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Текст, скопированный здесь, вставляется на сервере, и наоборот: при переходе в окно Beam ваш текст уходит на сервер, при выходе из окна текст сервера приходит сюда. Только для пользователя с управлением.")
                    }
                }
            }
        }
    }

    Component {
        id: sessionPage
        Column {
            property Item firstControl: beamPipCheck
            spacing: 12
            BeamSettingsGroup {
                width: parent.width
                title: qsTr("Интерфейс сеанса")
                Column {
                    anchors.fill: parent; spacing: 6
                    SettingsCheckBox {
                        id: beamPipCheck
                        objectName: "beamPipCheck"
                        text: "BeamPiP"; checked: StreamingPreferences.beamPip
                        onToggled: StreamingPreferences.beamPip = checked
                    }
                    SettingsLabel { width: parent.width; wrapMode: Text.Wrap; font.pixelSize: 12; text: qsTr("Открывать второй доступный физический монитор в миниатюре при подключении. Нажатие меняет экраны местами. Перетащите миниатюру к нужному углу окна; размер меняется за любой из четырёх уголков. Звук остаётся в основном сеансе. В сеансе режим включается и выключается через меню Beam.") }
                    SettingsCheckBox {
                        text: qsTr("Растянуть на весь экран"); checked: StreamingPreferences.beamStretch
                        onToggled: StreamingPreferences.beamStretch = checked
                    }
                    SettingsLabel { width: parent.width; wrapMode: Text.Wrap; font.pixelSize: 12; text: qsTr("Заполнять окно видеопотоком без сохранения пропорций. Разрешение удалённого экрана не меняется. Настройка общая для обоих режимов.") }
                }
            }

            BeamSettingsGroup {
                id: hostSettingsGroupBox
                objectName: "hostSettingsGroupBox"
                width: parent.width
                title: qsTr("При завершении сеанса")
                font.pixelSize: 13

                Column {
                    anchors.fill: parent
                    spacing: 8

                    SettingsCheckBox {
                        id: optimizeGameSettingsCheck
                        objectName: "optimizeGameSettingsCheck"
                        width: parent.width
                        text: qsTr("Optimize game settings for streaming")
                        font.pixelSize: 13
                        checked: StreamingPreferences.gameOptimizations
                        onToggled: {
                            StreamingPreferences.gameOptimizations = checked
                        }
                    }

                    SettingsCheckBox {
                        id: quitAppAfter
                        objectName: "quitAppAfter"
                        width: parent.width
                        text: qsTr("Quit app on host PC after ending stream")
                        font.pixelSize: 13
                        checked: StreamingPreferences.quitAppAfter
                        onToggled: {
                            StreamingPreferences.quitAppAfter = checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("This will close the app or game you are streaming when you end your stream. You will lose any unsaved progress!")
                    }
                }
            }

            BeamSettingsGroup {
                width: parent.width
                title: qsTr("Статистика сеанса")
                font.pixelSize: 13
                Column {
                    anchors.fill: parent
                    spacing: 8
                    SettingsCheckBox {
                        id: showPerformanceOverlay
                        objectName: "showPerformanceOverlay"
                        width: parent.width
                        text: qsTr("Show performance stats while streaming")
                        font.pixelSize: 13
                        checked: StreamingPreferences.showPerformanceOverlay
                        onToggled: {
                            StreamingPreferences.showPerformanceOverlay = checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Display real-time stream performance information while streaming.") + "\n\n" +
                                      qsTr("You can toggle it at any time while streaming using Ctrl+Alt+Shift+S or Select+L1+R1+X.") + "\n\n" +
                                      qsTr("The performance overlay is not supported on Steam Link or Raspberry Pi.")
                    }
                }
            }
        }
    }

    Component {
        id: overlayPage
        Column {
            property Item firstControl: overlayModeChoice
            spacing: 12
            BeamSettingsGroup {
                width: parent.width
                title: qsTr("Режим показа")
                Column {
                    anchors.fill: parent; spacing: 8
                    SettingsCheckBox {
                        id: overlayButtonCheck
                        objectName: "overlayButtonCheck"
                        text: qsTr("Показывать кнопку Beam при подключении")
                        visible: StreamingPreferences.beamOverlayMode === 0
                        checked: StreamingPreferences.beamOverlayButton
                        onToggled: StreamingPreferences.beamOverlayButton = checked
                    }
                    BeamSettingsComboBox {
                        id: overlayModeChoice
                        objectName: "beamOverlayModeChoice"
                        width: Math.min(parent.width, 360)
                        model: [qsTr("Классическая кнопка"), qsTr("Компактная панель")]
                        currentIndex: StreamingPreferences.beamOverlayMode
                        onActivated: StreamingPreferences.beamOverlayMode = currentIndex
                        Accessible.name: qsTr("Режим показа оверлея")
                    }
                }
            }
            BeamSettingsGroup {
                objectName: "beamButtonGroup"
                width: parent.width
                title: qsTr("Классическая кнопка")
                visible: StreamingPreferences.beamOverlayMode === 0
                Column {
                    anchors.fill: parent; spacing: 6
                    SettingsLabel { width: parent.width; font.pixelSize: 12; text: qsTr("Размер кнопки подстраивается под окно. Перетащите её мышью к другому углу; классическое меню сохраняет прежние настройки.") }

                    // Preview: the button in a 1920 x 1080 window, placed exactly as in a session.
                    Rectangle {
                        id: overlayPreview
                        objectName: "beamButtonPreview"
                        readonly property rect button: {
                            StreamingPreferences.beamOverlaySize; StreamingPreferences.beamOverlayMargin; StreamingPreferences.beamOverlayCorner
                            return StreamingPreferences.beamOverlayPreview(1920, 1080)
                        }
                        width: Math.min(parent.width, 320); height: Math.round(width * 9 / 16)
                        radius: settingsStyle.smallRadius
                        color: "transparent"; border.width: 1; border.color: settingsStyle.border
                        opacity: StreamingPreferences.beamOverlayButton ? 1 : 0.45
                        Rectangle {
                            x: overlayPreview.button.x * overlayPreview.width / 1920
                            y: overlayPreview.button.y * overlayPreview.height / 1080
                            width: Math.max(3, overlayPreview.button.width * overlayPreview.width / 1920); height: width
                            radius: Math.max(1, width / 5)
                            color: settingsStyle.accent
                        }
                        Accessible.name: qsTr("Положение кнопки Beam в окне 1920×1080")
                    }

                    SettingsLabel { width: parent.width; font.pixelSize: 13; text: qsTr("Размер: %1%").arg(overlaySizeSlider.value) }
                    SettingsSlider {
                        id: overlaySizeSlider
                        objectName: "beamButtonSizeSlider"
                        width: parent.width
                        from: 50; to: 200; stepSize: 10; snapMode: Slider.SnapAlways
                        value: StreamingPreferences.beamOverlaySize
                        onMoved: StreamingPreferences.beamOverlaySize = value
                        Accessible.name: qsTr("Размер кнопки Beam")
                    }
                    SettingsLabel { width: parent.width; font.pixelSize: 13; text: qsTr("Отступ от краёв: %1% размера кнопки").arg(overlayMarginSlider.value) }
                    SettingsSlider {
                        id: overlayMarginSlider
                        objectName: "beamButtonMarginSlider"
                        width: parent.width
                        from: 0; to: 300; stepSize: 25; snapMode: Slider.SnapAlways
                        value: StreamingPreferences.beamOverlayMargin
                        onMoved: StreamingPreferences.beamOverlayMargin = value
                        Accessible.name: qsTr("Отступ кнопки Beam от краёв окна")
                    }
                    SettingsLabel { width: parent.width; font.pixelSize: 13; text: qsTr("Угол окна") }
                    Flow {
                        width: parent.width; spacing: 6
                        Repeater {
                            model: [qsTr("Левый верхний"), qsTr("Правый верхний"), qsTr("Левый нижний"), qsTr("Правый нижний")]
                            BeamSettingsButton {
                                objectName: "beamButtonCorner" + index
                                text: modelData
                                checked: StreamingPreferences.beamOverlayCorner === index
                                onClicked: StreamingPreferences.beamOverlayCorner = index
                            }
                        }
                    }
                    BeamSettingsButton {
                        objectName: "beamButtonReset"
                        text: qsTr("Размер и отступ по умолчанию")
                        enabled: StreamingPreferences.beamOverlaySize !== 100 || StreamingPreferences.beamOverlayMargin !== 100
                        onClicked: {
                            StreamingPreferences.beamOverlaySize = 100; StreamingPreferences.beamOverlayMargin = 100
                            overlaySizeSlider.value = 100; overlayMarginSlider.value = 100
                        }
                    }
                }
            }

            BeamSettingsGroup {
                objectName: "beamCompactGroup"
                width: parent.width
                title: qsTr("Компактная панель")
                visible: StreamingPreferences.beamOverlayMode === 1
                Column {
                    anchors.fill: parent; spacing: 8
                    SettingsLabel { width: parent.width; font.pixelSize: 12; text: qsTr("При подключении панель скрыта. Ctrl+Alt+Shift+B показывает и убирает её. Наведите на звук для регулировки громкости; нажмите, чтобы выключить или включить звук.") }
                    SettingsLabel { width: parent.width; text: qsTr("Положение панели") }
                    BeamSettingsComboBox {
                        objectName: "beamCompactPositionChoice"
                        width: Math.min(parent.width, 360)
                        model: [qsTr("Сверху по центру"), qsTr("Снизу по центру"), qsTr("Слева сверху"), qsTr("Справа сверху"), qsTr("Слева снизу"), qsTr("Справа снизу")]
                        currentIndex: StreamingPreferences.beamCompactPosition
                        onActivated: StreamingPreferences.beamCompactPosition = currentIndex
                        Accessible.name: qsTr("Расположение компактной панели")
                    }
                    SettingsCheckBox {
                        objectName: "beamCompactAutoSizeCheck"
                        text: qsTr("Автоматический размер под окно сеанса")
                        checked: StreamingPreferences.beamCompactAutoSize
                        onToggled: StreamingPreferences.beamCompactAutoSize = checked
                    }
                    SettingsLabel {
                        width: parent.width; font.pixelSize: 13
                        text: StreamingPreferences.beamCompactAutoSize ? qsTr("Размер подстраивается под окно и масштаб экрана") : qsTr("Размер панели: %1%").arg(compactSize.value)
                    }
                    SettingsSlider {
                        id: compactSize
                        objectName: "beamCompactSizeSlider"
                        width: parent.width; from: 50; to: 200; stepSize: 10; snapMode: Slider.SnapAlways
                        value: StreamingPreferences.beamCompactSize
                        enabled: !StreamingPreferences.beamCompactAutoSize
                        onMoved: StreamingPreferences.beamCompactSize = value
                        Accessible.name: qsTr("Размер компактной панели")
                    }
                    SettingsLabel { width: parent.width; font.pixelSize: 13; text: qsTr("Отступ от краёв: %1% высоты панели").arg(compactMargin.value) }
                    SettingsSlider {
                        id: compactMargin
                        objectName: "beamCompactMarginSlider"
                        width: parent.width; from: 0; to: 300; stepSize: 10; snapMode: Slider.SnapAlways
                        value: StreamingPreferences.beamCompactMargin
                        onMoved: StreamingPreferences.beamCompactMargin = value
                        Accessible.name: qsTr("Отступ компактной панели от краёв окна")
                    }
                    SettingsLabel { width: parent.width; font.pixelSize: 12; text: qsTr("Непрозрачность панели: %1%").arg(compactOpacity.value) }
                    SettingsSlider {
                        id: compactOpacity
                        objectName: "beamCompactOpacitySlider"
                        width: parent.width; from: 40; to: 100; stepSize: 5; snapMode: Slider.SnapAlways
                        value: StreamingPreferences.beamCompactOpacity
                        onMoved: StreamingPreferences.beamCompactOpacity = value
                        Accessible.name: qsTr("Непрозрачность компактной панели")
                    }
                    Rectangle {
                        id: compactPreview
                        objectName: "beamCompactPreview"
                        readonly property rect panel: {
                            StreamingPreferences.beamCompactPosition; StreamingPreferences.beamCompactAutoSize
                            StreamingPreferences.beamCompactSize; StreamingPreferences.beamCompactMargin
                            return StreamingPreferences.beamCompactPreview(1920, 1080)
                        }
                        width: Math.min(parent.width, 360); height: Math.round(width * 9 / 16)
                        radius: settingsStyle.smallRadius; color: settingsStyle.background
                        border.width: 1; border.color: settingsStyle.border
                        Rectangle {
                            objectName: "beamCompactPreviewPanel"
                            width: compactPreview.panel.width * compactPreview.width / 1920
                            height: compactPreview.panel.height * compactPreview.height / 1080
                            x: compactPreview.panel.x * compactPreview.width / 1920
                            y: compactPreview.panel.y * compactPreview.height / 1080
                            opacity: StreamingPreferences.beamCompactOpacity / 100
                            radius: Math.max(2, height / 4); color: "#172236"
                            border.width: 1; border.color: "#617ba2"
                            Row {
                                anchors.centerIn: parent; spacing: Math.max(1, parent.height / 10)
                                Image {
                                    width: compactPreview.panel.height * compactPreview.height / 1080 * 0.68
                                    height: width
                                    anchors.verticalCenter: parent.verticalCenter
                                    source: "qrc:/res/moonlight.svg"
                                }
                                Repeater {
                                    model: 9
                                    Rectangle {
                                        width: compactPreview.panel.height * compactPreview.height / 1080 * 0.48
                                        height: width
                                        anchors.verticalCenter: parent.verticalCenter
                                        radius: 1
                                        color: "#ceddf3"
                                    }
                                }
                            }
                        }
                        Accessible.name: qsTr("Предпросмотр положения компактной панели")
                    }
                    BeamSettingsButton {
                        objectName: "beamCompactReset"
                        text: qsTr("Восстановить настройки панели")
                        onClicked: {
                            StreamingPreferences.beamCompactPosition = 0; StreamingPreferences.beamCompactAutoSize = true
                            StreamingPreferences.beamCompactSize = 100; StreamingPreferences.beamCompactMargin = 30; StreamingPreferences.beamCompactOpacity = 90
                            compactSize.value = 100; compactMargin.value = 30; compactOpacity.value = 90
                        }
                    }
                }
            }
            BeamSettingsGroup {
                objectName: "beamDrawingGroup"
                width: parent.width
                title: qsTr("Рисование · экспериментально")
                Column {
                    anchors.fill: parent; spacing: 8
                    SettingsLabel { width: parent.width; font.pixelSize: 12; text: qsTr("Доступно только в профиле «Рабочий», если на сервере выдано право рисования. Настройки инструмента общие для клиента; клавиатура и мышь от этого права не включаются. Новые линии используют выбранные ниже параметры.") }
                    BeamSettingsComboBox {
                        objectName: "beamDrawingToolChoice"
                        width: Math.min(parent.width, 300)
                        model: [qsTr("Перо"), qsTr("Ластик")]
                        currentIndex: StreamingPreferences.beamDrawingTool
                        onActivated: StreamingPreferences.beamDrawingTool = currentIndex
                        Accessible.name: qsTr("Инструмент рисования")
                    }
                    SettingsLabel { width: parent.width; text: qsTr("Цвет пера") }
                    Flow {
                        width: parent.width; spacing: 8
                        Repeater {
                            model: [0xffca28, 0x42a5f5, 0xff5252, 0x66bb6a, 0xab47bc, 0xffffff, 0x171c23]
                            Button {
                                id: swatch
                                objectName: "beamDrawingColor" + index
                                width: 36; height: 34; hoverEnabled: true; activeFocusOnTab: true
                                checked: StreamingPreferences.beamDrawingColor === modelData
                                onClicked: StreamingPreferences.beamDrawingColor = modelData
                                background: Rectangle { radius: settingsStyle.smallRadius; color: swatch.hovered ? settingsStyle.surfaceHover : settingsStyle.surface; border.width: swatch.checked || swatch.visualFocus ? 2 : 1; border.color: swatch.checked || swatch.visualFocus ? settingsStyle.accent : settingsStyle.border }
                                contentItem: Rectangle { implicitWidth: 18; implicitHeight: 18; color: settingsPage.drawingHex(modelData); radius: settingsStyle.smallRadius; border.width: 1; border.color: settingsStyle.border }
                                padding: 7
                                Accessible.name: qsTr("Цвет %1").arg(settingsPage.drawingHex(modelData))
                                ToolTip.visible: hovered; ToolTip.text: settingsPage.drawingHex(modelData); ToolTip.delay: 500
                            }
                        }
                    }
                    TextField {
                        id: drawingColorInput
                        objectName: "beamDrawingColorInput"
                        width: Math.min(parent.width, 180); height: 36
                        text: settingsPage.drawingHex(StreamingPreferences.beamDrawingColor)
                        validator: RegularExpressionValidator { regularExpression: /^#[0-9a-fA-F]{6}$/ }
                        maximumLength: 7; selectByMouse: true; font.pixelSize: 13
                        color: settingsStyle.text
                        background: Rectangle { radius: settingsStyle.smallRadius; color: settingsStyle.surface; border.width: 1; border.color: drawingColorInput.activeFocus ? settingsStyle.accent : settingsStyle.border }
                        onEditingFinished: {
                            if (acceptableInput) StreamingPreferences.beamDrawingColor = parseInt(text.slice(1), 16)
                            text = settingsPage.drawingHex(StreamingPreferences.beamDrawingColor)
                        }
                        Accessible.name: qsTr("Цвет пера в формате HEX")
                    }
                    Connections {
                        target: StreamingPreferences
                        function onBeamDrawingColorChanged() { if (!drawingColorInput.activeFocus) drawingColorInput.text = settingsPage.drawingHex(StreamingPreferences.beamDrawingColor) }
                    }
                    SettingsLabel { width: parent.width; text: qsTr("Толщина инструмента: %1 пикс.").arg(drawingWidth.value) }
                    SettingsSlider {
                        id: drawingWidth
                        objectName: "beamDrawingWidthSlider"
                        width: parent.width; from: 1; to: 12; stepSize: 1; snapMode: Slider.SnapAlways
                        value: StreamingPreferences.beamDrawingWidth
                        onMoved: StreamingPreferences.beamDrawingWidth = value
                        Accessible.name: qsTr("Толщина инструмента рисования")
                    }
                    SettingsLabel { width: parent.width; text: qsTr("Непрозрачность линий: %1%").arg(drawingOpacity.value) }
                    SettingsSlider {
                        id: drawingOpacity
                        objectName: "beamDrawingOpacitySlider"
                        width: parent.width; from: 20; to: 100; stepSize: 5; snapMode: Slider.SnapAlways
                        value: StreamingPreferences.beamDrawingOpacity
                        onMoved: StreamingPreferences.beamDrawingOpacity = value
                        Accessible.name: qsTr("Непрозрачность линий рисования")
                    }
                    Rectangle {
                        width: parent.width; height: 38; color: settingsStyle.background; radius: settingsStyle.smallRadius
                        Rectangle { anchors.centerIn: parent; width: Math.max(20, parent.width - 40); height: StreamingPreferences.beamDrawingWidth; radius: height / 2; color: settingsPage.drawingHex(StreamingPreferences.beamDrawingColor); opacity: StreamingPreferences.beamDrawingOpacity / 100 }
                        Accessible.name: qsTr("Предпросмотр линии")
                    }
                    SettingsLabel { width: parent.width; text: qsTr("Исчезновение рисунка: %1 с").arg(drawingLifetime.value) }
                    SettingsSlider {
                        id: drawingLifetime
                        objectName: "beamDrawingLifetimeSlider"
                        width: parent.width; from: 1; to: 60; stepSize: 1; snapMode: Slider.SnapAlways
                        value: StreamingPreferences.beamDrawingLifetime
                        onMoved: StreamingPreferences.beamDrawingLifetime = value
                        Accessible.name: qsTr("Время исчезновения рисунка")
                    }
                }
            }
        }
    }

    Component {
        id: networkPage
        Column {
            property Item firstControl: adaptiveNetwork
            spacing: 12
            BeamSettingsGroup {
                width: parent.width
                title: qsTr("Стабильность трансляции")
                font.pixelSize: 13
                Column {
                    anchors.fill: parent
                    spacing: 8
                    SettingsCheckBox {
                        id: adaptiveNetwork
                        objectName: "adaptiveNetwork"
                        width: parent.width
                        text: qsTr("Подстраивать поток при перегрузке сети")
                        font.pixelSize: 13
                        checked: StreamingPreferences.beamAdaptiveNetwork
                        onToggled: StreamingPreferences.beamAdaptiveNetwork = checked
                    }
                    SettingsLabel {
                        width: parent.width
                        wrapMode: Text.Wrap
                        text: qsTr("Выбранные битрейт и FPS остаются верхними пределами. Beam сначала снижает битрейт. Если тяжёлые потери продолжаются на минимуме или кодировщик превышает уменьшенный бюджет, временно снижает FPS, затем постепенно возвращает частоту и качество. Разрешение сохраняется. Требуется поддержка сервера и кодировщика.")
                    }
                }
            }
            BeamSettingsGroup {
                width: parent.width
                title: qsTr("Beam Connect")
                font.pixelSize: 13
                Column {
                    anchors.fill: parent
                    spacing: 8
                    SettingsLabel {
                        width: parent.width
                        wrapMode: Text.Wrap
                        text: qsTr("Соединяйте свои компьютеры через частную сеть Beam Connect. После подключения сети используются обычные пароль или PIN Beam.")
                    }
                    BeamSettingsButton {
                        id: easyTierButton
                        objectName: "easyTierButton"
                        text: qsTr("Открыть Beam Connect")
                        visible: Qt.platform.os === "windows"
                        onClicked: easyTierDialog.open()
                    }
                    BeamEasyTierDialog {
                        id: easyTierDialog
                        objectName: "easyTierDialog"
                        parent: Overlay.overlay
                        viewportWidth: settingsPage.width
                        viewportHeight: settingsPage.height
                    }
                }
            }

            BeamSettingsGroup {
                width: parent.width
                title: qsTr("Поиск и проверка соединения")
                font.pixelSize: 13
                Column {
                    anchors.fill: parent
                    spacing: 8
                    SettingsCheckBox {
                        id: enableMdns
                        objectName: "enableMdns"
                        width: parent.width
                        text: qsTr("Automatically find PCs on the local network (Recommended)")
                        font.pixelSize: 13
                        checked: StreamingPreferences.enableMdns
                        onToggled: {
                            // Restart discovery only when the user changes it.
                            if (StreamingPreferences.enableMdns != checked) {
                                StreamingPreferences.enableMdns = checked

                                // Restart polling so the mDNS change takes effect
                                if (window.pollingActive) {
                                    ComputerManager.stopPollingAsync()
                                    ComputerManager.startPolling()
                                }
                            }
                        }
                    }

                    SettingsCheckBox {
                        id: detectNetworkBlocking
                        objectName: "detectNetworkBlocking"
                        width: parent.width
                        text: qsTr("Automatically detect blocked connections (Recommended)")
                        font.pixelSize: 13
                        checked: StreamingPreferences.detectNetworkBlocking
                        onToggled: {
                            StreamingPreferences.detectNetworkBlocking = checked
                        }
                    }
                }
            }
        }
    }

    Component {
        id: applicationPage
        Column {
            property Item firstControl: appearanceSelector
            spacing: 12
            BeamSettingsGroup {
                objectName: "beamAppearanceGroup"
                width: parent.width
                title: qsTr("Оформление")
                Column {
                    width: parent.width; spacing: 10
                    SettingsLabel { text: qsTr("Стиль интерфейса"); font.pixelSize: 12 }
                    BeamSettingsComboBox {
                        id: appearanceSelector
                        objectName: "beamAppearanceChoice"
                        model: [qsTr("Beam"), qsTr("Неошвейцарская")]
                        currentIndex: StreamingPreferences.beamSwissTheme ? 1 : 0
                        onActivated: {
                            StreamingPreferences.beamSwissTheme = currentIndex === 1
                            StreamingPreferences.save()
                        }
                        Component.onCompleted: recalculateWidth()
                        Accessible.name: qsTr("Стиль интерфейса Beam")
                    }
                    SettingsLabel { text: qsTr("Цветовая схема"); font.pixelSize: 12; topPadding: 4 }
                    Flow {
                        width: parent.width; spacing: 8
                        BeamColorChoice { objectName: "beamSystemChoice"; scheme: StreamingPreferences.BCS_SYSTEM; width: parent.width }
                        BeamColorChoice { objectName: "beamLightChoice"; scheme: StreamingPreferences.BCS_LIGHT; width: (parent.width-8)/2 }
                        BeamColorChoice { objectName: "beamDarkChoice"; scheme: StreamingPreferences.BCS_DARK; width: (parent.width-8)/2 }
                    }
                    SettingsLabel { width: parent.width; font.pixelSize: 12; text: qsTr("Оформление применяется сразу и сохраняется для всех режимов.") }
                }
            }
            BeamSettingsGroup {
                objectName: "beamUpdateGroup"
                visible: AutoUpdateChecker.supported
                width: parent.width
                title: qsTr("Обновления Beam")
                Column {
                    width: parent.width
                    spacing: 8
                    SettingsCheckBox {
                        text: qsTr("Автоматически проверять обновления раз в сутки")
                        checked: AutoUpdateChecker.automatic
                        onToggled: AutoUpdateChecker.automatic = checked
                    }
                    SettingsCheckBox {
                        text: qsTr("Скачивать комплект и запускать установщик автоматически")
                        checked: AutoUpdateChecker.automaticInstall
                        onToggled: AutoUpdateChecker.automaticInstall = checked
                    }
                    SettingsCheckBox {
                        text: qsTr("Предлагать тестовые выпуски")
                        checked: AutoUpdateChecker.includePreview
                        enabled: !AutoUpdateChecker.busy
                        onToggled: AutoUpdateChecker.includePreview = checked
                    }
                    SettingsLabel {
                        width: parent.width
                        wrapMode: Text.WordWrap
                        textFormat: Text.PlainText
                        text: AutoUpdateChecker.status || qsTr("Установка выполняется после завершения Beam. Подключения и настройки сохраняются.")
                    }
                    ProgressBar { width: parent.width; visible: AutoUpdateChecker.busy && AutoUpdateChecker.available; value: AutoUpdateChecker.progress }
                    Flow {
                        width: parent.width; spacing: 8
                        BeamSettingsButton { text: qsTr("Проверить обновления"); enabled: !AutoUpdateChecker.busy; onClicked: AutoUpdateChecker.checkNow() }
                        BeamSettingsButton { text: qsTr("Скачать обновление"); visible: AutoUpdateChecker.available && !AutoUpdateChecker.ready; enabled: !AutoUpdateChecker.busy; onClicked: AutoUpdateChecker.download() }
                        BeamSettingsButton { text: qsTr("Запустить установщик"); visible: AutoUpdateChecker.ready; onClicked: AutoUpdateChecker.installDownloaded() }
                        BeamSettingsButton { text: qsTr("Отменить"); visible: AutoUpdateChecker.busy; onClicked: AutoUpdateChecker.cancel() }
                    }
                }
            }
            BeamSettingsGroup {
                id: uiSettingsGroupBox
                objectName: "uiSettingsGroupBox"
                width: parent.width
                title: qsTr("Настройки приложения")
                font.pixelSize: 13

                Column {
                    anchors.fill: parent
                    spacing: 8

                    SettingsLabel {
                        width: parent.width
                        id: languageTitle
                        objectName: "languageTitle"
                        text: qsTr("Language")
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                    }

                    BeamSettingsComboBox {
                        // ignore setting the index at first, and actually set it when the component is loaded
                        Component.onCompleted: {
                            var saved_language = StreamingPreferences.language
                            currentIndex = 0
                            for (var i = 0; i < languageListModel.count; i++) {
                                var el_language = languageListModel.get(i).val;
                                if (saved_language === el_language) {
                                    currentIndex = i
                                    break
                                }
                            }

                            recalculateWidth()
                        }

                        id: languageComboBox
                        objectName: "languageComboBox"
                        textRole: "text"
                        model: ListModel {
                            id: languageListModel
                            objectName: "languageListModel"
                            ListElement {
                                text: qsTr("Automatic")
                                val: StreamingPreferences.LANG_AUTO
                            }
                            ListElement {
                                text: "Deutsch" // German
                                val: StreamingPreferences.LANG_DE
                            }
                            ListElement {
                                text: "English"
                                val: StreamingPreferences.LANG_EN
                            }
                            ListElement {
                                text: "Français" // French
                                val: StreamingPreferences.LANG_FR
                            }
                            ListElement {
                                text: "简体中文" // Simplified Chinese
                                val: StreamingPreferences.LANG_ZH_CN
                            }
                            ListElement {
                                text: "Norwegian Bokmål"
                                val: StreamingPreferences.LANG_NB_NO
                            }
                            ListElement {
                                text: "русский" // Russian
                                val: StreamingPreferences.LANG_RU
                            }
                            ListElement {
                                text: "Español" // Spanish
                                val: StreamingPreferences.LANG_ES
                            }
                            ListElement {
                                text: "日本語" // Japanese
                                val: StreamingPreferences.LANG_JA
                            }
                            ListElement {
                                text: "Tiếng Việt" // Vietnamese
                                val: StreamingPreferences.LANG_VI
                            }
                            ListElement {
                                text: "ภาษาไทย" // Thai
                                val: StreamingPreferences.LANG_TH
                            }
                            ListElement {
                                text: "한국어" // Korean
                                val: StreamingPreferences.LANG_KO
                            }
                            ListElement {
                                text: "Magyar" // Hungarian
                                val: StreamingPreferences.LANG_HU
                            }
                            ListElement {
                                text: "Nederlands" // Dutch
                                val: StreamingPreferences.LANG_NL
                            }
                            ListElement {
                                text: "Svenska" // Swedish
                                val: StreamingPreferences.LANG_SV
                            }
                            ListElement {
                                text: "Türkçe" // Turkish
                                val: StreamingPreferences.LANG_TR
                            }
                            /* ListElement {
                                text: "Українська" // Ukrainian
                                val: StreamingPreferences.LANG_UK
                            } */
                            ListElement {
                                text: "繁體中文" // Traditional Chinese
                                val: StreamingPreferences.LANG_ZH_TW
                            }
                            ListElement {
                                text: "Português" // Portuguese
                                val: StreamingPreferences.LANG_PT
                            }
                            ListElement {
                                text: "Português do Brasil" // Brazilian Portuguese
                                val: StreamingPreferences.LANG_PT_BR
                            }
                            ListElement {
                                text: "Ελληνικά" // Greek
                                val: StreamingPreferences.LANG_EL
                            }
                            ListElement {
                                text: "Italiano" // Italian
                                val: StreamingPreferences.LANG_IT
                            }
                            /* ListElement {
                                text: "हिन्दी, हिंदी" // Hindi
                                val: StreamingPreferences.LANG_HI
                            } */
                            ListElement {
                                text: "Język polski" // Polish
                                val: StreamingPreferences.LANG_PL
                            }
                            ListElement {
                                text: "Čeština" // Czech
                                val: StreamingPreferences.LANG_CS
                            }
                            /* ListElement {
                                text: "עִבְרִית" // Hebrew
                                val: StreamingPreferences.LANG_HE
                            } */
                            /* ListElement {
                                text: "کرمانجیی خواروو" // Central Kurdish
                                val: StreamingPreferences.LANG_CKB
                            } */
                            /* ListElement {
                                text: "Lietuvių kalba" // Lithuanian
                                val: StreamingPreferences.LANG_LT
                            } */
                            /* ListElement {
                                text: "Eesti" // Estonian
                                val: StreamingPreferences.LANG_ET
                            } */
                            ListElement {
                                text: "Български" // Bulgarian
                                val: StreamingPreferences.LANG_BG
                            }
                            /* ListElement {
                                text: "Esperanto"
                                val: StreamingPreferences.LANG_EO
                            } */
                            ListElement {
                                text: "தமிழ்" // Tamil
                                val: StreamingPreferences.LANG_TA
                            }
                        }
                        // ::onActivated must be used, as it only listens for when the index is changed by a human
                        onActivated : {
                            // Retranslating is expensive, so only do it if the language actually changed
                            var new_language = languageListModel.get(currentIndex).val
                            if (StreamingPreferences.language !== new_language) {
                                StreamingPreferences.language = languageListModel.get(currentIndex).val
                                if (!StreamingPreferences.retranslate()) {
                                    ToolTip.show(qsTr("You must restart Moonlight for this change to take effect"), 5000)
                                }
                                else {
                                    // Force the back operation to pop any AppView pages that exist.
                                    // The AppView stops working after retranslate() for some reason.
                                    window.clearOnBack = true

                                    // Signal other controls to adjust their text
                                    settingsPage.languageChanged()
                                }
                            }
                        }
                    }

                    SettingsLabel {
                        width: parent.width
                        id: uiDisplayModeTitle
                        objectName: "uiDisplayModeTitle"
                        text: qsTr("GUI display mode")
                        font.pixelSize: 13
                        wrapMode: Text.Wrap
                        visible: SystemProperties.hasDesktopEnvironment
                    }

                    BeamSettingsComboBox {
                        // ignore setting the index at first, and actually set it when the component is loaded
                        Component.onCompleted: {
                            if (!visible) {
                                // Do nothing if the control won't even be visible
                                return
                            }

                            var saved_uidisplaymode = StreamingPreferences.uiDisplayMode
                            currentIndex = 0
                            for (var i = 0; i < uiDisplayModeListModel.count; i++) {
                                var el_uidisplaymode = uiDisplayModeListModel.get(i).val;
                                if (saved_uidisplaymode === el_uidisplaymode) {
                                    currentIndex = i
                                    break
                                }
                            }

                            recalculateWidth()
                        }

                        id: uiDisplayModeComboBox
                        objectName: "uiDisplayModeComboBox"
                        visible: SystemProperties.hasDesktopEnvironment
                        textRole: "text"
                        model: ListModel {
                            id: uiDisplayModeListModel
                            objectName: "uiDisplayModeListModel"
                            ListElement {
                                text: qsTr("Windowed")
                                val: StreamingPreferences.UI_WINDOWED
                            }
                            ListElement {
                                text: qsTr("Maximized")
                                val: StreamingPreferences.UI_MAXIMIZED
                            }
                            ListElement {
                                text: qsTr("Fullscreen")
                                val: StreamingPreferences.UI_FULLSCREEN
                            }
                        }
                        // ::onActivated must be used, as it only listens for when the index is changed by a human
                        onActivated : {
                            StreamingPreferences.uiDisplayMode = uiDisplayModeListModel.get(currentIndex).val
                        }
                    }

                    SettingsCheckBox {
                        id: connectionWarningsCheck
                        objectName: "connectionWarningsCheck"
                        width: parent.width
                        text: qsTr("Show connection quality warnings")
                        font.pixelSize: 13
                        checked: StreamingPreferences.connectionWarnings
                        onToggled: {
                            StreamingPreferences.connectionWarnings = checked
                        }
                    }

                    SettingsCheckBox {
                        id: configurationWarningsCheck
                        objectName: "configurationWarningsCheck"
                        width: parent.width
                        text: qsTr("Show configuration warnings")
                        font.pixelSize: 13
                        checked: StreamingPreferences.configurationWarnings
                        onToggled: {
                            StreamingPreferences.configurationWarnings = checked
                        }
                    }

                    SettingsCheckBox {
                        visible: SystemProperties.hasDiscordIntegration
                        id: discordPresenceCheck
                        objectName: "discordPresenceCheck"
                        width: parent.width
                        text: qsTr("Discord Rich Presence integration")
                        font.pixelSize: 13
                        checked: StreamingPreferences.richPresence
                        onToggled: {
                            StreamingPreferences.richPresence = checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Updates your Discord status to display the name of the game you're streaming.")
                    }

                    SettingsCheckBox {
                        id: keepAwakeCheck
                        objectName: "keepAwakeCheck"
                        width: parent.width
                        text: qsTr("Keep the display awake while streaming")
                        font.pixelSize: 13
                        checked: StreamingPreferences.keepAwake
                        onToggled: {
                            StreamingPreferences.keepAwake = checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Prevents the screensaver from starting or the display from going to sleep while streaming.")
                    }
                }
            }
        }
    }
}
