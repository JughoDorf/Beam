import QtQuick 2.15
import QtQuick.Controls 2.5

CheckBox {
    id: control
    property string hint: ""
    property url iconSource: ""
    BeamStyle { id: style }
    hoverEnabled: true
    activeFocusOnTab: true
    implicitHeight: 34
    implicitWidth: label.implicitWidth + 46
    leftPadding: 10; rightPadding: 10
    topPadding: 6; bottomPadding: 6
    spacing: 7
    indicator: null
    background: Rectangle {
        radius: 9
        color: control.checked ? style.accentSoft : (control.hovered ? style.surfaceHover : style.surface)
        border.width: 1
        border.color: control.activeFocus ? style.accentHover : (control.checked ? style.accent : style.border)
        Behavior on color { ColorAnimation { duration: 110 } }
    }
    contentItem: Row {
        spacing: control.spacing
        Image {
            source: control.iconSource
            visible: source.toString() !== ""
            width: visible ? 17 : 0; height: 17
            sourceSize.width: 17; sourceSize.height: 17
            anchors.verticalCenter: parent.verticalCenter
            opacity: control.checked ? 1 : 0.8
        }
        Rectangle {
            visible: control.iconSource.toString() === ""
            width: visible ? 14 : 0
            anchors.verticalCenter: parent.verticalCenter
            height: 14; radius: 7
            color: control.checked ? style.accent : "transparent"
            border.width: control.checked ? 0 : 1
            border.color: style.textSecondary
            Item {
                anchors.fill: parent
                visible: control.checked
                Rectangle { x: 3; y: 7; width: 5; height: 2; radius: 1; rotation: 45; color: "white" }
                Rectangle { x: 6; y: 6; width: 8; height: 2; radius: 1; rotation: -45; color: "white" }
            }
        }
        Label {
            id: label
            text: control.text
            color: control.checked ? style.accentText : style.text
            font.pixelSize: 12; font.weight: Font.DemiBold
            anchors.verticalCenter: parent.verticalCenter
        }
    }
    opacity: enabled ? 1 : 0.5
    ToolTip.visible: hovered && hint !== ""
    ToolTip.text: hint
    ToolTip.delay: 600
}
