import QtQuick 2.15
import QtQuick.Controls 2.5

Button {
    id: control
    property bool primary: false
    BeamStyle { id: buttonStyle }
    implicitWidth: Math.min(Math.max(90, implicitContentWidth + 24), parent ? parent.width : 400)
    implicitHeight: Math.max(34, implicitContentHeight + 12)
    padding: 0
    leftPadding: 12; rightPadding: 12; topPadding: 6; bottomPadding: 6
    topInset: 0; bottomInset: 0; leftInset: 0; rightInset: 0
    hoverEnabled: true; activeFocusOnTab: true
    font.pixelSize: 13; font.weight: Font.Medium
    background: Rectangle {
        radius: buttonStyle.smallRadius
        color: control.primary ? (control.hovered ? buttonStyle.primaryHover : buttonStyle.primary) : control.checked ? buttonStyle.accentSoft : control.down || control.hovered ? buttonStyle.surfaceHover : buttonStyle.surface
        border.width: 1
        border.color: control.checked || control.visualFocus ? buttonStyle.accent : buttonStyle.border
    }
    contentItem: BeamLabel {
        text: control.text; font: control.font
        color: control.primary ? buttonStyle.primaryText : control.checked ? buttonStyle.accentText : buttonStyle.text
        horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
        wrapMode: Text.WordWrap
    }
    opacity: enabled ? 1 : 0.45
}
