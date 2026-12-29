import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

// The servers in their order, which decides where a site goes that several of them have.
ScrollView {
    id: tab

    required property VpnService vpn
    readonly property var servers: vpn.state.servers ?? []
    readonly property int using: servers.filter(s => s.on).length
    signal addRequested()

    contentWidth: availableWidth

    ColumnLayout {
        width: tab.availableWidth
        spacing: 8

        Repeater {
            // Only how many there are: with the list itself every change would make new rows, without the focus.
            model: tab.servers.length

            Card {
                id: row

                required property int index
                readonly property var server: tab.servers[index] ?? ({})
                readonly property bool several: server.on === true && tab.using > 1

                Layout.fillWidth: true
                Layout.leftMargin: 14
                Layout.rightMargin: 14

                SwitchRow {
                    text: row.server.name ?? ""
                    checked: row.server.on === true
                    visible: tab.servers.length > 1
                    enabled: checked ? tab.using > 1 : tab.using < (tab.vpn.state.most_on ?? 1)
                    onPicked: on => tab.vpn.useServer(row.server.id, on)
                }
                Label {
                    visible: tab.servers.length === 1
                    text: row.server.name ?? ""
                    elide: Text.ElideMiddle
                    leftPadding: 6
                    Layout.fillWidth: true
                }
                Label {
                    visible: !!row.server.words
                    text: row.server.words ?? ""
                    color: row.server.lost ? Theme.danger : Theme.secondary
                    font.pixelSize: Theme.small
                    leftPadding: 6
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
                Label {
                    visible: row.several && (row.server.known !== true || row.server.takes_over !== true)
                    text: row.server.known !== true
                          ? qsTr("Its services are not known until it has been reached once. Until then no site goes to it.")
                          : qsTr("Does not take over from others")
                    color: Theme.secondary
                    font.pixelSize: Theme.small
                    leftPadding: 6
                    wrapMode: Text.Wrap
                    Layout.fillWidth: true
                }
                RowLayout {
                    spacing: 8
                    AppButton {
                        visible: tab.servers.length > 1
                        text: qsTr("Up")
                        enabled: row.index > 0
                        Accessible.name: qsTr("Move %1 up").arg(row.server.name)
                        onClicked: tab.vpn.moveServer(row.server.id, -1)
                    }
                    AppButton {
                        visible: tab.servers.length > 1
                        text: qsTr("Down")
                        enabled: row.index < tab.servers.length - 1
                        Accessible.name: qsTr("Move %1 down").arg(row.server.name)
                        onClicked: tab.vpn.moveServer(row.server.id, 1)
                    }
                    Item { Layout.fillWidth: true }
                    AppButton {
                        visible: tab.servers.length > 1
                        text: qsTr("More")
                        Accessible.name: qsTr("More for %1").arg(row.server.name)
                        onClicked: more.popup(this, 0, height + 4)

                        Menu {
                            id: more
                            width: 240
                            MenuItem {
                                text: row.server.takes_over ? qsTr("Never Take Over from Others") : qsTr("May Take Over from Others")
                                onTriggered: tab.vpn.setTakesOver(row.server.id, !row.server.takes_over)
                            }
                            MenuItem {
                                text: qsTr("Remove…")
                                enabled: !tab.vpn.changingProfile
                                onTriggered: confirm.ask(row.server)
                            }
                        }
                    }
                    AppButton {
                        visible: tab.servers.length === 1
                        text: qsTr("Remove…")
                        danger: true
                        enabled: !tab.vpn.changingProfile
                        Accessible.name: qsTr("Remove %1").arg(row.server.name)
                        onClicked: confirm.ask(row.server)
                    }
                }
            }
        }
        RowLayout {
            spacing: 8
            Layout.leftMargin: 14
            Layout.rightMargin: 14
            AppButton {
                text: qsTr("Add a Server…")
                enabled: !tab.vpn.changingProfile
                onClicked: tab.addRequested()
            }
            Spinner { visible: tab.vpn.changingProfile }
        }
        FootNote {
            visible: tab.servers.length > 1
            text: qsTr("A site goes to the first server that has it; a site that none has goes directly. If that server is down, the next one that has the site takes over; if there is none, the site does not open.")
                  + (tab.using === tab.vpn.state.most_on ? " " + qsTr("At most %1 can be on.").arg(tab.using) : "")
        }
        FootNote {
            text: qsTr("A new link for a server that is here replaces its profile.") + " "
                  + (Qt.platform.os === "windows" ? qsTr("Windows asks for an administrator's approval to add or remove one.")
                                                  : qsTr("Your computer asks for an administrator's password to add or remove one."))
        }
    }

    Dialog {
        id: confirm

        property var server: ({})

        function ask(which) {
            server = which
            open()
        }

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
                text: qsTr("Remove %1?").arg(confirm.server.name)
                font.pixelSize: 16
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Label {
                text: qsTr("Roommate forgets the profile. You need the import link or file to add it again.")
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
                        tab.vpn.removeServer(confirm.server.id)
                    }
                }
            }
        }
    }
}
