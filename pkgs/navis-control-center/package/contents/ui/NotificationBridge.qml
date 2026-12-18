pragma ComponentBehavior: Bound
import QtQuick
import plasma.applet.org.kde.plasma.notifications as PlasmaAlerts

// Plasma owns the filtered model, sound playback, placement, global shortcuts,
// and timeouts for filtered entries. Change just the window it instantiates.
// Unloading Control Center restores the tray's original delegate and bindings.
Item {
    id: bridge
    required property Item applet
    required property var center
    readonly property var host: PlasmaAlerts.Globals
    readonly property bool attached: host.plasmoidItem === applet && !!host.popupInstantiator
                                     && !!host.popupNotificationsModel && !!host.notificationSettings
    readonly property bool serving: attached && host.popupInstantiator.delegate === banner

    Component {
        id: banner
        NotificationBanner {
            host: bridge.host
            center: bridge.center
        }
    }
    Binding {
        id: provider
        target: bridge.host.popupInstantiator
        property: "delegate"
        when: bridge.attached
        value: banner
    }
    Binding {
        id: shared
        target: bridge.center
        property: "notificationHost"
        when: bridge.serving
        value: bridge.host
    }
    Binding {
        id: corner
        target: bridge.host
        property: "popupLocation"
        when: bridge.serving
        value: Qt.AlignTop | Qt.AlignRight
    }
    Binding {
        id: cardWidth
        target: bridge.host
        property: "popupWidth"
        when: bridge.serving
        value: 344
    }
    Binding {
        id: edge
        target: bridge.host
        property: "popupEdgeDistance"
        // Together with the six-pixel inset in BannerWindow this puts the
        // first visible card 12 px from both edges, like Control Center.
        when: bridge.serving
        value: 6
    }
    Binding {
        id: gap
        target: bridge.host
        property: "popupSpacing"
        when: bridge.serving
        // The overhanging close button already reserves six pixels.
        value: 0
    }
    // Place incoming alerts below the visible controls, ignoring the
    // transparent padding used by the compositor to feather the backdrop.
    QtObject {
        id: occupied
        readonly property bool visible: bridge.center.visible
        readonly property int x: bridge.center.x + bridge.center.width - width
        readonly property int y: bridge.center.y
        readonly property int width: bridge.center.panelWidth
        readonly property int height: bridge.center.panelHeight
    }
    Binding {
        id: obstruction
        target: bridge.host
        property: "obstructingDialog"
        when: bridge.serving && bridge.center.visible
              && bridge.center.screen === bridge.host.visualParent?.Window.window?.screen
        value: occupied
    }
    Component.onDestruction: {
        obstruction.when = false
        gap.when = false
        edge.when = false
        cardWidth.when = false
        corner.when = false
        shared.when = false
        provider.when = false
    }
}
