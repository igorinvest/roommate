import QtQuick
import QtQuick.Controls.Basic
import Roommate

ApplicationWindow {
    id: window

    required property VpnService vpn

    title: "Roommate"
    width: 400
    height: 600
    minimumWidth: 360
    minimumHeight: 520
    visible: true
    color: Theme.window

    font.pixelSize: Theme.body
    palette {
        window: Theme.window
        windowText: Theme.text
        base: Theme.card
        text: Theme.text
        button: Theme.card
        buttonText: Theme.text
        highlight: Theme.accent
        highlightedText: "#FFFFFF"
        placeholderText: Theme.secondary
        accent: Theme.accent
    }

    readonly property bool hasProfile: vpn.phase !== "no-profile" && vpn.phase !== "no-service"

    function openSettings(tab) {
        pages.push(settings, { tab: tab })
    }
    function openImport() {
        if (hasProfile && !(pages.currentItem instanceof ImportPage)) {
            vpn.dismissError()
            pages.push(replace)
        }
    }

    onHasProfileChanged: {
        if (!hasProfile)
            pages.pop(null)
        else if (vpn.offeredLink)
            openImport()  // the app was started by the link
    }

    Connections {
        target: window.vpn
        function onProfileAdded() { pages.pop(null) }
        function onOfferedLinkChanged() { if (window.vpn.offeredLink) window.openImport() }
    }

    StackView {
        id: pages
        anchors.fill: parent
        initialItem: home
    }

    Component {
        id: home
        HomePage {
            vpn: window.vpn
            onSettingsRequested: tab => window.openSettings(tab)
            onImportRequested: window.openImport()
        }
    }
    Component {
        id: settings
        SettingsPage {
            vpn: window.vpn
            onClosed: pages.pop()
            onReplaceRequested: window.openImport()
        }
    }
    Component {
        id: replace
        ImportPage {
            vpn: window.vpn
            replacing: true
            onCancelled: pages.pop()
            StackView.onRemoved: window.vpn.offeredLink = ""
        }
    }

    Shortcut {
        sequences: [StandardKey.Quit]
        onActivated: Qt.quit()
    }
    Shortcut {
        sequences: [StandardKey.Close]
        onActivated: window.close()
    }
    Shortcut {
        sequence: "Ctrl+,"
        enabled: window.hasProfile && pages.depth === 1
        onActivated: window.openSettings(0)
    }
    Shortcut {
        sequences: [StandardKey.Cancel, StandardKey.Back]
        enabled: pages.depth > 1
        onActivated: pages.pop()
    }
}
