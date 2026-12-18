pragma ComponentBehavior: Bound
import QtQuick

Item {
    id: level
    required property string label
    required property real value
    required property real maximum
    property bool sound: false
    property bool muted: false
    property bool detailed: false
    signal adjust(real amount)
    signal toggleMute()
    signal details()
    signal outputs()
    width: 324
    height: 72

    HoverHandler { id: hover }
    Hit {
        id: header
        x: 12; width: parent.width - 24; height: 28; y: 6
        text: level.detailed ? "Back from " + level.label : level.label
        emphasize: false
        opacity: 1
        onClicked: level.details()
        contentItem: Item {
            CCText { x: 6; width: parent.width - 34; anchors.verticalCenter: parent.verticalCenter; text: level.label }
            Glyph {
                anchors.right: parent.right; anchors.rightMargin: 5; anchors.verticalCenter: parent.verticalCenter
                glyph: "chevron"; width: 13
                opacity: !level.detailed && (hover.hovered || header.visualFocus) && !rail.interacting ? 0.65 : 0
                Behavior on opacity { HoverMotion {} }
            }
        }
    }
    Hit {
        x: 10; y: 33; width: 28; height: 28
        emphasize: false
        symbol: level.sound ? (level.muted ? "muted" : "speaker") : "sun"
        symbolSize: level.sound ? (level.muted ? 18 : 20) : 17
        text: level.sound ? (level.muted ? "Unmute" : "Mute") : "Dim display"
        enabled: level.maximum > 0
        onClicked: level.sound ? level.toggleMute() : rail.change(rail.effective - rail.step)
    }
    LevelSlider {
        id: rail
        x: 36; y: 26
        width: level.width - (level.sound && !level.detailed ? 115 : 72)
        showThumb: level.detailed || hover.hovered || header.visualFocus
        label: level.label
        value: level.value
        maximum: level.maximum
        onAdjusted: amount => level.adjust(amount)
    }
    Hit {
        x: rail.x + rail.width - 2; y: 33; width: 29; height: 28
        emphasize: false
        symbol: level.sound ? "volume" : "sun"
        symbolSize: level.sound ? 24 : 21
        text: level.sound ? "Raise volume" : "Brighten display"
        enabled: level.maximum > 0
        onClicked: rail.change(rail.effective + rail.step)
    }
    Hit {
        visible: level.sound && !level.detailed
        x: parent.width - 44; y: 32; width: 30; height: 30
        text: "Audio outputs"
        symbol: "output"
        symbolSize: 18
        background: Rectangle {
            radius: 15
            color: parent.down ? "#50ffffff" : parent.hovered || parent.visualFocus ? "#44ffffff" : "#28ffffff"
            Behavior on color { ColorAnimation { duration: 115 } }
        }
        onClicked: level.outputs()
    }
}
