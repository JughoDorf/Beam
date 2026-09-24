import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

// Beam: server address, user name and password in one form.
// Used on the start screen and in the "connect to server" dialog.
ColumnLayout {
    id: form

    signal submitted(string address, string user, string password)

    property bool showButton: true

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

    Label {
        text: qsTr("Адрес сервера")
        font.bold: true
    }

    TextField {
        id: addressField
        Layout.fillWidth: true
        Layout.minimumWidth: 320
        placeholderText: qsTr("IP-адрес или имя, например 192.168.1.10")
        inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText

        Keys.onReturnPressed: userField.forceActiveFocus()
        Keys.onEnterPressed: userField.forceActiveFocus()
    }

    Label {
        text: qsTr("Имя пользователя")
        font.bold: true
    }

    TextField {
        id: userField
        Layout.fillWidth: true
        inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText

        Keys.onReturnPressed: passwordField.forceActiveFocus()
        Keys.onEnterPressed: passwordField.forceActiveFocus()
    }

    Label {
        text: qsTr("Пароль")
        font.bold: true
    }

    TextField {
        id: passwordField
        Layout.fillWidth: true
        echoMode: TextInput.Password
        inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText

        Keys.onReturnPressed: form.submit()
        Keys.onEnterPressed: form.submit()
    }

    Button {
        visible: form.showButton
        text: qsTr("Подключиться")
        Layout.alignment: Qt.AlignRight
        Layout.topMargin: 6

        onClicked: form.submit()
    }
}
