pragma ComponentBehavior: Bound
import QtQuick
import org.kde.plasma.workspace.dbus as DBus

Column {
    id: display
    required property var center
    required property Services services
    width: 332

    Repeater {
        id: screens
        model: display.visible ? display.services.screens.displays : null
        delegate: Level {
            required property string displayName
            required property int brightness
            required property int maxBrightness
            width: display.width
            label: screens.count > 1 ? displayName : "Display"
            detailed: true
            value: brightness
            maximum: maxBrightness
            onDetails: display.center.back()
            onAdjust: amount => display.services.setDisplay(displayName, amount)
        }
    }
    Choice {
        x: 16
        visible: !screens.count
        text: "Brightness unavailable"
        symbol: "sun"
        passive: true
    }

    DBus.Properties {
        id: nightLight
        busType: DBus.BusType.Session
        service: "org.kde.KWin"
        path: "/org/kde/KWin/NightLight"
        iface: "org.kde.KWin.NightLight"
    }
    component Mode: Hit {
        id: mode
        required property bool selected
        width: display.width / 2
        height: 86
        emphasize: false
        Accessible.name: text + (selected ? ", On" : ", Off")
        contentItem: Column {
            spacing: 1
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                width: 40; height: 40; radius: 20
                color: mode.selected ? "#eff0f1" : mode.hovered ? "#48ffffff" : "#35ffffff"
                border.color: mode.visualFocus ? "#9acfff" : "transparent"
                border.width: 2
                scale: mode.down ? 0.92 : 1
                Behavior on color { ColorAnimation { duration: 110 } }
                Behavior on scale { PanelMotion { duration: 210 } }
                Glyph {
                    anchors.centerIn: parent
                    width: 23
                    glyph: mode.symbol
                    ink: mode.selected ? "#141416" : "#f0f1f4"
                }
            }
            CCText {
                topPadding: 4
                anchors.horizontalCenter: parent.horizontalCenter
                textSize: 12
                text: mode.text
            }
            CCText {
                anchors.horizontalCenter: parent.horizontalCenter
                textSize: 12
                textWeight: Font.Medium
                text: mode.selected ? "On" : "Off"
                opacity: 0.6
            }
        }
    }
    Row {
        Mode {
            text: "Dark Mode"; symbol: "dark"
            selected: display.center.darkMode
            onClicked: display.center.toggleAppearance()
        }
        Mode {
            text: "Night Light"; symbol: "sun"
            selected: !!nightLight.properties?.running && !nightLight.properties?.inhibited
            onClicked: display.center.launch("kcm_nightlight")
        }
    }
    Rectangle {
        x: 16; width: display.width - 32
        height: 1; color: "#29ffffff"
    }
    Hit {
        x: 8; width: display.width - 16; height: 34
        curvature: 10
        text: "Display Settings…"
        contentItem: CCText { text: parent.text; leftPadding: 8; textWeight: Font.Medium }
        onClicked: display.center.launch("kcm_kscreen")
    }
}
