import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

// Beam: server address, user name and password in one form.
// Used on the start screen and in the "connect to server" dialog.
ColumnLayout {
    id: form
    BeamStyle { id: formStyle }

    component ConnectField: TextField {
        id: field
        BeamStyle { id: fieldStyle }
        property string inlineHint: ""
        implicitHeight: 38
        leftPadding: 10; rightPadding: 10; topPadding: 0; bottomPadding: 0
        topInset: 0; bottomInset: 0; leftInset: 0; rightInset: 0
        font.pixelSize: 13; color: fieldStyle.text
        verticalAlignment: TextInput.AlignVCenter
        selectByMouse: true
        background: Rectangle {
            radius: fieldStyle.smallRadius
            color: fieldStyle.background
            border.width: 1; border.color: field.activeFocus ? fieldStyle.accent : fieldStyle.border
        }
        BeamLabel {
            x: field.leftPadding; width: field.availableWidth; height: parent.height
            text: field.inlineHint; color: fieldStyle.textSecondary; font: field.font
            verticalAlignment: Text.AlignVCenter; elide: Text.ElideRight
            visible: field.length === 0 && field.preeditText.length === 0
        }
    }

    signal submitted(string address, string user, string password)

    property bool showButton: true
    property alias address: addressField.text

    spacing: 6

    function submit()
    {
        if (addressField.text.trim() === "" || userField.text === "" || passwordField.text === "") {
            focusFirst()
            return
        }

        submitted(addressField.text.trim(), userField.text, passwordField.text)
        passwordField.clear()
    }

    function focusFirst()
    {
        if (addressField.text.trim() === "") {
            addressField.forceActiveFocus()
        }
        else if (userField.text === "") {
            userField.forceActiveFocus()
        }
        else {
            passwordField.forceActiveFocus()
        }
    }

    function clearPassword()
    {
        passwordField.clear()
    }

    BeamLabel {
        text: qsTr("Адрес сервера или Beam ID")
        color: formStyle.textSecondary
        font.pixelSize: 13
        Layout.topMargin: 4
    }

    ConnectField {
        id: addressField
        Layout.fillWidth: true
        Layout.minimumWidth: 320
        inlineHint: qsTr("IP-адрес, имя или ID, например 482 913 557")
        Accessible.name: qsTr("Адрес сервера или Beam ID")
        inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText

        Keys.onReturnPressed: userField.forceActiveFocus()
        Keys.onEnterPressed: userField.forceActiveFocus()
    }

    BeamLabel {
        text: qsTr("Имя пользователя")
        color: formStyle.textSecondary
        font.pixelSize: 13
        Layout.topMargin: 4
    }

    ConnectField {
        id: userField
        Layout.fillWidth: true
        inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText

        Keys.onReturnPressed: passwordField.forceActiveFocus()
        Keys.onEnterPressed: passwordField.forceActiveFocus()
    }

    BeamLabel {
        text: qsTr("Пароль")
        color: formStyle.textSecondary
        font.pixelSize: 13
        Layout.topMargin: 4
    }

    ConnectField {
        id: passwordField
        Layout.fillWidth: true
        echoMode: TextInput.Password
        inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText

        Keys.onReturnPressed: form.submit()
        Keys.onEnterPressed: form.submit()
    }

    BeamSettingsButton {
        visible: form.showButton
        text: qsTr("Подключиться")
        primary: true
        Layout.fillWidth: true
        Layout.topMargin: 14
        Layout.preferredHeight: 48
        font.pixelSize: 15

        onClicked: form.submit()
    }
}
