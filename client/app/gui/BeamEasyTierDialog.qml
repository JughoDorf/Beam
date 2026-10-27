import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.2
import BeamEasyTier 1.0
import ComputerManager 1.0

NavigableDialog {
    id: dialog
    BeamStyle { id: connectStyle }
    title: qsTr("Beam Connect")
    property real viewportWidth: 620
    property real viewportHeight: 700
    readonly property var nodeCheck: BeamEasyTier.state.node_check || ({})
    readonly property bool checking: !!nodeCheck.checking
    // Use the settings page's viewport, not the popup window's own overlay.
    width: Math.min(viewportWidth - 32, 620)
    height: Math.min(viewportHeight - 32, 700)
    standardButtons: Dialog.Close
    // The status is read from disk only while this window is shown.
    onAboutToShow: BeamEasyTier.active = true
    onClosed: BeamEasyTier.active = false
    contentItem: ScrollView {
      clip: true
      implicitHeight: form.implicitHeight
      contentWidth: availableWidth
      contentHeight: form.implicitHeight
    ColumnLayout {
        id: form
        width: dialog.availableWidth
        spacing: 12
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; text: qsTr("Проще всего подключиться по ID: введите ID компьютера на главном экране вместо адреса сервера. Приглашение из веб-панели сервера («Интернет → Beam Connect») нужно для сетей без ID.") }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; visible: !BeamEasyTier.state.installed; text: qsTr("Установите клиент Beam с компонентом «Подключение по ID» или модуль BeamConnectSetup.") }
        TextArea {
            id: invitation
            Layout.fillWidth: true; Layout.preferredHeight: 100
            placeholderText: "beam-easytier:v1:…"
            wrapMode: TextEdit.WrapAnywhere; selectByMouse: true
        }
        Button {
            text: qsTr("Импортировать приглашение")
            enabled: invitation.text.trim().length > 0 && !checking && !BeamEasyTier.state.running && !BeamEasyTier.state.busy
            onClicked: { BeamEasyTier.importInvitation(invitation.text); if (BeamEasyTier.state.configured && !BeamEasyTier.state.error) invitation.clear() }
        }
        BeamLabel {
            Layout.fillWidth: true; wrapMode: Text.Wrap; font.bold: true
            text: BeamEasyTier.state.busy ? qsTr("Ожидаем подтверждения Windows…") :
                  BeamEasyTier.state.running ? (BeamEasyTier.state.ready ? (BeamEasyTier.state.route || qsTr("Адаптер готов, ожидаем сервер")) : qsTr("Запускаем сеть…")) : qsTr("Сеть отключена")
        }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; visible: !!BeamEasyTier.state.id; text: qsTr("Сеть компьютера с ID ") + (BeamEasyTier.state.id || "") }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; visible: !!BeamEasyTier.state.address; text: qsTr("Адрес сервера: ") + (BeamEasyTier.state.address || "") + (BeamEasyTier.state.ping ? " · " + BeamEasyTier.state.ping + " мс" : "") }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; visible: !!BeamEasyTier.state.transport; text: qsTr("Доступные транспорты: ") + (BeamEasyTier.state.transport || "") + (BeamEasyTier.state.probe_loss ? qsTr(" · Потери проверочных пакетов: ") + BeamEasyTier.state.probe_loss : "") }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; visible: BeamEasyTier.state.running; text: qsTr("Beam автоматически устанавливает прямую связь. Если она недоступна, используется ретранслятор, когда это разрешено сервером.") }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; visible: !!BeamEasyTier.state.external_ips && BeamEasyTier.state.external_ips.length > 0; text: qsTr("Внешние адреса этого ПК: ") + (BeamEasyTier.state.external_ips || []).join(", ") + qsTr(". Наличие адреса не подтверждает доступность входящих соединений.") }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; visible: !!BeamEasyTier.state.tcp_only; text: qsTr("Прямое соединение использует TCP. При потерях в сети повторная передача может задерживать видео. Для прямого UDP проверьте, что сети обеих машин разрешают UDP.") }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; color: connectStyle.warning; visible: !!BeamEasyTier.state.error; text: BeamEasyTier.state.error || "" }
        Flow {
            Layout.fillWidth: true; spacing: 8
            Button { text: qsTr("Подключить сеть"); enabled: !dialog.checking && BeamEasyTier.state.installed && BeamEasyTier.state.configured && !BeamEasyTier.state.running && !BeamEasyTier.state.busy; onClicked: BeamEasyTier.start() }
            Button { text: dialog.checking ? qsTr("Проверяем узлы…") : qsTr("Проверить узлы приглашения"); enabled: !dialog.checking && BeamEasyTier.state.installed && BeamEasyTier.state.configured && !BeamEasyTier.state.running && !BeamEasyTier.state.busy; onClicked: BeamEasyTier.checkNodes() }
            Button { text: dialog.checking ? qsTr("Остановить проверку") : qsTr("Отключить сеть"); enabled: (dialog.checking || BeamEasyTier.state.running) && !BeamEasyTier.state.busy; onClicked: BeamEasyTier.stop() }
            Button { text: qsTr("Добавить сервер в Beam"); enabled: BeamEasyTier.state.running && BeamEasyTier.state.ready && BeamEasyTier.state.server_connected; onClicked: { ComputerManager.addNewHostManually(BeamEasyTier.state.address); dialog.close() } }
        }
        Repeater {
            model: dialog.nodeCheck.nodes || []
            BeamLabel {
                required property var modelData
                Layout.fillWidth: true; wrapMode: Text.WrapAnywhere
                text: modelData.uri + " · " + (modelData.reachable ? qsTr("Доступен") + (modelData.latency_ms > 0 ? " · " + Math.round(modelData.latency_ms) + " мс" : "") : qsTr("Не отвечает"))
            }
        }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; color: connectStyle.warning; visible: !!dialog.nodeCheck.error; text: qsTr("Установите обновлённый модуль Beam Connect для проверки узлов.") }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; visible: !dialog.checking && !!dialog.nodeCheck.nodes && dialog.nodeCheck.nodes.length > 0 && !dialog.nodeCheck.recommended; text: qsTr("Узлы приглашения не ответили. На сервере подберите рабочие узлы, сохраните сеть и импортируйте новое приглашение.") }
        BeamLabel { Layout.fillWidth: true; wrapMode: Text.Wrap; font.pixelSize: 12; text: qsTr("Приглашение содержит ключ частной сети. Передавайте его своим устройствам. Запуск виртуального адаптера требует подтверждения Windows. При закрытии клиента сеть отключается.") }
    }
    }
}
