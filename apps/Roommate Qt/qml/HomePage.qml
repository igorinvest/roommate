import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

// One switch and the state; everything else is one click away.
Page {
    id: page

    required property VpnService vpn
    signal settingsRequested(int tab)
    signal importRequested()

    readonly property bool working: vpn.phase !== "no-profile" && vpn.phase !== "no-service"

    background: null
    header: RowLayout {
        Label {
            text: "Roommate"
            font.pixelSize: 17
            font.weight: Font.Bold
            Layout.leftMargin: 18
            Layout.topMargin: 14
        }
        Item { Layout.fillWidth: true }
        AppButton {
            visible: page.working
            text: qsTr("Settings")
            Layout.rightMargin: 14
            Layout.topMargin: 12
            onClicked: page.settingsRequested(0)
        }
    }

    ColumnLayout {
        visible: page.working
        anchors.centerIn: parent
        anchors.verticalCenterOffset: -20
        width: parent.width - 40
        spacing: 16

        Image {
            source: page.vpn.phase === "connected" ? "qrc:/qt/qml/Roommate/icons/connected.svg" : "qrc:/qt/qml/Roommate/icons/disconnected.svg"
            sourceSize: Qt.size(88, 88)
            Layout.alignment: Qt.AlignHCenter
        }
        ConnectSwitch {
            phase: page.vpn.phase
            focus: true
            Layout.alignment: Qt.AlignHCenter
            onClicked: page.vpn.toggle()
        }
        Label {
            text: page.vpn.phaseWords(page.vpn.phase)
            font.pixelSize: Theme.title
            font.weight: Font.DemiBold
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
        }
        Label {
            text: page.vpn.phase === "connected"
                  ? (page.vpn.state.routing === "full" ? qsTr("All your traffic goes through Roommate.")
                                                       : qsTr("Your chosen services go through Roommate."))
                  : page.vpn.phase === "disconnected" ? qsTr("Ready for %1").arg(page.vpn.state.server) : ""
            color: Theme.secondary
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
            Layout.preferredHeight: 38
        }
    }

    ImportPage {
        visible: page.vpn.phase === "no-profile"
        anchors.fill: parent
        vpn: page.vpn
        showErrors: false
    }

    ColumnLayout {
        visible: page.vpn.phase === "no-service"
        anchors.centerIn: parent
        width: parent.width - 60
        spacing: 14

        Image {
            source: "qrc:/qt/qml/Roommate/icons/disconnected.svg"
            sourceSize: Qt.size(72, 72)
            opacity: 0.5
            Layout.alignment: Qt.AlignHCenter
        }
        Label {
            text: page.vpn.trouble
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
        }
    }

    footer: ColumnLayout {
        spacing: 10

        Card {
            id: problem

            readonly property string other: (page.vpn.state.ways ?? []).find(w => w !== page.vpn.state.way) ?? ""

            visible: !!page.vpn.state.problem
            Layout.fillWidth: true
            Layout.margins: 14

            ProblemText { text: page.vpn.state.problem ?? "" }
            RowLayout {
                AppButton {
                    visible: problem.other !== ""
                    text: qsTr("Use %1").arg(page.vpn.wayName(problem.other))
                    onClicked: page.vpn.change({ way: problem.other })
                }
                AppButton {
                    text: qsTr("Details")
                    onClicked: page.settingsRequested(3)
                }
            }
        }
        Card {
            visible: !!page.vpn.state.ended
            Layout.fillWidth: true
            Layout.margins: 14

            ProblemText { text: page.vpn.state.ended ?? "" }
            RowLayout {
                AppButton {
                    text: page.vpn.state.ended_login ? qsTr("Replace Profile") : qsTr("Details")
                    onClicked: page.vpn.state.ended_login ? page.importRequested() : page.settingsRequested(3)
                }
                AppButton {
                    text: qsTr("Dismiss")
                    onClicked: page.vpn.dismissEnded()
                }
            }
        }
        Card {
            visible: page.vpn.error !== ""
            Layout.fillWidth: true
            Layout.margins: 14

            ProblemText { text: page.vpn.error }
            AppButton {
                text: qsTr("Dismiss")
                onClicked: page.vpn.dismissError()
            }
        }
    }
}
