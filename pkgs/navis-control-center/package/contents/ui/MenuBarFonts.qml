pragma ComponentBehavior: Bound
import QtQuick
import "Native" 1.0 as Native

// Scope the typography and menu treatment to this panel. The bindings
// restore the applets' original presentation when the launcher is removed.
QtObject {
    id: bar
    required property Item panel
    required property Item clockFace

    function representation(plugin) {
        const slot = panel?.children.find(item => item.applet?.plasmoid?.pluginName === plugin)
        return slot?.applet?.fullRepresentationItem ?? null
    }
    readonly property Item nameButton: representation("org.navis.appname")
    readonly property Item menus: representation("org.kde.plasma.appmenu")
    readonly property font label: Native.PanelFonts.face(13, Font.Normal)
    readonly property font time: Native.PanelFonts.face(13, Font.Normal, true)

    readonly property BarMenu systemMenu: BarMenu {
        button: bar.representation("org.navis.systemmenu")
        systemMenu: true
        // The hidden icon can retain its black mask color at login.
        // Follow the visible menu text as the panel theme changes.
        logoColor: bar.nameButton?.contentItem?.color ?? "white"
        menuFont: bar.label
    }
    readonly property BarMenu applicationMenu: BarMenu {
        button: bar.nameButton
        menuFont: bar.label
    }

    readonly property Binding applicationName: Binding {
        target: bar.nameButton?.contentItem ?? null
        when: !!target
        property: "font"
        value: Native.PanelFonts.face(13, Font.Bold)
    }

    // The panel snaps the button to whole pixels, but the label decides
    // whether to elide using fractional text advances. Round outwards
    // before the applet applies its normal maximum width.
    readonly property Binding applicationWidth: Binding {
        target: bar.nameButton
        when: !!target
        property: "implicitWidth"
        value: target ? Math.ceil(target.implicitContentWidth + target.leftPadding + target.rightPadding) + 1 : 0
    }

    // The menu buttons are recreated when the focused application changes.
    readonly property Instantiator menuLabels: Instantiator {
        model: bar.menus?.children.filter(button => button.hasOwnProperty("buttonIndex")
                                                  && button.contentItem instanceof Text) ?? []
        delegate: Binding {
            required property var modelData
            target: modelData?.contentItem ?? null
            when: !!target
            property: "font"
            value: bar.label
        }
    }

    // Plasma measures the one-line date and time with hidden labels. Give
    // those the same metrics as the visible text so the clock never jumps.
    function clockLabels(item) {
        const labels = []
        for (const child of item.children) {
            if (child instanceof Text) labels.push(child)
            else if (child.children.length) labels.push(...clockLabels(child))
        }
        return labels
    }
    readonly property Instantiator clockLabelsBinding: Instantiator {
        model: bar.clockFace?.objectName === "digital-clock-compactrepresentation"
               && bar.clockFace.oneLineMode ? bar.clockLabels(bar.clockFace) : []
        delegate: Binding {
            required property var modelData
            target: modelData ?? null
            when: !!target
            property: "font"
            value: bar.time
        }
    }
}
