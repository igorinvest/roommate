import QtQuick
import QtQuick.Controls.Basic
import Roommate

// The one large switch in the middle of the window.
AbstractButton {
    id: control

    required property string phase
    readonly property bool on: phase === "connected" || phase === "connecting" || phase === "reconnecting"
    readonly property bool busy: phase === "connecting" || phase === "reconnecting" || phase === "disconnecting"

    implicitWidth: 132
    implicitHeight: 72

    Accessible.role: Accessible.Button
    Accessible.name: on ? qsTr("Disconnect") : qsTr("Connect")
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()

    background: Rectangle {
        radius: height / 2
        color: control.busy ? Theme.busy : control.phase === "connected" ? Theme.accent : Theme.track
        Behavior on color { ColorAnimation { duration: 180 } }

        Rectangle {
            visible: control.visualFocus
            anchors.fill: parent
            anchors.margins: -4
            radius: height / 2
            color: "transparent"
            border.width: 2
            border.color: Theme.accent
        }
    }
    contentItem: Item {
        Rectangle {
            width: 60
            height: 60
            radius: 30
            y: 6
            x: control.on ? parent.width - width - 6 : 6
            color: "#FFFFFF"
            border.color: Qt.rgba(0, 0, 0, 0.08)
            Behavior on x { NumberAnimation { duration: 220; easing.type: Easing.OutBack; easing.overshoot: 0.8 } }

            Spinner {
                visible: control.busy
                anchors.centerIn: parent
            }
        }
    }
}
