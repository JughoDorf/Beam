import QtQuick 2.15
import QtQuick.Controls 2.5
import QtQuick.Window 2.15

AutoResizingComboBox {
    id: choice
    BeamStyle { id: choiceStyle }
    useBeamStyle: true
    maximumWidth: Math.min(parent ? parent.width : 400, 420)
    implicitWidth: Math.min(maximumWidth, Math.max(160, desiredWidth))
    implicitHeight: 36
    leftPadding: 12; rightPadding: 34; topPadding: 0; bottomPadding: 0
    topInset: 0; bottomInset: 0; leftInset: 0; rightInset: 0
    font.pixelSize: 13
    hoverEnabled: true; activeFocusOnTab: true
    background: Rectangle {
        radius: choiceStyle.smallRadius
        color: choice.hovered ? choiceStyle.surfaceHover : choiceStyle.surface
        border.width: 1
        border.color: choice.visualFocus || choice.popup.visible ? choiceStyle.accent : choiceStyle.border
    }
    contentItem: BeamLabel {
        text: choice.displayText; font: choice.font
        color: choiceStyle.text
        verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight
    }
    indicator: Image {
        x: choice.width - width - 12; y: (choice.height-height)/2
        source: choiceStyle.icon("qrc:/res/beam-chevron.svg"); width: 14; height: 14
    }
    delegate: ItemDelegate {
        id: option
        required property int index
        width: choice.width; height: 34
        leftPadding: 12; rightPadding: 12
        text: choice.textAt(index)
        highlighted: choice.highlightedIndex === index
        background: Rectangle { radius: choiceStyle.smallRadius; color: option.highlighted ? choiceStyle.surfaceHover : "transparent" }
        contentItem: BeamLabel {
            id: optionText
            text: option.text
            font.pixelSize: 13; font.weight: choice.currentIndex === option.index ? Font.DemiBold : Font.Normal
            color: choice.currentIndex === option.index ? choiceStyle.accentText : choiceStyle.text
            verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight
        }
        ToolTip.visible: hovered && optionText.truncated
        ToolTip.text: text; ToolTip.delay: 600
    }
    popup: Popup {
        y: choice.height + 4; width: choice.width
        padding: 4; margins: 8
        implicitHeight: Math.min(contentItem.implicitHeight + 8, Math.max(80, Math.min(320, choice.Window.height - 24)))
        font: choice.font
        enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 90 } }
        exit: Transition { NumberAnimation { property: "opacity"; from: 1; to: 0; duration: 70 } }
        background: Rectangle { radius: choiceStyle.smallRadius; color: choiceStyle.toolbar; border.width: 1; border.color: choiceStyle.border }
        contentItem: ListView {
            clip: true; implicitHeight: contentHeight
            model: choice.popup.visible ? choice.delegateModel : null
            currentIndex: choice.highlightedIndex
            highlightMoveDuration: 0
            ScrollIndicator.vertical: ScrollIndicator { }
        }
    }
    opacity: enabled ? 1 : 0.45
}
