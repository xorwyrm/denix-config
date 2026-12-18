pragma ComponentBehavior: Bound
import QtQuick
import org.kde.plasma.core as PlasmaCore

Column {
    id: items
    required property var center
    readonly property var tray: center.tray?.plasmoid ?? null
    readonly property var entries: tray?.systemTrayModel ?? null
    readonly property var routes: ({
        "org.kde.plasma.volume": ["Sound", "volume"],
        "org.kde.plasma.brightness": ["Display", "sun"],
        "org.kde.plasma.mediacontroller": ["Now Playing", "music"],
        "org.kde.plasma.bluetooth": ["Bluetooth", "bluetooth"],
        "org.kde.plasma.notifications": ["Notifications", "bell"],
        "org.kde.plasma.networkmanagement": ["Network", "wired"],
        "org.kde.plasma.cameraindicator": ["Privacy", "camera"],
        "org.kde.plasma.battery": ["Power", "power"],
        "org.kde.kscreen": ["Screen Mirroring", "mirror"],
        "plasmashell_microphone": ["Microphone", "mic"]
    })
    width: 300
    spacing: 2

    Repeater {
        model: items.visible ? items.entries : null
        delegate: Choice {
            id: entry
            required property var model
            required property int index
            readonly property var route: items.routes[model.itemId]
            visible: model.canRender && model.effectiveStatus !== PlasmaCore.Types.HiddenStatus
            text: model.displayText || model.name || model.itemId
            symbol: route?.[1] || "more"
            appIcon: route ? null : model.decoration || model.icon || null

            function showApp(contextMenu) {
                // Anchor application-owned menus to the panel, whose lifetime
                // is independent of this page and its delegates.
                const anchor = items.center.tray
                const host = items.tray
                const position = host.popupPosition(anchor, anchor.width, anchor.height)
                const service = model.DataEngineSource
                const menu = contextMenu || model.ItemIsMenu
                items.center.hide()
                if (menu) host.openContextMenu(service, position, anchor)
                else host.activate(service, position, anchor)
            }
            onClicked: {
                if (route) {
                    items.center.navigate(route[0])
                } else if (model.itemType === "StatusNotifier") {
                    showApp(false)
                } else if (model.itemType === "BackgroundApp") {
                    let item = items.entries.index(index, 0)
                    while (item.valid && item.model.hasOwnProperty("mapToSource"))
                        item = item.model.mapToSource(item)
                    if (item.valid) item.model.openBackgroundApp(item)
                    items.center.hide()
                } else if (model.applet) {
                    const nativeApplet = model.applet.plasmoid
                    items.center.hide()
                    nativeApplet.activated()
                }
            }
            TapHandler {
                acceptedButtons: Qt.RightButton
                enabled: entry.model.itemType === "StatusNotifier"
                onTapped: entry.showApp(true)
            }
        }
    }
}
