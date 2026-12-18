pragma ComponentBehavior: Bound
import QtQuick
import org.kde.kirigami as Kirigami

Hit {
    id: row
    property string detail: ""
    property var appIcon: null
    property bool selected: false
    property bool toggle: false
    property bool link: !toggle
    property bool passive: false
    property color accent: "#1681fa"
    width: 300
    height: detail ? 54 : 46
    curvature: 19
    enabled: !passive
    opacity: passive || enabled ? 1 : 0.48
    Accessible.name: text + (detail ? ", " + detail : "")
    Accessible.role: passive ? Accessible.StaticText : toggle ? Accessible.CheckBox : Accessible.Button
    Accessible.checked: selected
    contentItem: Item {
        Rectangle {
            x: 8; anchors.verticalCenter: parent.verticalCenter
            width: 32; height: 32; radius: 16
            color: row.selected ? "#eef2f9" : "#21ffffff"
            Glyph {
                visible: !row.appIcon
                anchors.centerIn: parent
                width: 20; glyph: row.symbol
                ink: row.selected ? row.accent : "#f5f6f7"
            }
            Kirigami.Icon {
                anchors.centerIn: parent
                visible: !!row.appIcon
                width: 20; height: 20
                source: row.appIcon || ""
            }
        }
        Column {
            x: 50; width: row.toggle ? 186 : 215
            anchors.verticalCenter: parent.verticalCenter
            CCText { width: parent.width; text: row.text }
            CCText {
                width: parent.width; visible: !!text
                textWeight: Font.Normal; textSize: 12
                opacity: 0.78; text: row.detail
            }
        }
        Glyph {
            x: 270; anchors.verticalCenter: parent.verticalCenter
            visible: !row.toggle && !row.passive && (row.selected || row.link)
            glyph: row.selected ? "check" : "chevron"
            width: row.selected ? 17 : 13
            opacity: row.selected ? 1 : 0.65
        }
        Rectangle {
            x: 246; width: 42; height: 25; radius: 13
            anchors.verticalCenter: parent.verticalCenter
            visible: row.toggle
            color: row.selected ? "#34c759" : "#37ffffff"
            Behavior on color { ColorAnimation { duration: 130 } }
            Rectangle {
                x: row.selected ? 18 : 3; y: 2.5
                width: 21; height: 20; radius: 11
                color: "#fbfbfd"
                Behavior on x { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
            }
        }
    }
}
