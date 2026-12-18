pragma ComponentBehavior: Bound
import QtQuick
import org.kde.plasma.networkmanagement as NM

Column {
    id: devices
    required property var center
    required property Services services
    readonly property string page: center.page
    readonly property bool network: page === "Network"
    readonly property bool bluetooth: page === "Bluetooth"
    readonly property bool sharing: page === "File Sharing"
    visible: network || bluetooth || sharing
    width: 300; spacing: 2

    Choice {
        visible: devices.network
        text: "Ethernet"
        symbol: "wired"
        selected: devices.services.ethernetConnected
        detail: devices.services.ethernetStatus
        onClicked: devices.center.launch("kcm_networkmanagement")
    }
    Choice {
        visible: devices.network
        text: "Wi-Fi"
        detail: !enabled ? "Wireless unavailable" : devices.services.networkName
        symbol: selected ? "wifi" : "wifi-off"
        selected: devices.services.wifi
        enabled: devices.services.wifiAvailable
        toggle: true
        onClicked: devices.services.setWifi(!selected)
    }
    Repeater {
        model: devices.network && devices.services.wifi ? devices.services.networkList : null
        delegate: Choice {
            required property var model
            readonly property bool connected: model.ConnectionState === NM.Enums.Activated
            visible: model.Type === NM.Enums.Wireless
            text: model.ItemUniqueName || model.Name || "Wi-Fi"
            symbol: "wifi"
            selected: connected
            detail: connected ? "Connected" : model.ConnectionState === NM.Enums.Activating ? "Connecting…" :
                    model.Uuid ? "Known Network" : ""
            onClicked: {
                if (!model.Uuid) devices.center.launch("kcm_networkmanagement")
                else if (connected) devices.services.connections.deactivateConnection(model.ConnectionPath, model.DevicePath)
                else devices.services.connections.activateConnection(model.ConnectionPath, model.DevicePath, model.SpecificPath)
            }
        }
    }
    Choice {
        visible: devices.network
        symbol: "wired"; text: "Network Settings…"
        onClicked: devices.center.launch("kcm_networkmanagement")
    }
    Choice {
        visible: devices.bluetooth || devices.sharing
        text: "Bluetooth"
        symbol: selected ? "bluetooth" : "bluetooth-off"
        toggle: true
        selected: devices.services.bluetooth
        enabled: devices.services.hasBluetooth
        detail: !enabled ? "No adapter" : ""
        onClicked: devices.services.setBluetooth(!selected)
    }
    Repeater {
        model: devices.bluetooth && devices.services.bluetooth ? devices.services.paired : []
        delegate: Choice {
            required property var modelData
            text: modelData.name
            symbol: "bluetooth"
            detail: selected ? "Connected" : "Not Connected"
            selected: modelData.connected
            link: false
            onClicked: selected ? modelData.disconnectFromDevice() : modelData.connectToDevice()
        }
    }
    Choice {
        visible: devices.sharing
        text: "Send Files…"; symbol: "share"
        detail: enabled ? "Choose a device and files" : "Turn on Bluetooth to send files"
        enabled: devices.services.bluetooth
        onClicked: devices.center.launch("bluedevil-sendfile")
    }
    Choice {
        visible: devices.bluetooth && devices.services.bluetooth
        symbol: "bluetooth"; text: "Pair a Device…"
        onClicked: devices.center.launch("bluedevil-wizard")
    }
    Choice {
        visible: devices.bluetooth || devices.sharing
        symbol: "more"; text: "Bluetooth Settings…"
        onClicked: devices.center.launch("kcm_bluetooth")
    }
}
