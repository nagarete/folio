import QtQuick
import QtQuick.Layouts

// Over the Network view: a server's address to connect to, and for the
// server selected below, the button that disconnects from it.
Rectangle {
    id: bar

    // The pane it's in.
    property var pane: null
    readonly property bool typing: address.activeFocus
    readonly property var server: {
        places.network.servers // Asked again when a server comes or goes.
        return bar.pane && bar.pane.current.path ? places.network.server(bar.pane.current.path) : ({})
    }

    implicitHeight: row.implicitHeight + 20
    color: Qt.alpha(theme.foreground, 0.04)

    function edit() {
        address.forceActiveFocus()
        address.selectAll()
    }
    function connectNow() {
        if (address.text.trim().length > 0 && backend.connectTo(address.text)) {
            address.text = ""
            bar.pane.focusView()
        }
    }

    RowLayout {
        id: row
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        anchors.leftMargin: 24
        anchors.rightMargin: 24
        spacing: 10

        PlainField {
            id: address
            objectName: "serverAddress"
            Layout.fillWidth: true
            Layout.minimumWidth: 80
            enabled: backend.connecting !== true
            placeholderText: qsTr("Connect to server, like smb://nas/media or sftp://server")
            onAccepted: bar.connectNow()
            Keys.onEscapePressed: bar.pane.focusView()
            Keys.onDownPressed: bar.pane.focusView()
        }
        PlainButton {
            objectName: "connectButton"
            enabled: address.text.trim().length > 0 && backend.connecting !== true
            opacity: enabled ? 1 : 0.5
            text: qsTr("Connect")
            primary: true
            onClicked: bar.connectNow()
        }
        PlainButton {
            objectName: "disconnectButton"
            visible: !!bar.server.connected
            text: qsTr("Disconnect")
            onClicked: { backend.dismissMessage(); places.network.disconnectFrom(bar.server.path) }
        }
    }
}
