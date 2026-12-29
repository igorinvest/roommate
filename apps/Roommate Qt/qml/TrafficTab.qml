import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

// What goes through Roommate: everything, or services chosen from the server's list, which can be long.
ColumnLayout {
    id: tab

    required property VpnService vpn
    readonly property var state: vpn.state
    readonly property bool several: (state.servers ?? []).filter(s => s.on).length > 1
    readonly property bool choosing: (several || state.routing === "listed") && vpn.services.total > 0
    // The choice that was refused: "listed" or "full".
    property string refused: ""

    onStateChanged: refused = ""
    spacing: 8

    // Why this server cannot do it, or nothing.
    function problem(routing) {
        if (routing === "full" && state.offers_everything === false)
            return qsTr("This server carries only the services in its list. With Everything, other sites would not open. Use Chosen services.")
        if (routing === "listed" && state.offers_everything === true)
            return qsTr("This server has no list of services: it carries everything. Use Everything.")
        return ""
    }
    function pick(routing) {
        refused = problem(routing) ? routing : ""
        if (!refused)
            vpn.change({ routing: routing })
    }

    ServerChoice { vpn: tab.vpn }
    AskingNote { vpn: tab.vpn }

    FootNote {
        visible: tab.several
        text: tab.state.offers_everything === true
              ? qsTr("This server has no list of services: it carries every site that no server above it has.")
              : tab.vpn.services.total === 0
              ? qsTr("This server has not said yet which services it has.")
              : qsTr("The services below go to this server, unless one above it in Servers has them too.")
    }
    Card {
        visible: !tab.several
        Layout.fillWidth: true
        Layout.leftMargin: 14
        Layout.rightMargin: 14
        Label {
            text: qsTr("Send through Roommate")
            color: Theme.secondary
            font.pixelSize: Theme.small
            leftPadding: 4
        }
        ChoiceRow {
            text: qsTr("Chosen services")
            checked: tab.state.routing === "listed"
            onPicked: tab.pick("listed")
        }
        ChoiceRow {
            text: qsTr("Everything")
            checked: tab.state.routing === "full"
            onPicked: tab.pick("full")
        }
        ProblemText {
            text: tab.problem(tab.refused || (tab.state.routing ?? ""))
            visible: text !== ""
        }
    }
    FootNote {
        visible: !tab.several
        text: (tab.state.routing === "listed"
               ? qsTr("Only the services you choose go through Roommate. Everything else goes directly, at full speed.")
               : qsTr("All traffic from this computer goes through Roommate."))
              + (tab.vpn.phase === "connected" ? " " + qsTr("Switching between the two reconnects Roommate.") : "")
    }

    RowLayout {
        visible: tab.choosing
        spacing: 8
        Layout.fillWidth: true
        Layout.leftMargin: 14
        Layout.rightMargin: 14

        InputField {
            placeholderText: qsTr("Search %1 services").arg(tab.vpn.services.total)
            Layout.fillWidth: true
            onTextChanged: tab.vpn.services.search = text
        }
        AppButton {
            text: qsTr("On (%1)").arg(tab.vpn.services.totalOn)
            checkable: true
            checked: tab.vpn.services.onlyOn
            onToggled: tab.vpn.services.onlyOn = checked
            Accessible.description: qsTr("Show only the services that are on")
        }
        AppButton {
            text: qsTr("Change")
            enabled: tab.vpn.services.shown > 0
            onClicked: changes.popup(this, 0, height + 4)

            Menu {
                id: changes
                MenuItem {
                    text: qsTr("Turn On %1 Shown").arg(tab.vpn.services.shown)
                    onTriggered: tab.vpn.select(tab.vpn.services.shownIds(), true)
                }
                MenuItem {
                    text: qsTr("Turn Off %1 Shown").arg(tab.vpn.services.shown)
                    enabled: tab.vpn.services.othersOn
                    onTriggered: tab.vpn.select(tab.vpn.services.shownIds(), false)
                }
            }
        }
    }

    Rectangle {
        visible: tab.choosing
        color: Theme.card
        border.color: Theme.line
        radius: Theme.corner
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.leftMargin: 14
        Layout.rightMargin: 14
        Layout.bottomMargin: 14

        ListView {
            id: list
            anchors.fill: parent
            anchors.margins: 1
            clip: true
            model: tab.vpn.services
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

            delegate: SwitchRow {
                required property string serviceId
                required property string name
                required property bool on

                readonly property bool lastOne: on && tab.vpn.services.totalOn === 1

                width: list.width
                leftPadding: 14
                rightPadding: 18
                text: name
                checked: on
                enabled: !lastOne
                onPicked: value => tab.vpn.select([serviceId], value)
            }

            Label {
                visible: list.count === 0
                anchors.centerIn: parent
                width: parent.width - 40
                text: tab.vpn.services.search.trim() ? qsTr("Nothing matches “%1”.").arg(tab.vpn.services.search.trim())
                                                     : qsTr("No services are on.")
                color: Theme.secondary
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
            }
        }
    }
    FootNote {
        visible: tab.choosing && tab.vpn.services.totalOn === 1
        text: qsTr("At least one service stays on.")
        Layout.bottomMargin: 10
    }
    Item {
        visible: !tab.choosing
        Layout.fillHeight: true
    }
}
