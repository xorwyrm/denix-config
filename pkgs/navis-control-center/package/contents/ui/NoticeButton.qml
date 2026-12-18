pragma ComponentBehavior: Bound
import QtQuick

Hit {
    id: control
    property color inkColor: "#f7f8fb"
    property bool accent: false
    property bool disclosure: false
    implicitWidth: Math.max(50, label.implicitWidth + 22)
    implicitHeight: 26
    background: Rectangle {
        radius: height / 2
        color: control.accent ? (control.down ? "#0867ca" : "#137aee")
              : Qt.rgba(control.inkColor.r, control.inkColor.g, control.inkColor.b,
                        control.down ? 0.24 : control.hovered ? 0.18 : 0.105)
        border.width: control.visualFocus ? 2 : 0
        border.color: "#94ccff"
        Behavior on color { ColorAnimation { duration: 100 } }
    }
    contentItem: Item {
        CCText {
            id: label
            width: parent.width - (control.disclosure ? 12 : 0)
            height: parent.height
            horizontalAlignment: Text.AlignHCenter
            text: control.text
            textSize: control.height <= 20 ? 11 : 12
            textWeight: Font.Medium
            color: control.accent ? "white" : control.inkColor
            leftPadding: 4; rightPadding: 4
        }
        Glyph {
            visible: control.disclosure
            glyph: visible ? "chevron" : ""
            width: 11; rotation: 90
            anchors.verticalCenter: parent.verticalCenter
            anchors.right: parent.right; anchors.rightMargin: 9
            ink: control.inkColor
        }
    }
}
