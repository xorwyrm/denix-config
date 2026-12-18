pragma ComponentBehavior: Bound
import QtQuick

Column {
    id: audio
    required property var center
    required property Services services
    readonly property bool input: center.page === "Microphone"
    readonly property var device: input ? services.source : services.sink
    readonly property var devices: input ? services.inputDevices : services.outputDevices
    width: 332
    spacing: 2
    Level {
        width: parent.width
        label: audio.input ? "Microphone" : "Sound"
        detailed: true; sound: true
        onDetails: audio.center.back()
        maximum: audio.device ? 65536 : 0
        muted: audio.device?.muted ?? false
        value: muted ? 0 : audio.device?.volume ?? 0
        onAdjust: amount => audio.services.setLevel(audio.device, amount)
        onToggleMute: audio.device.muted = !audio.device.muted
    }
    CCText {
        x: 18; height: 28
        text: audio.input ? "Input" : "Output"
        opacity: 0.8
    }
    Repeater {
        model: audio.visible ? audio.devices : []
        delegate: Choice {
            x: 16
            required property var modelData
            symbol: audio.input ? "mic" : /headset|headphone|buds/i.test(text) ? "headphones" : "volume"
            text: modelData.description || modelData.name
            selected: modelData === audio.device
            link: false
            onClicked: modelData.default = true
        }
    }
    Choice {
        x: 16
        visible: !audio.devices.length
        passive: true
        text: audio.input ? "No input device" : "No output device"
        symbol: audio.input ? "mic" : "muted"
    }
    Choice {
        x: 16
        visible: audio.center.page === "Sound"
        text: "Microphone"; symbol: "mic"
        detail: audio.services.source?.description || "No input device"
        onClicked: audio.center.navigate(text)
    }
    Choice {
        x: 16
        text: "Sound Settings…"; symbol: "more"
        onClicked: audio.center.launch("kcm_pulseaudio")
    }
}
