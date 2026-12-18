pragma ComponentBehavior: Bound
import QtQuick

Item {
    id: pill
    required property string label
    required property string symbol
    required property bool active
    property bool toggleable: true
    property color accent: "#096ce4"
    property string detail: ""
    signal toggle()
    signal open()
    width: 156; height: 72

    HoverHandler { id: hover }
    Hit {
        id: body
        anchors.fill: parent
        emphasize: false
        text: pill.label + (pill.detail ? ", " + pill.detail : "")
        onClicked: pill.open()
        contentItem: Item {
            Column {
                x: 63
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - x - 20
                CCText { width: parent.width; text: pill.label }
                CCText {
                    width: parent.width
                    text: pill.detail
                    visible: text.length > 0
                    textWeight: Font.Medium
                    textSize: 12
                    wrapMode: Text.WordWrap
                    maximumLineCount: 2
                    opacity: 0.91
                }
            }
            Glyph {
                anchors.right: parent.right; anchors.rightMargin: 7
                anchors.verticalCenter: parent.verticalCenter
                glyph: "chevron"; width: 13
                opacity: hover.hovered || body.visualFocus ? 0.6 : 0
                Behavior on opacity { HoverMotion {} }
            }
        }
    }
    Hit {
        id: icon
        x: 16; y: 16; width: 40; height: 40
        text: (pill.toggleable ? (pill.active ? "Turn off " : "Turn on ") : "") + pill.label
        symbol: pill.symbol
        symbolSize: 23
        ink: pill.active ? pill.accent : "#ecedf0"
        onClicked: pill.toggleable ? pill.toggle() : pill.open()
        background: Rectangle {
            radius: 20
            color: pill.active ? (icon.down ? "#d3d9e4" : "#ecedef") :
                   icon.down ? "#5affffff" : icon.hovered ? "#49ffffff" : "#2cffffff"
            border.width: icon.visualFocus ? 2 : 0
            border.color: "#95caff"
            Behavior on color { ColorAnimation { duration: 125 } }
        }
    }
}
