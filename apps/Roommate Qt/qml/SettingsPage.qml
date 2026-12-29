import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

Page {
    id: page

    required property VpnService vpn
    property int tab: 0
    signal closed()
    signal addRequested()

    // Keeps what the server offers fresh while this is open.
    readonly property string askWhen: vpn.phase === "disconnected" ? vpn.state.chosen ?? "" : ""
    onAskWhenChanged: if (askWhen) vpn.ask()
    Component.onCompleted: vpn.ask()

    background: null
    header: ColumnLayout {
        spacing: 10
        RowLayout {
            Layout.topMargin: 12
            Layout.leftMargin: 14
            Layout.rightMargin: 14
            Label {
                text: qsTr("Settings")
                font.pixelSize: 17
                font.weight: Font.Bold
                Layout.leftMargin: 4
                Layout.fillWidth: true
            }
            AppButton {
                text: qsTr("Done")
                primary: true
                onClicked: page.closed()
            }
        }
        TabBar {
            id: tabs
            currentIndex: page.tab
            spacing: 4
            background: null
            Layout.fillWidth: true
            Layout.leftMargin: 14
            Layout.rightMargin: 14

            Repeater {
                model: [qsTr("Connection"), qsTr("Traffic"), qsTr("Servers"), qsTr("Diagnostics")]
                TabButton {
                    id: button
                    required property string modelData
                    text: modelData
                    width: implicitWidth
                    padding: 8
                    contentItem: Label {
                        text: button.text
                        color: button.checked ? Theme.accentText : Theme.secondary
                        font.weight: button.checked ? Font.DemiBold : Font.Normal
                        horizontalAlignment: Text.AlignHCenter
                    }
                    background: Rectangle {
                        radius: 8
                        color: button.checked || button.hovered ? Theme.pressed : "transparent"
                        border.width: button.visualFocus ? 2 : 0
                        border.color: Theme.accent
                    }
                }
            }
        }
    }

    StackLayout {
        anchors.fill: parent
        anchors.topMargin: 10
        currentIndex: tabs.currentIndex

        ConnectionTab { vpn: page.vpn }
        TrafficTab { vpn: page.vpn }
        ServersTab {
            vpn: page.vpn
            onAddRequested: page.addRequested()
        }
        DiagnosticsTab {
            vpn: page.vpn
            active: tabs.currentIndex === 3
        }
    }

    footer: Card {
        visible: page.vpn.error !== ""
        ProblemText { text: page.vpn.error }
        AppButton {
            text: qsTr("Dismiss")
            onClicked: page.vpn.dismissError()
        }
    }
}
