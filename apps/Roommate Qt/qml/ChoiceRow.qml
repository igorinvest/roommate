import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

// One of several choices. It shows what the service says, not what was clicked: `picked` only asks.
AbstractButton {
    id: control

    property string detail: ""
    signal picked()

    padding: 4
    Layout.fillWidth: true
    onClicked: if (!checked) picked()

    Accessible.role: Accessible.RadioButton
    Accessible.name: detail ? text + ", " + detail : text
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
        Rectangle {
            implicitWidth: 18
            implicitHeight: 18
            radius: 9
            color: control.checked ? Theme.accent : "transparent"
            border.width: control.checked ? 0 : 2
            border.color: Theme.track
            Rectangle {
                visible: control.checked
                anchors.centerIn: parent
                width: 8
                height: 8
                radius: 4
                color: "#FFFFFF"
            }
        }
        ColumnLayout {
            spacing: 0
            Label {
                text: control.text
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Label {
                visible: control.detail !== ""
                text: control.detail
                color: Theme.secondary
                font.pixelSize: Theme.small
                Layout.fillWidth: true
            }
        }
    }
}
