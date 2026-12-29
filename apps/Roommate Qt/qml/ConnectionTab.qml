import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

// How this computer reaches the server. Every kind is listed; one the server does not have says so when picked, and
// the choice stays as it was.
ScrollView {
    id: tab

    required property VpnService vpn
    readonly property var state: vpn.state
    // Whether a change here ends connections.
    readonly property bool connected: vpn.phase === "connected"
                                      && (state.servers ?? []).some(s => s.on && s.id === state.chosen)
    // The choice that was refused: a way in, "quic" or "streams".
    property string refused: ""

    onStateChanged: refused = ""
    contentWidth: availableWidth

    function pick(what, offered, settings) {
        refused = offered ? "" : what
        if (offered)
            vpn.change(settings)
    }

    ColumnLayout {
        width: tab.availableWidth
        spacing: 8

        ServerChoice { vpn: tab.vpn }
        AskingNote { vpn: tab.vpn }

        Card {
            Layout.fillWidth: true
            Layout.leftMargin: 14
            Layout.rightMargin: 14
            Repeater {
                model: [
                    { way: "reality", title: qsTr("Looks like a visit to another website") },
                    { way: "websocket", title: qsTr("An ordinary HTTPS connection") }
                ]
                ChoiceRow {
                    required property var modelData
                    text: modelData.title
                    detail: tab.vpn.wayName(modelData.way)
                    checked: tab.state.way === modelData.way
                    onPicked: tab.pick(modelData.way, (tab.state.ways ?? []).includes(modelData.way), { way: modelData.way })
                }
            }
            ProblemText {
                visible: tab.refused === "reality" || tab.refused === "websocket"
                text: (tab.state.told ? qsTr("This server does not offer %1.")
                                      : qsTr("The server has not said yet whether it offers %1.")).arg(tab.vpn.wayName(tab.refused))
            }
            ProblemText {
                visible: !!tab.state.lost_way && tab.refused === ""
                text: qsTr("This server no longer offers %1. Roommate uses %2.")
                      .arg(tab.vpn.wayName(tab.state.lost_way ?? "")).arg(tab.vpn.wayName(tab.state.way ?? ""))
            }
        }
        FootNote {
            text: qsTr("Both are equally private. If Roommate does not connect from a network, try the other one.")
                  + (tab.connected ? " " + qsTr("Changing it reconnects Roommate.") : "")
        }

        Card {
            Layout.fillWidth: true
            Layout.leftMargin: 14
            Layout.rightMargin: 14
            SwitchRow {
                text: qsTr("Use QUIC")
                checked: tab.state.quic_offered === true && tab.state.quic === true
                onPicked: on => tab.pick("quic", tab.state.quic_offered === true, { quic: on })
            }
            ProblemText {
                visible: tab.refused === "quic"
                text: tab.state.way !== "websocket" ? qsTr("QUIC works only with WebSocket.")
                      : tab.state.told ? qsTr("This server does not offer QUIC.")
                                       : qsTr("The server has not said yet whether it offers QUIC.")
            }
        }
        FootNote {
            text: qsTr("Usually faster. Turn it off on a network where Roommate connects but is slow: some networks carry UDP badly.")
                  + (tab.connected && tab.state.quic_offered ? " " + qsTr("Changing it reconnects Roommate.") : "")
        }

        Card {
            Layout.fillWidth: true
            Layout.leftMargin: 14
            Layout.rightMargin: 14
            Label {
                text: qsTr("Connections travel as")
                color: Theme.secondary
                font.pixelSize: Theme.small
                leftPadding: 4
            }
            ChoiceRow {
                text: qsTr("Streams")
                checked: tab.state.path === "streams"
                onPicked: tab.pick("streams", tab.state.offers_streams !== false, { path: "streams" })
            }
            ChoiceRow {
                text: qsTr("Tunnel")
                checked: tab.state.path === "tunnel"
                onPicked: tab.pick("tunnel", true, { path: "tunnel" })
            }
            ProblemText {
                visible: tab.refused === "streams"
                text: qsTr("This server does not offer streams.")
            }
            ProblemText {
                visible: tab.state.lost_streams === true && tab.refused === ""
                text: qsTr("This server no longer offers streams. Roommate uses the tunnel.")
            }
        }
        FootNote {
            text: (tab.state.path === "streams"
                   ? qsTr("Each connection travels on its own, which is much faster on poor networks.")
                   : qsTr("Everything travels as packets in one tunnel. Try it if something does not work with streams."))
                  + (tab.connected ? " " + qsTr("Switching reconnects Roommate.") : "")
        }

        Card {
            Layout.fillWidth: true
            Layout.leftMargin: 14
            Layout.rightMargin: 14
            SwitchRow {
                text: qsTr("Connect when the computer starts")
                checked: tab.state.start_with_computer === true
                onPicked: on => tab.vpn.change({ start_with_computer: on })
            }
        }
        Item { Layout.preferredHeight: 10 }
    }
}
