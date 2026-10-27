import QtQuick 2.15
import QtQuick.Controls 2.5

CheckBox {
    id: control
    property string hint: ""
    property url iconSource: ""
    property url offIconSource: iconSource
    BeamStyle { id: featureStyle }
    hoverEnabled: true
    activeFocusOnTab: true
    implicitHeight: 34
    implicitWidth: contentItem.implicitWidth + leftPadding + rightPadding
    leftPadding: 10; rightPadding: 10
    topPadding: 6; bottomPadding: 6
    spacing: 7
    indicator: null
    background: Rectangle {
        radius: featureStyle.smallRadius
        color: control.checked ? featureStyle.accentSoft : (control.hovered ? featureStyle.surfaceHover : featureStyle.surface)
        border.width: 1
        // Mouse focus must not make a disabled feature look selected.
        border.color: control.visualFocus ? featureStyle.accentHover : (control.checked ? Qt.tint(featureStyle.border, Qt.rgba(featureStyle.accent.r, featureStyle.accent.g, featureStyle.accent.b, 0.28)) : featureStyle.border)
        Behavior on color { ColorAnimation { duration: 110 } }
    }
    contentItem: Row {
        spacing: control.spacing
        Image {
            objectName: "beamFeatureIcon"
            source: featureStyle.icon(control.checked ? control.iconSource : control.offIconSource)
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
            color: control.checked ? featureStyle.primary : "transparent"
            border.width: control.checked ? 0 : 1
            border.color: featureStyle.textSecondary
            Item {
                anchors.fill: parent
                visible: control.checked
                Rectangle { x: 3; y: 7; width: 5; height: 2; radius: 1; rotation: 45; color: featureStyle.primaryText }
                Rectangle { x: 6; y: 6; width: 8; height: 2; radius: 1; rotation: -45; color: featureStyle.primaryText }
            }
        }
        BeamLabel {
            id: label
            text: control.text
            color: control.checked ? featureStyle.accentText : featureStyle.text
            font.pixelSize: 12; font.weight: Font.Medium
            anchors.verticalCenter: parent.verticalCenter
        }
    }
    opacity: enabled ? 1 : 0.5
    ToolTip.visible: hovered && hint !== ""
    ToolTip.text: hint
    ToolTip.delay: 600
}
