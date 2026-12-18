pragma ComponentBehavior: Bound
import QtQuick

Item {
    id: home
    required property var center
    required property Services services
    readonly property var player: services.playing || services.player?.track ? services.player : null
    readonly property var sink: services.sink
    readonly property var display: services.display
    readonly property var regions: {
        const panes = []
        // Geometry comes from the actual layout, including the variable-width
        // privacy chip. No second table of cutouts to keep in sync.
        for (const tile of children) {
            if ((tile === privacy && !services.capturing) || tile === center.originTile) continue
            panes.push(Qt.rect(x + tile.x, y + tile.y, tile.width, tile.height))
        }
        return panes
    }
    x: 12; y: services.capturing ? 48 : 12
    width: 324; height: 536

    Hit {
        id: privacy
        visible: home.services.capturing
        x: Math.round((parent.width - width) / 2); y: -34
        width: Math.min(252, 42 + app.implicitWidth); height: 26
        text: home.services.privacyDescription
        onClicked: home.center.navigate("Privacy", privacy)
        contentItem: Item {
            Rectangle {
                x: 12; y: 4.5; width: 17; height: 17; radius: 9
                color: home.services.privacyColor
                Glyph { anchors.centerIn: parent; glyph: home.services.privacyIcon; width: 13 }
            }
            CCText {
                id: app
                x: 33; width: parent.width - 41; height: parent.height
                text: home.services.activity
            }
        }
    }
    Pill {
        id: network
        label: "Ethernet"
        symbol: "wired"
        active: home.services.ethernetConnected
        detail: home.services.ethernetStatus
        toggleable: false
        onOpen: home.center.navigate("Network", network)
    }
    Pill {
        id: bluetooth
        y: 84
        label: "Bluetooth"
        active: home.services.bluetooth
        symbol: active ? "bluetooth" : "bluetooth-off"
        detail: home.services.connected[0]?.name || (active ? "On" : "Off")
        toggleable: home.services.hasBluetooth
        onToggle: home.services.setBluetooth(!active)
        onOpen: home.center.navigate(label, bluetooth)
    }
    Pill {
        id: sharing
        y: 168
        label: "Sharing"
        symbol: "share"
        detail: home.services.bluetooth ? "Bluetooth" : "Off"
        active: home.services.bluetooth
        toggleable: false
        onOpen: home.center.navigate("File Sharing", sharing)
    }
    Item {
        id: media
        x: 168; width: 156; height: 156
        Hit {
            anchors.fill: parent
            curvature: 35
            text: "Now Playing"
            onClicked: home.center.navigate(text, media)
            contentItem: Item {
                Artwork { x: 16; y: 16; player: home.player }
                Column {
                    x: 16; y: artist.visible ? 66 : 80
                    width: 126
                    CCText { width: parent.width; text: home.player?.track || home.player?.identity || "Not Playing" }
                    CCText {
                        id: artist
                        width: parent.width; text: home.player?.artist || ""
                        visible: !!text; textWeight: Font.Normal; textSize: 12; opacity: 0.85
                    }
                }
            }
        }
        Transport { x: 9; y: 103; services: home.services }
    }
    Pill {
        id: focusMode
        x: 168; y: 168
        label: "Focus"; symbol: "moon"
        detail: active ? "On" : ""
        active: home.services.quiet
        accent: "#9257e5"
        onToggle: home.center.focusMode()
        onOpen: home.center.navigate(label, focusMode)
    }
    component QuickControl: Hit {
        id: quick
        required property int slot
        x: slot * 84; y: 252
        width: 72; height: 72
        symbol: home.center.shortcuts[slot]
        symbolSize: symbol === "dark" ? 30 : 33
        text: home.center.available[symbol]
        filled: symbol === "dark" && home.center.darkMode
        ink: filled ? "#111215" : "#ecedf0"
        onClicked: home.center.run(symbol, quick)
    }
    QuickControl { slot: 0 }
    QuickControl { slot: 1 }
    QuickControl { slot: 2 }
    QuickControl { slot: 3 }

    Level {
        id: brightness
        y: 336
        label: "Display"
        value: home.display?.brightness ?? 0
        maximum: home.display?.maxBrightness ?? 0
        onAdjust: amount => home.services.setDisplay(home.display.displayName, amount)
        onDetails: home.center.navigate(label, brightness)
    }
    Level {
        id: volume
        y: 420
        label: "Sound"
        sound: true
        muted: home.sink?.muted ?? false
        value: muted ? 0 : home.sink?.volume ?? 0
        maximum: home.sink ? 65536 : 0
        onAdjust: amount => home.services.setLevel(home.sink, amount)
        onToggleMute: home.sink.muted = !home.sink.muted
        onDetails: home.center.navigate(label, volume)
        onOutputs: home.center.navigate("Output", volume)
    }
    Hit {
        id: edit
        x: 110; y: 510; width: 104; height: 26
        text: "Edit Controls"
        // The footer arrives two frames after the other labels. Multiply
        // its relative contribution into the compositor's panel fade.
        Connections {
            target: home.center
            function onVisibleChanged() {
                if (home.center.visible && !home.center.page)
                    footerIn.restart()
            }
        }
        SequentialAnimation {
            id: footerIn
            PropertyAction { target: edit; property: "opacity"; value: 0 }
            PauseAnimation { duration: 66 }
            OpacityAnimator {
                target: edit; from: 0; to: 1; duration: 206
                easing.type: Easing.OutCubic
            }
        }
        onClicked: home.center.navigate("More Controls", edit)
        contentItem: CCText {
            text: edit.text
            textWeight: Font.Medium
            opacity: edit.hovered || edit.visualFocus ? 1 : 0.75
            Behavior on opacity { NumberAnimation { duration: 120 } }
            horizontalAlignment: Text.AlignHCenter
        }
    }
}
