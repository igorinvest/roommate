import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

// A setting that is on or off. It shows what the service says, not what was clicked: `picked` only asks.
AbstractButton {
    id: control

    signal picked(bool on)

    padding: 6
    Layout.fillWidth: true
    onClicked: picked(!checked)

    Accessible.role: Accessible.CheckBox
    Accessible.name: text
    Accessible.checkable: true
    Accessible.checked: checked

    background: Rectangle {
        color: "transparent"
        radius: 6
        border.width: control.visualFocus ? 2 : 0
        border.color: Theme.accent
    }
    contentItem: RowLayout {
        spacing: 10
        Label {
            text: control.text
            elide: Text.ElideRight
            Layout.fillWidth: true
        }
        Toggle {
            on: control.checked
            opacity: control.enabled ? 1 : 0.5
        }
    }
}
