import QtQuick 2.15
import StreamingPreferences 1.0
import "BeamPalettes.js" as Palettes

// Style and color scheme are independent. The effective light flag follows
// native system notifications while the selected scheme is System.
QtObject {
    readonly property bool swiss: StreamingPreferences.beamSwissTheme
    readonly property bool dark: !StreamingPreferences.beamLightTheme
    readonly property var colors: Palettes.resolve(swiss, dark)
    readonly property color background: colors.background
    readonly property color toolbar: colors.toolbar
    readonly property color toolbarBorder: colors.toolbarBorder
    readonly property color surface: colors.surface
    readonly property color surfaceHover: colors.surfaceHover
    readonly property color border: colors.border
    readonly property color accent: colors.accent
    readonly property color accentHover: colors.accentHover
    readonly property color accentSoft: colors.accentSoft
    readonly property color accentText: colors.accentText
    readonly property color text: colors.text
    readonly property color textSecondary: colors.textSecondary
    readonly property color online: colors.online
    readonly property color warning: colors.warning
    readonly property color offline: colors.offline
    readonly property color monitor: colors.monitor
    readonly property color monitorBorder: colors.monitorBorder
    readonly property color selectionLine: colors.selectionLine
    readonly property color primaryText: colors.primaryText
    readonly property color primary: swiss ? accent : (dark ? "#3873DD" : "#2864D8")
    readonly property color primaryHover: swiss ? accentHover : (dark ? "#2C63CC" : "#1C53BE")
    readonly property string fontFamily: "Onest"
    readonly property string monoFamily: fontFamily
    readonly property int radius: swiss ? 4 : 14
    readonly property int smallRadius: swiss ? 3 : 8

    function icon(source, onPrimary) {
        var path = source.toString()
        var darkInk = onPrimary ? (swiss && dark) : !dark
        return darkInk && path.indexOf("qrc:/res/") === 0
                ? path.replace("qrc:/res/", "qrc:/res/swiss/") : source
    }
}
