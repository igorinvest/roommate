import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

// Which server the settings below are about, when there are several.
Card {
    id: card

    required property VpnService vpn
    readonly property var servers: vpn.state.servers ?? []

    visible: servers.length > 1
    Layout.fillWidth: true
    Layout.leftMargin: 14
    Layout.rightMargin: 14

    RowLayout {
        spacing: 10
        Label {
            text: qsTr("Server")
            color: Theme.secondary
            leftPadding: 4
        }
        ComboBox {
            readonly property int chosen: card.servers.findIndex(s => s.id === card.vpn.state.chosen)

            model: card.servers.map(s => s.name)
            currentIndex: chosen
            Accessible.name: qsTr("Server")
            Layout.fillWidth: true
            onActivated: at => {
                card.vpn.chooseServer(card.servers[at].id)
                currentIndex = Qt.binding(() => chosen)  // shows what the service says
            }
            // A new list puts it on the first one.
            onModelChanged: currentIndex = Qt.binding(() => chosen)
        }
    }
}
