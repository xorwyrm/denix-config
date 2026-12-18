pragma ComponentBehavior: Bound
import QtQuick

Hit {
    id: button
    property bool dark: true
    property bool overhang: false
    property bool showLabel: false
    width: showLabel ? 75 : height
    height: 20
    Behavior on width { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
    background: Rectangle {
        radius: height / 2
        color: button.dark ? (button.hovered ? "#ad51535c" : button.overhang ? "#b03b414e" : "#41474650")
                           : (button.hovered ? "#e3ffffff" : "#b4f5f6f9")
        border.width: button.overhang || button.visualFocus ? 1 : 0
        border.color: button.visualFocus ? "#91bbff" : "#27000000"
        Behavior on color { ColorAnimation { duration: 110 } }
    }
    contentItem: Item {
        opacity: button.hovered ? 1 : 0.64
        CCText {
            visible: button.showLabel
            anchors.centerIn: parent
            text: button.text
            color: button.dark ? "#fafafa" : "#202026"; textSize: 12
        }
        Repeater {
            model: button.showLabel ? [] : [45, -45]
            delegate: Rectangle {
                required property int modelData
                anchors.centerIn: parent
                width: 10; height: 1.25; radius: 0.625
                rotation: modelData
                antialiasing: true
                color: button.dark ? "#fafafa" : "#202026"
            }
        }
    }
}
