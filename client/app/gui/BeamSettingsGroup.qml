import QtQuick 2.15
import QtQuick.Controls 2.5

GroupBox {
    id: card
    BeamStyle { id: cardStyle }
    padding: 14
    topPadding: label.implicitHeight + 26
    font.pixelSize: 13
    background: Rectangle {
        radius: cardStyle.radius
        color: cardStyle.surface
        border.width: 1; border.color: cardStyle.surfaceBorder
        Rectangle { visible: cardStyle.swiss; x: 14; y: 0; height: 2; width: 28; color: cardStyle.selectionLine }
    }
    label: BeamLabel {
        x: card.leftPadding; y: 12
        width: card.availableWidth
        text: card.title
        color: cardStyle.text
        font.pixelSize: cardStyle.swiss ? 16 : 15; font.weight: Font.DemiBold
        wrapMode: Text.WordWrap
    }
}
