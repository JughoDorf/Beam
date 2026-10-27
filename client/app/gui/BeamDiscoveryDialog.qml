import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3
import ComputerManager 1.0
import BeamDiscovery 1.0

Dialog {
    id: dialog
    title: qsTr("Поиск серверов в LAN и VPN")
    modal: true
    implicitWidth: 540
    implicitHeight: 430
    width: Math.max(0, Math.min(implicitWidth, parent.width - 24))
    height: Math.max(0, Math.min(implicitHeight, parent.height - 24))
    anchors.centerIn: parent
    BeamStyle { id: style }
    background: Rectangle { color: style.surface; radius: style.radius; border.color: style.border }
    header: BeamLabel { text: dialog.title; padding: 16; color: style.text; font.pixelSize: 18; font.weight: Font.DemiBold; elide: Text.ElideRight }
    footer: DialogButtonBox {
        BeamSettingsButton { text: qsTr("Закрыть"); DialogButtonBox.buttonRole: DialogButtonBox.RejectRole }
        onRejected: dialog.close()
    }
    onClosed: ComputerManager.discovery.cancel()
    onOpened: {
        var networks = ComputerManager.discovery.networks()
        networkBox.model = networks
        if (targets.text === "" && networks.length > 0) targets.text = networks[0].split(" — ")[0]
    }
    contentItem: ColumnLayout {
        spacing: 8
        BeamLabel {
            Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 12
            text: qsTr("Для VPN без multicast: укажите подсеть или IP нужных ПК через запятую. Поиск не требует входа. Для Tailscale /32 проверьте адреса участников. Порт должен совпадать с портом сервера.")
        }
        BeamSettingsComboBox {
            id: networkBox; Layout.fillWidth: true; Layout.preferredHeight: 40
            onActivated: targets.text = currentText.split(" — ")[0]
        }
        RowLayout {
            TextField { id: targets; Layout.fillWidth: true; Layout.preferredHeight: 40; placeholderText: "192.168.1.0/24"; enabled: !ComputerManager.discovery.busy }
            SpinBox { id: port; from: 1; to: 65535; value: 49000; editable: true; enabled: !ComputerManager.discovery.busy; Layout.preferredWidth: 176; Layout.preferredHeight: 40 }
        }
        RowLayout {
            BeamSettingsButton {
                Layout.preferredHeight: 34
                text: ComputerManager.discovery.busy ? qsTr("Остановить") : qsTr("Найти")
                onClicked: ComputerManager.discovery.busy ? ComputerManager.discovery.cancel() : ComputerManager.discovery.start(targets.text, port.value)
            }
            BeamLabel { Layout.fillWidth: true; text: qsTr("Проверено %1 из %2 · Найдено %3").arg(ComputerManager.discovery.completed).arg(ComputerManager.discovery.total).arg(ComputerManager.discovery.results.length); font.pixelSize: 12; wrapMode: Text.Wrap }
        }
        BeamLabel { Layout.fillWidth: true; visible: text !== ""; text: ComputerManager.discovery.error; color: style.warning; wrapMode: Text.Wrap }
        ListView {
            Layout.fillWidth: true; Layout.fillHeight: true; clip: true
            model: ComputerManager.discovery.results; spacing: 6
            delegate: BeamSettingsButton {
                width: ListView.view.width
                text: modelData.name + " · " + modelData.address + qsTr(" · Добавить")
                onClicked: { ComputerManager.addNewHostManually(modelData.address); dialog.close() }
            }
        }
        BeamLabel {
            Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 11
            text: qsTr("Большая VPN-подсеть не сканируется целиком: до 1024 адресов за поиск. Маршрут и разрешение доступа между участниками должны быть настроены в VPN.")
        }
    }
}
