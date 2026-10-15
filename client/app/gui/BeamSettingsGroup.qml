import QtQuick 2.15
import QtQuick.Controls 2.5

GroupBox {
    id: card
    BeamStyle { id: cardStyle }
    padding: 14
    topPadding: label.implicitHeight + 26
    font.pixelSize: 13
    background: Rectangle {
        radius: 12
        color: cardStyle.toolbar
        border.width: 1; border.color: cardStyle.toolbarBorder
    }
    label: Label {
        x: card.leftPadding; y: 12
        width: card.availableWidth
        text: card.title
        color: cardStyle.text
        font.pixelSize: 14; font.weight: Font.DemiBold
        wrapMode: Text.WordWrap
    }
}
