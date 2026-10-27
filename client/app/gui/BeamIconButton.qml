import QtQuick 2.15
import QtQuick.Controls 2.5

NavigableToolButton {
    id: control
    property bool working: false
    BeamStyle { id: style }
    implicitWidth: 38; implicitHeight: 38
    icon.width: 22; icon.height: 22
    icon.color: checked ? "white" : style.text
    background: Rectangle {
        radius: style.smallRadius
        color: control.checked ? style.accent : control.down ? style.accentSoft : control.hovered ? style.surfaceHover : "transparent"
        border.width: control.visualFocus || style.swiss ? 1 : 0
        border.color: style.accent
    }
    opacity: enabled || working ? 1 : 0.45
    RotationAnimator {
        target: control.contentItem
        from: 0; to: 360; duration: 1000
        loops: Animation.Infinite
        running: control.working && control.visible
        onStopped: control.contentItem.rotation = 0
    }
}
