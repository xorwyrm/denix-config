pragma ComponentBehavior: Bound
import QtQuick
import org.kde.plasma.extras as PlasmaExtras
import "Native" 1.0 as Native

// The system and app-name widgets still own their menus, actions, and
// keyboard focus. The highlight follows their actual popup lifetime.
Item {
    id: highlight
    required property Item button
    required property font menuFont
    property bool systemMenu: false
    property color logoColor: "white"
    readonly property Item label: systemMenu ? button?.contentItem?.children[0] ?? null
                                            : button?.contentItem ?? null
    readonly property bool active: !!button?.menuOpen
    property QtObject popup

    parent: button
    anchors.centerIn: parent
    width: systemMenu ? 42 : (button?.width ?? 0) + 12
    height: button?.height ?? 0
    z: -1

    Rectangle {
        anchors.centerIn: parent
        width: parent.width
        height: 24
        radius: height / 2
        color: "#24ffffff"
        opacity: highlight.active ? 1 : 0
        Behavior on opacity {
            NumberAnimation { duration: highlight.active ? 0 : 100; easing.type: Easing.OutCubic }
        }
    }

    // Let Plasma anchor the popup to the wider highlight, without
    // increasing the button's hit area or changing panel spacing.
    Binding {
        target: highlight.popup
        when: !!target
        property: "visualParent"
        value: highlight
    }

    Binding {
        target: highlight.button?.background ?? null
        when: !!target
        property: "visible"
        value: false
    }
    Binding {
        target: highlight.label
        when: !!target && highlight.active
        property: "color"
        value: "white"
    }
    Binding {
        target: highlight.label
        when: !!target && logo.visible
        property: "visible"
        value: false
    }
    // Use the system face's own mark when available. Other machines
    // retain the icon supplied by their Plasma theme.
    Text {
        id: logo
        anchors.centerIn: parent
        anchors.verticalCenterOffset: -1
        visible: highlight.systemMenu && Native.PanelFonts.hasSystemFace
        text: visible ? "\uf8ff" : ""
        font: Native.PanelFonts.face(20, Font.Normal)
        color: highlight.active ? "white" : highlight.logoColor
        renderType: Text.NativeRendering
        Accessible.ignored: true
    }

    Native.BarMenuStyle { id: style }
    // Plasma may not associate actions with the native menu until the
    // first open. That signal still comes before the first paint.
    function applyStyle() {
        popup = button?.data.find(item => item instanceof PlasmaExtras.Menu) ?? null
        style.attach(popup, menuFont, systemMenu)
    }
    Component.onCompleted: applyStyle()
    onButtonChanged: if (style) applyStyle()
    onActiveChanged: if (active && style) applyStyle()
}
