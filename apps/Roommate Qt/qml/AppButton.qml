import QtQuick
import QtQuick.Controls.Basic
import Roommate

Button {
    id: control

    property bool primary: false
    property bool danger: false

    leftPadding: 14
    rightPadding: 14
    topPadding: 7
    bottomPadding: 7
    opacity: enabled ? 1 : 0.45

    contentItem: Text {
        text: control.text
        color: control.primary || control.checked ? "#FFFFFF" : control.danger ? Theme.danger : Theme.text
        font.pixelSize: Theme.body
        font.weight: control.primary ? Font.DemiBold : Font.Normal
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }
    background: Rectangle {
        radius: 8
        // White words need the darker green.
        color: control.primary || control.checked ? (control.down ? "#0F5F47" : "#167A5C")
                                                  : control.down || control.hovered ? Theme.pressed : Theme.card
        border.width: control.visualFocus ? 2 : control.primary || control.checked ? 0 : 1
        border.color: control.visualFocus ? (control.primary ? Theme.text : Theme.accent) : Theme.line
    }
}
