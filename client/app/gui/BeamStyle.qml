import QtQuick 2.9
import StreamingPreferences 1.0

// Appearance only: stream profiles and the in-session renderer are independent.
QtObject {
    readonly property bool swiss: StreamingPreferences.beamSwissTheme
    readonly property color background: swiss ? "#F2F1EE" : "#161A20"
    readonly property color toolbar: swiss ? "#F2F1EE" : "#1B2027"
    readonly property color toolbarBorder: swiss ? "#CFCDC7" : "#343D48"
    readonly property color surface: swiss ? "#F5F4F1" : "#242B34"
    readonly property color surfaceHover: swiss ? "#EAE7E1" : "#2C3541"
    readonly property color border: swiss ? "#CBC9C3" : "#3A444F"
    readonly property color accent: swiss ? "#141517" : "#3B82F6"
    readonly property color accentHover: swiss ? "#363638" : "#5A96F7"
    readonly property color accentSoft: swiss ? "#E4E1DB" : "#1C2F4F"
    readonly property color accentText: swiss ? "#151618" : "#9CC2FF"
    readonly property color text: swiss ? "#141517" : "#E8EAEE"
    readonly property color textSecondary: swiss ? "#686866" : "#A3ADB9"
    readonly property color online: swiss ? "#27784B" : "#34C77B"
    readonly property color warning: swiss ? "#AA4A14" : "#E9A23B"
    readonly property color offline: swiss ? "#858580" : "#6B7280"
    readonly property color monitor: swiss ? "#E5E3DE" : "#232833"
    readonly property color monitorBorder: swiss ? "#C8C5BE" : "#343B48"
    readonly property color selectionLine: swiss ? "#E76B26" : accent
    readonly property string fontFamily: swiss ? "Arial" : Qt.application.font.family
    readonly property string monoFamily: swiss ? "Consolas" : Qt.application.font.family
    readonly property int radius: swiss ? 0 : 12
    readonly property int smallRadius: swiss ? 0 : 6

    // Small SVG variants need no effect shaders or extra offscreen render layers.
    function icon(source, inverted) {
        var path = source.toString()
        return swiss && !inverted && path.indexOf("qrc:/res/") === 0
                ? path.replace("qrc:/res/", "qrc:/res/swiss/") : source
    }
}
