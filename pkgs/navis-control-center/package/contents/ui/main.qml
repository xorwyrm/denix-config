pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import org.kde.kirigami as Kirigami
import org.kde.plasma.plasmoid

PlasmoidItem {
    id: root
    preferredRepresentation: fullRepresentation
    Plasmoid.constraintHints: Plasmoid.CanFillArea

    // Find the adjacent applets without relying on a particular panel ID.
    readonly property Item panelSlot: {
        let slot = parent
        while (slot && !(slot.parent instanceof GridLayout))
            slot = slot.parent
        return slot
    }
    readonly property Item traySlot: panelSlot?.parent?.children.find(item =>
        item.applet?.plasmoid?.pluginName === "org.kde.plasma.systemtray") ?? null
    readonly property Item tray: traySlot?.applet ?? null
    readonly property Item clock: panelSlot?.parent?.children.find(item =>
        item.applet?.plasmoid?.pluginName === "org.kde.plasma.digitalclock")?.applet ?? null
    MenuBarFonts {
        panel: root.panelSlot?.parent ?? null
        clockFace: root.clock?.compactRepresentationItem?.item ?? null
    }
    readonly property Item grid: tray?.visibleLayout ?? null
    // Match the tray's icon pitch only when we immediately follow it.
    // Plasma adds smallSpacing around the grid, half on each side.
    Binding {
        id: spacing
        target: root.panelSlot
        property: "Layout.leftMargin"
        when: !!root.traySlot && root.grid?.count > 0 && !root.tray.vertical
              && root.panelSlot.appletIndex === root.traySlot.appletIndex + 1
        value: -Math.round((root.panelSlot?.parent?.columnSpacing ?? 0)
                           + Kirigami.Units.smallSpacing / 2 + (34 - (root.grid?.cellWidth ?? 34)) / 2)
    }
    readonly property Item expander: tray?.visibleLayout?.parent?.children.find(item => item.hasOwnProperty("arrowAnimationDuration")) ?? null
    Binding {
        id: disclosure
        target: root.expander
        property: "visible"
        when: !!target
        value: false
    }
    Component.onDestruction: {
        spacing.when = false
        disclosure.when = false
    }
    Plasmoid.onActivated: toggleControls()
    function toggleControls() {
        if (popup.visible && !popup.showingNotifications) popup.back()
        else popup.openAt(root, false)
    }
    function toggleNotifications() {
        if (popup.visible && popup.showingNotifications) {
            popup.hide()
            return
        }
        popup.openAt(root, true)
    }
    // The clock keeps its own calendar, tooltips, wheel and context menu.
    // Only an unmodified primary click is routed to Notification Center.
    MouseArea {
        id: clockButton
        parent: root.clock?.compactRepresentationItem?.item ?? null
        anchors.fill: parent
        enabled: !!parent && parent.hasOwnProperty("wasExpanded")
        acceptedButtons: Qt.LeftButton
        scrollGestureEnabled: false
        // This feedback belongs to the press, independent of which panel
        // stays open. Fade only on release so even a short click is visible.
        Rectangle {
            parent: clockButton.parent
            anchors.centerIn: parent
            z: -1
            width: clockButton.width + 12
            height: 26
            radius: height / 2
            color: "#36ffffff"
            opacity: clockButton.pressed ? 1 : 0
            Behavior on opacity {
                NumberAnimation { duration: clockButton.pressed ? 0 : 100; easing.type: Easing.OutCubic }
            }
        }
        onPressed: mouse => {
            if (mouse.modifiers !== Qt.NoModifier) {
                mouse.accepted = false
                return
            }
            root.toggleNotifications()
        }
    }
    fullRepresentation: Hit {
        id: launcher
        Layout.minimumWidth: 34
        Layout.preferredWidth: 34
        Layout.maximumWidth: 34
        Layout.fillHeight: true
        implicitWidth: 34
        implicitHeight: 26
        text: "Control Center"
        background: Rectangle {
            anchors.centerIn: parent
            width: 34; height: 26; radius: 13
            color: (popup.visible && !popup.showingNotifications) || launcher.down || launcher.visualFocus ? "#36ffffff" : "transparent"
            Behavior on color { ColorAnimation { duration: 95 } }
        }
        contentItem: Item {
            Image {
                anchors.centerIn: parent
                width: 22; height: 22
                source: "../icons/controls.svg"
                sourceSize: Qt.size(44, 44)
            }
            Rectangle {
                visible: services.capturing
                anchors.verticalCenter: parent.verticalCenter
                anchors.right: parent.right
                anchors.rightMargin: -1
                width: 6; height: 6; radius: 3
                color: services.privacyColor
                Accessible.name: services.privacyDescription
                Accessible.role: Accessible.Indicator
            }
        }
        onPressed: root.toggleControls()
        TapHandler {
            acceptedButtons: Qt.MiddleButton
            onTapped: root.toggleNotifications()
        }
    }

    // The compiled notification applet registers its QML module when the
    // tray loads it. Keep that optional dependency out of the launcher.
    Instantiator {
        model: root.tray?.plasmoid?.systemTrayModel ?? null
        delegate: Loader {
            required property var model
            readonly property Item host: model.itemId === "org.kde.plasma.notifications" ? model.applet ?? null : null
            onHostChanged: {
                if (host) setSource("NotificationBridge.qml", { applet: host, center: popup })
                else source = ""
            }
        }
    }

    Services { id: services }
    Center {
        id: popup
        onNotificationCenterTriggered: root.toggleNotifications()
        stateSource: services
        controls: Plasmoid.configuration.quickControls
        onSaveControls: choices => Plasmoid.configuration.quickControls = choices
        onToggleAppearance: {
            // Remember the user's preferred palette for each appearance.
            if (popup.colorScheme) {
                if (popup.darkMode) Plasmoid.configuration.darkScheme = popup.colorScheme
                else Plasmoid.configuration.lightScheme = popup.colorScheme
            }
            popup.applyColorScheme(popup.darkMode ? Plasmoid.configuration.lightScheme : Plasmoid.configuration.darkScheme)
        }
        tray: root.tray
    }
}
