pragma Singleton
import QtQuick

// The app's colours and sizes: the same in every desktop, adjusted for dark mode.
QtObject {
    readonly property bool dark: Qt.styleHints.colorScheme === Qt.Dark

    // The client colour, as in docs/brand.
    readonly property color accent: "#219E78"
    readonly property color accentText: dark ? "#3CC79A" : "#167A5C"
    readonly property color busy: "#ED9E33"
    readonly property color danger: dark ? "#FF7B72" : "#C0362C"

    readonly property color window: dark ? "#1E201F" : "#F5F6F5"
    readonly property color card: dark ? "#2A2D2B" : "#FFFFFF"
    readonly property color line: dark ? "#3B3F3D" : "#E1E4E2"
    readonly property color text: dark ? "#F0F2F1" : "#1B1E1C"
    readonly property color secondary: dark ? "#A3ABA7" : "#5E6662"
    readonly property color track: dark ? "#4A4F4C" : "#C9CECB"
    readonly property color pressed: dark ? "#363A38" : "#EDEFEE"

    readonly property int corner: 12
    readonly property int small: 12
    readonly property int body: 14
    readonly property int title: 21
}
