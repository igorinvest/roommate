import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Layouts
import Roommate

// A group of things that belong together.
Pane {
    default property alias content: column.data

    padding: 12
    background: Rectangle {
        color: Theme.card
        radius: Theme.corner
        border.color: Theme.line
    }
    contentItem: ColumnLayout {
        id: column
        spacing: 8
    }
}
