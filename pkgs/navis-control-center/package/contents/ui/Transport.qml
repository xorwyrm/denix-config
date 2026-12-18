pragma ComponentBehavior: Bound
import QtQuick

Item {
    id: transport
    required property Services services
    readonly property var player: services.player
    width: 138
    height: 40
    Hit {
        width: 46; height: 40
        text: "Previous"
        symbol: "next"; symbolSize: 27
        rotation: 180
        enabled: !!transport.player?.canGoPrevious
        onClicked: transport.player.Previous()
    }
    Hit {
        x: 46; width: 46; height: 40
        text: transport.services.playing ? "Pause" : "Play"
        symbol: transport.services.playing ? "pause" : "play"
        symbolSize: 28
        enabled: !!(transport.services.playing ? transport.player?.canPause : transport.player?.canPlay)
        onClicked: transport.services.playing ? transport.player.Pause() : transport.player.Play()
    }
    Hit {
        x: 92; width: 46; height: 40
        text: "Next"
        symbol: "next"; symbolSize: 27
        enabled: !!transport.player?.canGoNext
        onClicked: transport.player.Next()
    }
}
