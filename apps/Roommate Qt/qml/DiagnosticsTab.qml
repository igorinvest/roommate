import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

ColumnLayout {
    id: tab

    required property VpnService vpn
    property bool active: false

    readonly property var transports: ({ reality: "REALITY", ws: "WebSocket", quic: "QUIC" })

    spacing: 10

    Timer {
        interval: 1500
        repeat: true
        running: tab.active
        triggeredOnStart: true
        onTriggered: tab.vpn.readLog()
    }

    Rectangle {
        color: Theme.card
        border.color: Theme.line
        radius: Theme.corner
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.leftMargin: 14
        Layout.rightMargin: 14

        ScrollView {
            anchors.fill: parent
            anchors.margins: 2
            TextArea {
                text: tab.vpn.log.length ? tab.vpn.log.join("\n") : qsTr("No log yet. It fills when Roommate connects.")
                readOnly: true
                selectByMouse: true
                wrapMode: Text.Wrap
                color: Theme.text
                font.family: Qt.platform.os === "windows" ? "Consolas" : "monospace"
                font.pixelSize: Theme.small
                background: null
            }
        }
    }
    RowLayout {
        Layout.leftMargin: 18
        Layout.rightMargin: 14
        Layout.bottomMargin: 14
        Label {
            text: tab.vpn.phase === "connected" && tab.vpn.state.transport ? qsTr("Connected over %1").arg(tab.transports[tab.vpn.state.transport] ?? "") : ""
            color: Theme.secondary
            font.pixelSize: Theme.small
            Layout.fillWidth: true
        }
        AppButton {
            id: copy
            text: copied.running ? qsTr("Copied") : qsTr("Copy Report")
            onClicked: {
                tab.vpn.copyReport()
                copied.restart()
            }
            Timer {
                id: copied
                interval: 1500
            }
        }
    }
}
