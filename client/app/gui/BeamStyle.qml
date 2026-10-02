import QtQuick 2.9

// Beam: colors and sizes shared by the client's pages.
// Pages create one with `BeamStyle { id: beamStyle }`.
QtObject {
    readonly property color background: "#0F1115"
    readonly property color toolbar: "#12151B"
    readonly property color toolbarBorder: "#222733"
    readonly property color surface: "#171A21"
    readonly property color surfaceHover: "#1D212A"
    readonly property color border: "#262B35"
    readonly property color accent: "#3B82F6"
    readonly property color accentHover: "#5A96F7"
    readonly property color accentSoft: "#1C2F4F"
    readonly property color accentText: "#9CC2FF"
    readonly property color text: "#E8EAEE"
    readonly property color textSecondary: "#8D95A3"
    readonly property color online: "#34C77B"
    readonly property color warning: "#E9A23B"
    readonly property color offline: "#6B7280"
    readonly property color monitor: "#232833"
    readonly property color monitorBorder: "#343B48"

    readonly property int radius: 12
    readonly property int smallRadius: 6
}
