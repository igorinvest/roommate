import QtQuick
import Roommate

// The picture of a small switch.
Rectangle {
    id: track

    property bool on: false

    implicitWidth: 38
    implicitHeight: 22
    radius: 11
    color: on ? Theme.accent : Theme.track
    Behavior on color { ColorAnimation { duration: 120 } }

    Rectangle {
        width: 18
        height: 18
        radius: 9
        y: 2
        x: track.on ? parent.width - width - 2 : 2
        color: "#FFFFFF"
        Behavior on x { NumberAnimation { duration: 120 } }
    }
}
