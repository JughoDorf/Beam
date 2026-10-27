import QtQuick 2.15
import QtQuick.Controls 2.5
import QtQuick.Layouts 1.3
import QtQuick.Window 2.15
import StreamingPreferences 1.0

AbstractButton {
    id: control
    signal settingsRequested()
    BeamStyle { id: parameterStyle }
    implicitHeight: 34
    implicitWidth: summary.implicitWidth + 48
    leftPadding: 12; rightPadding: 12; topPadding: 0; bottomPadding: 0
    hoverEnabled: true; activeFocusOnTab: true
    onClicked: parameters.open()
    background: Rectangle {
        radius: parameterStyle.smallRadius
        color: control.down || parameters.visible ? parameterStyle.surfaceHover : control.hovered ? parameterStyle.surfaceHover : parameterStyle.surface
        border.width: 1
        border.color: control.visualFocus || parameters.visible ? parameterStyle.accent : parameterStyle.border
    }
    contentItem: Row {
        spacing: 8
        BeamLabel {
            id: summary
            anchors.verticalCenter: parent.verticalCenter
            text: StreamingPreferences.width + " × " + StreamingPreferences.height + " · " + StreamingPreferences.fps + " FPS"
            color: parameterStyle.text; font.pixelSize: 12; font.weight: Font.DemiBold
        }
        Image { source: parameterStyle.icon("qrc:/res/beam-chevron.svg"); width: 14; height: 14; anchors.verticalCenter: parent.verticalCenter }
    }
    ToolTip.visible: hovered; ToolTip.delay: 600
    ToolTip.text: qsTr("Параметры следующего подключения. Фактические FPS — в статистике сеанса.")
    Accessible.name: qsTr("Разрешение и частота кадров: %1").arg(summary.text)

    // Resolution and FPS remain independent; selecting the current value must
    // preserve a manually chosen bitrate, including when automatic bitrate is on.
    function apply(w, h, fps) {
        if (StreamingPreferences.width === w && StreamingPreferences.height === h && StreamingPreferences.fps === fps) return
        StreamingPreferences.width = w; StreamingPreferences.height = h; StreamingPreferences.fps = fps
        if (StreamingPreferences.autoAdjustBitrate)
            StreamingPreferences.bitrateKbps = StreamingPreferences.getDefaultBitrate(w, h, fps, StreamingPreferences.enableYUV444)
        StreamingPreferences.save()
    }

    Popup {
        id: parameters
        objectName: "beamParametersPopup"
        parent: Overlay.overlay
        width: Math.min(304, parent.width - 16)
        padding: 16
        modal: false; focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 90 } }
        exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 70 } }
        function reposition() {
            var anchor = control.mapToItem(parent, control.width, control.height)
            x = Math.max(8, Math.min(anchor.x - width, parent.width - width - 8))
            y = Math.max(8, Math.min(anchor.y + 6, parent.height - height - 8))
        }
        onAboutToShow: reposition()
        onOpened: if (control.visualFocus) resolution.forceActiveFocus(Qt.TabFocusReason)
        background: Rectangle { color: parameterStyle.toolbar; radius: parameterStyle.smallRadius; border.width: 1; border.color: parameterStyle.border }
        contentItem: ColumnLayout {
            spacing: 8
            BeamLabel { text: qsTr("Разрешение"); color: parameterStyle.text; font.pixelSize: 13; font.weight: Font.DemiBold }
            ParameterChoice {
                id: resolution
                objectName: "beamResolutionChoice"
                Accessible.name: qsTr("Разрешение следующего подключения")
                Layout.fillWidth: true
                model: {
                    var sizes = [{w:1280,h:720}, {w:1920,h:1080}, {w:2560,h:1440}, {w:3840,h:2160}]
                    var found = false
                    for (var i=0; i<sizes.length; ++i) {
                        sizes[i].label = sizes[i].w + " × " + sizes[i].h
                        if (sizes[i].w === StreamingPreferences.width && sizes[i].h === StreamingPreferences.height) found = true
                    }
                    if (!found) sizes.push({w:StreamingPreferences.width,h:StreamingPreferences.height,
                        label:StreamingPreferences.width + " × " + StreamingPreferences.height})
                    return sizes
                }
                currentIndex: {
                    for (var i=0; i<model.length; ++i)
                        if (model[i].w === StreamingPreferences.width && model[i].h === StreamingPreferences.height) return i
                    return -1
                }
                onActivated: function(index) { control.apply(model[index].w, model[index].h, StreamingPreferences.fps) }
            }
            BeamLabel {
                Layout.topMargin: 6
                text: qsTr("Частота кадров"); color: parameterStyle.text; font.pixelSize: 13; font.weight: Font.DemiBold
            }
            ParameterChoice {
                id: frameRate
                objectName: "beamFpsChoice"
                Accessible.name: qsTr("Частота кадров следующего подключения")
                Layout.fillWidth: true
                model: {
                    var rates = [30,60,75,90,120,144,165,240]
                    if (rates.indexOf(StreamingPreferences.fps) === -1) rates.push(StreamingPreferences.fps)
                    rates.sort(function(a,b) { return a-b })
                    return rates.map(function(fps) { return {fps:fps,label:fps + " FPS"} })
                }
                currentIndex: {
                    for (var i=0; i<model.length; ++i) if (model[i].fps === StreamingPreferences.fps) return i
                    return -1
                }
                onActivated: function(index) { control.apply(StreamingPreferences.width, StreamingPreferences.height, model[index].fps) }
            }
            BeamLabel {
                objectName: "beamSelectedBitrate"
                Layout.fillWidth: true; Layout.topMargin: 6
                text: qsTr("Битрейт: %1 Мбит/с · %2")
                    .arg((StreamingPreferences.bitrateKbps / 1000).toLocaleString(Qt.locale(), 'f', 1))
                    .arg(StreamingPreferences.autoAdjustBitrate ? qsTr("Авто") : qsTr("Вручную"))
                color: parameterStyle.textSecondary; font.pixelSize: 12
                wrapMode: Text.Wrap
            }
            AbstractButton {
                id: more
                Layout.fillWidth: true; implicitHeight: 30; Layout.topMargin: 4
                hoverEnabled: true; activeFocusOnTab: true
                background: Rectangle { radius: parameterStyle.smallRadius; color: more.hovered || more.visualFocus ? parameterStyle.surfaceHover : "transparent" }
                contentItem: BeamLabel {
                    text: qsTr("Все параметры →"); color: parameterStyle.accentText; font.pixelSize: 12
                    verticalAlignment: Text.AlignVCenter
                }
                onClicked: { parameters.close(); control.settingsRequested() }
            }
        }
    }
    Connections {
        target: control.Window.window
        function onWidthChanged() { if (parameters.visible) parameters.reposition() }
        function onHeightChanged() { if (parameters.visible) parameters.reposition() }
    }
    component ParameterChoice: ComboBox {
        id: choice
        textRole: "label"
        implicitHeight: 36
        leftPadding: 12; rightPadding: 32; topPadding: 0; bottomPadding: 0
        topInset: 0; bottomInset: 0
        font.pixelSize: 13
        background: Rectangle {
            radius: parameterStyle.smallRadius; color: choice.hovered ? parameterStyle.surfaceHover : parameterStyle.surface
            border.width: 1; border.color: choice.visualFocus || choice.popup.visible ? parameterStyle.accent : parameterStyle.border
        }
        contentItem: BeamLabel {
            text: choice.displayText; color: parameterStyle.text; font: choice.font
            verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight
        }
        indicator: Image {
            x: choice.width - width - 12; y: (choice.height-height)/2
            source: parameterStyle.icon("qrc:/res/beam-chevron.svg"); width: 14; height: 14
        }
        delegate: ItemDelegate {
            id: option
            required property var modelData
            required property int index
            width: choice.width
            height: 36
            highlighted: choice.highlightedIndex === index
            leftPadding: 12; rightPadding: 12
            background: Rectangle {
                radius: parameterStyle.smallRadius
                color: option.highlighted ? parameterStyle.surfaceHover : "transparent"
            }
            contentItem: BeamLabel {
                text: option.modelData.label; color: choice.currentIndex === option.index ? parameterStyle.accentText : parameterStyle.text
                font.pixelSize: 13; font.weight: choice.currentIndex === option.index ? Font.DemiBold : Font.Normal
                verticalAlignment: Text.AlignVCenter
            }
        }
        popup: Popup {
            objectName: choice.objectName + "Popup"
            y: choice.height + 4
            width: choice.width
            padding: 4
            margins: 8
            enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 80 } }
            exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 60 } }
            implicitHeight: Math.min(contentItem.implicitHeight + 8, 256)
            background: Rectangle { color: parameterStyle.toolbar; radius: parameterStyle.smallRadius; border.width: 1; border.color: parameterStyle.border }
            contentItem: ListView {
                clip: true
                implicitHeight: contentHeight
                model: choice.popup.visible ? choice.delegateModel : null
                currentIndex: choice.highlightedIndex
                ScrollIndicator.vertical: ScrollIndicator { }
            }
        }
    }
}
