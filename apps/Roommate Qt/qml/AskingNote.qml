import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

// While the server has not said what it offers: that it is being asked, or why that did not work.
Card {
    id: note

    required property VpnService vpn
    readonly property bool asking: vpn.state.asking === true && vpn.state.told !== true
    readonly property bool failed: vpn.phase === "disconnected" && vpn.state.asking !== true && !!vpn.state.ask_error

    visible: asking || failed
    Layout.fillWidth: true
    Layout.leftMargin: 14
    Layout.rightMargin: 14

    RowLayout {
        visible: note.asking
        spacing: 8
        Spinner {}
        Label {
            text: qsTr("Asking the server what it offers…")
            color: Theme.secondary
        }
    }
    ProblemText {
        visible: note.failed
        text: note.vpn.state.ask_error ?? ""
    }
    AppButton {
        visible: note.failed
        text: qsTr("Try Again")
        onClicked: note.vpn.ask(true)
    }
}
