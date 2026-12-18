import QtQuick
import QtQuick.Templates as T

T.AbstractButton {
    id: button
    property string symbol: ""
    property int symbolSize: 21
    property color ink: "#ecedf0"
    property real curvature: Math.min(width, height) / 2
    property bool emphasize: true
    property bool filled: false
    padding: 0
    hoverEnabled: true
    focusPolicy: Qt.TabFocus
    Accessible.name: text
    Accessible.role: Accessible.Button
    opacity: enabled ? 1 : 0.38
    background: Rectangle {
        radius: button.curvature
        antialiasing: true
        color: button.filled ? "#ebebec" : button.emphasize && button.down ? "#27ffffff" :
               button.emphasize && button.hovered ? "#0effffff" : "transparent"
        border.width: button.visualFocus ? 2 : 0
        border.color: "#9acfff"
        Behavior on color { ColorAnimation { duration: 115 } }
    }
    contentItem: Item {
        Glyph {
            anchors.centerIn: parent
            glyph: button.symbol
            width: button.symbolSize
            ink: button.ink
            scale: button.down ? 0.89 : 1
            Behavior on scale { NumberAnimation { duration: 105; easing.type: Easing.OutCubic } }
        }
    }
}
