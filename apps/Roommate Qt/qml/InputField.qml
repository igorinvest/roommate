import QtQuick
import QtQuick.Controls.Basic
import Roommate

TextField {
    id: control

    leftPadding: 10
    rightPadding: 10
    topPadding: 8
    bottomPadding: 8
    color: Theme.text
    placeholderTextColor: Theme.secondary
    selectByMouse: true
    background: Rectangle {
        radius: 8
        color: Theme.card
        border.width: control.activeFocus ? 2 : 1
        border.color: control.activeFocus ? Theme.accent : Theme.line
    }
}
