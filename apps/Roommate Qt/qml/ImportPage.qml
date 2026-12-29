import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Layouts
import Roommate

// Brings in the profile that the server's operator sent.
Page {
    id: page

    required property VpnService vpn
    // Another profile is in use: it can be kept.
    property bool replacing: false
    property bool showErrors: true
    signal cancelled()

    readonly property bool ready: link.text.trim() !== "" && !vpn.changingProfile

    function add() {
        if (ready)
            vpn.importProfile(link.text.trim())
    }

    background: null

    Connections {
        target: page.vpn
        function onProfileAdded() { link.clear() }
        function onOfferedLinkChanged() { if (page.vpn.offeredLink) link.text = page.vpn.offeredLink }
    }

    ColumnLayout {
        anchors.centerIn: parent
        width: parent.width - 56
        spacing: 14

        Image {
            source: "qrc:/qt/qml/Roommate/icons/disconnected.svg"
            sourceSize: Qt.size(72, 72)
            Layout.alignment: Qt.AlignHCenter
        }
        Label {
            text: page.replacing ? qsTr("Replace your profile") : qsTr("Add your profile")
            font.pixelSize: Theme.title
            font.weight: Font.DemiBold
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
        }
        Label {
            text: page.vpn.offeredLink
                  ? qsTr("Add this link only if it comes from someone you trust: your traffic will go through their server.")
                  : qsTr("Paste the import link you were sent, or open the profile file.")
            color: Theme.secondary
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
        }
        InputField {
            id: link
            placeholderText: "roommate://import/…"
            text: page.vpn.offeredLink
            enabled: !page.vpn.changingProfile
            Layout.fillWidth: true
            onAccepted: page.add()
        }
        RowLayout {
            spacing: 8
            AppButton {
                text: qsTr("Open File…")
                enabled: !page.vpn.changingProfile
                onClicked: chooser.open()
            }
            Item { Layout.fillWidth: true }
            Spinner { visible: page.vpn.changingProfile }
            AppButton {
                visible: page.replacing
                text: qsTr("Cancel")
                onClicked: page.cancelled()
            }
            AppButton {
                text: qsTr("Add")
                primary: true
                enabled: page.ready
                onClicked: page.add()
            }
        }
        FootNote {
            text: Qt.platform.os === "windows" ? qsTr("Windows asks for an administrator's approval.")
                                               : qsTr("Your computer asks for an administrator's password.")
            horizontalAlignment: Text.AlignHCenter
        }
        ProblemText {
            visible: page.showErrors && page.vpn.error !== ""
            text: page.vpn.error
        }
    }

    FileDialog {
        id: chooser
        title: qsTr("Open a Roommate profile")
        nameFilters: [qsTr("Profiles (*.toml *.client *.txt)"), qsTr("All files (*)")]
        onAccepted: page.vpn.importFile(selectedFile)
    }
}
