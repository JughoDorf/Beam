import QtQuick 2.9

// Beam: colors and sizes shared by the client's pages.
// Pages create one with `BeamStyle { id: beamStyle }`.
QtObject {
    readonly property color background: "#161A20"
    readonly property color toolbar: "#1B2027"
    readonly property color toolbarBorder: "#343D48"
    readonly property color surface: "#242B34"
    readonly property color surfaceHover: "#2C3541"
    readonly property color border: "#3A444F"
    readonly property color accent: "#3B82F6"
    readonly property color accentHover: "#5A96F7"
    readonly property color accentSoft: "#1C2F4F"
    readonly property color accentText: "#9CC2FF"
    readonly property color text: "#E8EAEE"
    readonly property color textSecondary: "#A3ADB9"
    readonly property color online: "#34C77B"
    readonly property color warning: "#E9A23B"
    readonly property color offline: "#6B7280"
    readonly property color monitor: "#232833"
    readonly property color monitorBorder: "#343B48"

    readonly property int radius: 12
    readonly property int smallRadius: 6
}
