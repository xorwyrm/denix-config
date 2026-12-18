pragma ComponentBehavior: Bound
import QtQuick
import org.kde.bluezqt as Bluez
import org.kde.notificationmanager as Notifications
import org.kde.pipewire.monitor as PipeWire
import org.kde.plasma.networkmanagement as NM
import org.kde.plasma.private.brightnesscontrolplugin as Brightness
import org.kde.plasma.private.mpris as Mpris
import org.kde.plasma.private.volume as Volume

Item {
    id: services
    visible: false

    NM.AppletProxyModel { id: networks; sourceModel: NM.NetworkModel {} }
    readonly property alias networkList: networks
    Instantiator {
        id: links
        model: networks
        delegate: QtObject {
            required property var model
            readonly property int wiredState: model.Type === NM.Enums.Wired ? model.ConnectionState : NM.Enums.Deactivated
        }
    }
    // Track wired connections separately from the default route, which
    // can be a VPN or a wireless interface while the cable is still up.
    readonly property int ethernetState: {
        let current = NM.Enums.Deactivated
        for (let i = 0; i < links.count; i++) {
            const state = links.objectAt(i)?.wiredState
            if (state === NM.Enums.Activated) return state
            if (state === NM.Enums.Activating || state === NM.Enums.Deactivating) current = state
        }
        return current
    }
    readonly property bool ethernetConnected: ethernetState === NM.Enums.Activated
    readonly property string ethernetStatus: ethernetConnected ? "Connected" : ethernetState === NM.Enums.Activating
        ? "Connecting…" : ethernetState === NM.Enums.Deactivating ? "Disconnecting…" : "Not Connected"

    NM.EnabledConnections { id: network }
    NM.WirelessStatus { id: wireless }
    NM.Handler { id: networkActions }
    readonly property alias connections: networkActions
    readonly property bool wifiAvailable: network.networkingEnabled && network.wirelessHwEnabled
    readonly property bool wifi: wifiAvailable && network.wirelessEnabled
    readonly property string networkName: wifi ? wireless.wifiSSID : ""
    function setWifi(on) { networkActions.enableWireless(on) }

    readonly property bool bluetooth: Bluez.Manager.bluetoothOperational
    readonly property bool hasBluetooth: Bluez.Manager.adapters.length > 0 || Bluez.Manager.bluetoothBlocked
    readonly property var paired: Array.from(Bluez.Manager.devices).filter(device => device.paired)
    readonly property var connected: paired.filter(device => device.connected)
    function setBluetooth(on) {
        Bluez.Manager.bluetoothBlocked = !on
        for (const adapter of Bluez.Manager.adapters)
            adapter.powered = on
    }

    readonly property bool quiet: Notifications.Server.inhibited
    Brightness.ScreenBrightnessControl { id: screenControl; isSilent: true }
    readonly property alias screens: screenControl
    Instantiator {
        id: displays
        model: screenControl.displays
        delegate: QtObject {
            required property string displayName
            required property int brightness
            required property int maxBrightness
        }
    }
    readonly property var display: displays.count > 0 ? displays.objectAt(0) : null
    function setDisplay(name, amount) { screenControl.setBrightness(name, Math.round(amount)) }

    Mpris.Mpris2Model { id: media }
    readonly property var player: media.currentPlayer
    readonly property bool playing: player?.playbackStatus === Mpris.PlaybackStatus.Playing
    readonly property var sink: Volume.Server.defaultSink
    readonly property var source: Volume.Server.defaultSource
    function setLevel(device, amount) {
        if (!device) return
        device.volume = Math.round(amount)
        device.muted = amount <= 0
    }
    Volume.SourceModel { id: inputs }
    Volume.SinkModel { id: outputs }
    Volume.SourceOutputModel { id: recordings }
    Volume.SinkInputModel { id: playback }
    PipeWire.MediaMonitor { id: camera; role: PipeWire.MediaRole.Camera }
    function objects(model) {
        const values = []
        const role = model.role("PulseObject")
        for (let i = 0; i < model.count; ++i) {
            const object = model.data(model.index(i, 0), role)
            if (object) values.push(object)
        }
        return values
    }
    readonly property var outputDevices: objects(outputs)
    readonly property var inputDevices: objects(inputs)
    readonly property var captures: objects(recordings).filter(stream =>
        !stream.corked && !stream.virtualStream && stream.properties["stream.monitor"] !== "true")
    readonly property var microphones: captures.filter(stream => inputDevices.some(input => input.index === stream.deviceIndex))
    readonly property var monitors: captures.filter(stream => {
        const target = stream.properties["target.object"]
        return outputDevices.some(output => output.index === stream.deviceIndex)
            || (target && objects(playback).some(player => player.properties["object.serial"] === target))
    })
    readonly property bool cameraActive: camera.runningCount > 0
    readonly property bool capturing: cameraActive || microphones.length > 0 || monitors.length > 0
    readonly property color privacyColor: cameraActive ? "#32d74b" : microphones.length ? "#ff9f0a" : "#bf5af2"
    readonly property string privacyIcon: cameraActive ? "camera" : microphones.length ? "mic" : "monitor"
    readonly property string privacyDescription: [cameraActive ? "Camera" : "", microphones.length ? "Microphone" : "",
        monitors.length ? "System Audio" : ""].filter(Boolean).join(" · ")
    function appName(stream) {
        return stream?.properties["application.name"] || stream?.name || ""
    }
    readonly property string activity: cameraActive ? "Camera" : appName(microphones[0] || monitors[0]) || privacyDescription
}
