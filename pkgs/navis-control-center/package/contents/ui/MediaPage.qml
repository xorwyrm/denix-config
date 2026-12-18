pragma ComponentBehavior: Bound
import QtQuick

Column {
    id: media
    required property var center
    required property Services services
    readonly property var player: services.player
    readonly property bool canSeek: !!player?.canSeek && player.length > 0
    width: 300
    spacing: 6

    Timer {
        interval: 1000; repeat: true
        running: media.visible && media.canSeek && media.services.playing && !timeline.interacting
        onTriggered: media.player.updatePosition()
    }
    Artwork {
        anchors.horizontalCenter: parent.horizontalCenter
        width: 110; player: media.player
    }
    CCText {
        width: parent.width; textSize: 16
        text: media.player?.track || media.player?.identity || "Not Playing"
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap; maximumLineCount: 2
    }
    CCText {
        width: parent.width; opacity: 0.8; textWeight: Font.Normal
        text: media.player?.artist || ""
        visible: !!text
        horizontalAlignment: Text.AlignHCenter
    }
    LevelSlider {
        id: timeline
        anchors.horizontalCenter: parent.horizontalCenter
        width: 268
        visible: media.canSeek
        label: "Playback position"
        value: media.player?.position || 0
        maximum: media.canSeek ? media.player.length : 0
        onAdjusted: amount => media.player.position = Math.round(amount)
    }
    Transport {
        anchors.horizontalCenter: parent.horizontalCenter
        services: media.services
    }
    Choice {
        visible: !!media.player?.canRaise
        text: media.player?.identity || "Open Player"; symbol: "music"
        onClicked: { media.center.hide(); media.player.Raise() }
    }
    Choice {
        text: "Output"; symbol: "output"; detail: media.services.sink?.description || "No output device"
        onClicked: media.center.navigate(text)
    }
}
