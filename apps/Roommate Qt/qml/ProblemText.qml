import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

// Something the server said no to, or that does not work.
RowLayout {
    property alias text: words.text

    spacing: 8
    Layout.fillWidth: true

    Rectangle {
        implicitWidth: 18
        implicitHeight: 18
        radius: 9
        color: Theme.busy
        Layout.alignment: Qt.AlignTop
        Text {
            anchors.centerIn: parent
            text: "!"
            color: "#1B1E1C"
            font.pixelSize: 13
            font.weight: Font.Bold
        }
    }
    Label {
        id: words
        wrapMode: Text.Wrap
        Layout.fillWidth: true
    }
}
