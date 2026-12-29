import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

ColumnLayout {
    id: tab

    required property VpnService vpn
    signal replaceRequested()

    spacing: 8

    Card {
        Layout.fillWidth: true
        Layout.leftMargin: 14
        Layout.rightMargin: 14
        RowLayout {
            Label {
                text: qsTr("Server")
                color: Theme.secondary
            }
            Label {
                text: (tab.vpn.state.server ?? "") + (tab.vpn.state.port === 443 ? "" : ":" + tab.vpn.state.port)
                elide: Text.ElideMiddle
                horizontalAlignment: Text.AlignRight
                Layout.fillWidth: true
            }
        }
    }
    RowLayout {
        spacing: 8
        Layout.margins: 14
        AppButton {
            text: qsTr("Replace…")
            enabled: !tab.vpn.changingProfile
            onClicked: tab.replaceRequested()
        }
        AppButton {
            text: qsTr("Remove…")
            danger: true
            enabled: !tab.vpn.changingProfile
            onClicked: confirm.open()
        }
        Spinner { visible: tab.vpn.changingProfile }
    }
    FootNote {
        text: Qt.platform.os === "windows" ? qsTr("Windows asks for an administrator's approval for both.")
                                           : qsTr("Your computer asks for an administrator's password for both.")
    }
    Item { Layout.fillHeight: true }

    Dialog {
        id: confirm
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(340, parent.width - 40)
        modal: true
        padding: 20
        background: Rectangle {
            color: Theme.card
            radius: Theme.corner
            border.color: Theme.line
        }
        contentItem: ColumnLayout {
            spacing: 12
            Label {
                text: qsTr("Remove this profile?")
                font.pixelSize: 16
                font.weight: Font.DemiBold
            }
            Label {
                text: qsTr("Roommate disconnects and forgets the profile. You need the import link or file to add it again.")
                color: Theme.secondary
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            RowLayout {
                spacing: 8
                Item { Layout.fillWidth: true }
                AppButton {
                    text: qsTr("Cancel")
                    onClicked: confirm.close()
                }
                AppButton {
                    text: qsTr("Remove")
                    danger: true
                    onClicked: {
                        confirm.close()
                        tab.vpn.removeProfile()
                    }
                }
            }
        }
    }
}
