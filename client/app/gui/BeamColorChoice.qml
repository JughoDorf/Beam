import QtQuick 2.15
import QtQuick.Controls 2.5
import StreamingPreferences 1.0

AbstractButton {
    id: control
    property int scheme: StreamingPreferences.BCS_LIGHT
    BeamStyle { id: colorStyle }
    checked: StreamingPreferences.beamColorScheme === scheme
    text: scheme === StreamingPreferences.BCS_SYSTEM ? qsTr("Как в системе")
          : scheme === StreamingPreferences.BCS_LIGHT ? qsTr("Светлая") : qsTr("Тёмная")
    hoverEnabled: true
    activeFocusOnTab: true
    implicitWidth: 180; implicitHeight: 44
    leftPadding: 14; rightPadding: 14
    onClicked: {
        StreamingPreferences.beamColorScheme = scheme
        StreamingPreferences.save()
    }
    Accessible.role: Accessible.RadioButton
    Accessible.name: text
    Accessible.checked: checked
    background: Rectangle {
        radius: colorStyle.smallRadius
        color: control.checked ? colorStyle.accentSoft : control.hovered ? colorStyle.surfaceHover : colorStyle.surface
        border.width: 1
        border.color: control.checked || control.visualFocus ? colorStyle.accent : colorStyle.border
        Behavior on color { ColorAnimation { duration: 120 } }
    }
    contentItem: Row {
        spacing: 10
        Image {
            anchors.verticalCenter: parent.verticalCenter
            width: 18; height: 18
            source: colorStyle.icon(control.scheme === StreamingPreferences.BCS_SYSTEM ? "qrc:/res/desktop_windows-48px.svg"
                    : control.scheme === StreamingPreferences.BCS_LIGHT ? "qrc:/res/beam-sun.svg" : "qrc:/res/beam-moon.svg")
        }
        BeamLabel {
            text: control.text
            color: control.checked ? colorStyle.accentText : colorStyle.text
            font.pixelSize: 13; font.weight: Font.Medium
            anchors.verticalCenter: parent.verticalCenter
        }
    }
}
