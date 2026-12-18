pragma ComponentBehavior: Bound
import QtQuick
import "Native" 1.0 as Native

Native.ControlWindow {
    id: windowRoot
    required property Services stateSource
    required property var controls
    required property Item tray
    signal saveControls(var choices)
    signal toggleAppearance()

    property var history: []
    property var notificationHost: null
    readonly property string page: history[history.length - 1] || ""
    readonly property bool showingNotifications: page === "Notifications"
    property bool opening: false
    property int stackHeight: 96
    property int editing: -1
    onPageChanged: editing = -1
    readonly property var available: ({
        overview: "Overview", mirror: "Screen Mirroring", dark: "Dark Mode", desktop: "Show Desktop",
        bell: "Notifications", mic: "Microphone", eject: "Storage", power: "Power", music: "Now Playing"
    })
    readonly property var shortcuts: controls?.length === 4 ? controls : ["dark", "desktop", "overview", "mirror"]

    property Item originTile: null
    property real travel: 0
    readonly property bool inDetail: page !== "" && !showingNotifications
    readonly property bool moving: inDetail && !!originTile && travel < 1
    readonly property rect detailBox: Qt.rect(detailClip.x, detailClip.y, detailClip.width, detailClip.height)
    readonly property PanelMotion motion: PanelMotion {
        target: windowRoot
        property: "travel"
        onFinished: if (to === 0) {
            const origin = windowRoot.originTile
            windowRoot.originTile = null
            windowRoot.history = []
            if (origin) origin.forceActiveFocus(Qt.OtherFocusReason)
        }
    }

    function navigate(name, tile = null) {
        if (tile && !page && name !== "Notifications") {
            originTile = tile
            travel = 0
            motion.to = 1
            history = [name]
            motion.start()
            return
        }
        motion.stop()
        travel = 1
        history = history.concat(name)
    }
    function openAt(launcher, notifications) {
        // Choose the next view before mapping the surface. Never put the
        // controls back under the outgoing notification animation.
        motion.stop()
        originTile = null
        travel = 0
        history = notifications ? ["Notifications"] : []
        if (visible) return
        opening = true
        toggle(launcher)
        opening = false
    }
    function back() {
        if (editing >= 0) editing = -1
        else if (showingNotifications && history.length === 1) hide()
        else if (history.length > 1) history = history.slice(0, -1)
        else if (inDetail && originTile) {
            if (motion.running && motion.to === 0) return
            motion.stop()
            motion.to = 0
            motion.start()
        } else if (page) history = []
        else hide()
    }
    function run(action, tile = null) {
        switch (action) {
        case "dark":
            toggleAppearance()
            break
        case "overview":
        case "desktop":
            hide()
            shortcut("kwin", available[action])
            break
        default:
            navigate(available[action], tile)
        }
    }
    function assign(action) {
        let result = Array.from(shortcuts)
        const previous = result.indexOf(action)
        if (previous !== -1) result[previous] = result[editing]
        result[editing] = action
        saveControls(result)
        editing = -1
    }
    function focusMode() { shortcut("plasmashell", "toggle do not disturb") }
    // Use the banner width for the stack. The rest of Control Center keeps
    // its usual 324 px width and shares the same right edge.
    readonly property int panelWidth: Math.max(324, notificationHost?.popupWidth ?? 344) + 24
    // KWin treats narrower vertical slices as cards emerging from a stack.
    // The empty state is a full card and uses the same glass as a notice.
    readonly property int minimumNoticeHeight: 60
    readonly property int noticeRadius: 22
    readonly property color noticeTint: darkMode ? "#56252934" : "#a0fbfcff"
    readonly property int panelHeight: showingNotifications ? stackHeight
                                      : (inDetail && !moving ? detailClip.y + details.height
                                                            : home.y + home.height) + 12
    readonly property int stackLimit: Math.max(160, (notices.Screen.desktopAvailableHeight || notices.Screen.height) - 64)
    // Both views use the same backdrop. KWin feathers it into the desktop
    // inside transparent margins that never receive pointer input.
    width: panelWidth + 120
    title: showingNotifications ? "Control Center — Notifications" : "Control Center"
    // Keep both the Wayland buffers and KWin's glass textures at a stable
    // size as cards fan out. The input mask and feather follow the content.
    height: showingNotifications ? stackLimit : Math.min(stackLimit, Math.max(home.y + home.height + 12, panelHeight) + 88)
    scrollArea: showingNotifications ? Qt.rect(notices.x + 6, 6, notices.width - 14, stackHeight - 12)
                                     : Qt.rect(0, 0, 0, 0)
    property var historyPanes: []
    onSyncPanes: if (notices.item) historyPanes = notices.item.collectPanes(notices.x)
    panes: showingNotifications ? historyPanes
           : inDetail && !moving ? [detailBox] : home.regions
    activePane: moving ? detailBox : Qt.rect(0, 0, 0, 0)
    onVisibleChanged: if (visible) scene.forceActiveFocus()
    readonly property Item scene: FocusScope {
        parent: windowRoot.contentItem
        anchors.fill: parent
        focus: true
        Keys.onEscapePressed: windowRoot.back()
        Keys.onBackPressed: windowRoot.back()
        Keys.onPressed: event => {
            if (!windowRoot.page && event.key === Qt.Key_N && event.modifiers === Qt.NoModifier) {
                windowRoot.navigate("Notifications")
                event.accepted = true
            }
        }
        Home {
            id: home
            x: parent.width - width - 12
            center: windowRoot
            services: windowRoot.stateSource
            visible: !windowRoot.page || windowRoot.moving
            opacity: windowRoot.inDetail ? 1 - windowRoot.travel : 1
        }
        // Swallow clicks through a moving lens without putting either
        // set of controls into the visibly dimmed disabled state.
        MouseArea {
            anchors.fill: parent
            visible: windowRoot.moving
            z: windowRoot.travel < 0.90 ? 1 : 0
            acceptedButtons: Qt.AllButtons
            onWheel: event => event.accepted = true
        }
        Item {
            id: detailClip
            readonly property Item tile: windowRoot.originTile
            readonly property real amount: windowRoot.travel
            function mix(from, to) { return Math.round(from + (to - from) * amount) }
            x: mix(home.x + (tile?.x ?? 0), parent.width - details.width - 8)
            y: mix(home.y + (tile?.y ?? 0), 6)
            width: mix(tile?.width ?? details.width, details.width)
            height: mix(tile?.height ?? details.height, details.height)
            visible: windowRoot.inDetail
            clip: windowRoot.moving
            // Lift the real tile with its live level and artwork. Only its
            // contents crossfade. KWin renders the moving glass underneath.
            ShaderEffectSource {
                anchors.centerIn: parent
                sourceItem: windowRoot.moving ? detailClip.tile : null
                hideSource: true
                visible: !!sourceItem
                width: sourceItem?.width ?? 0
                height: sourceItem?.height ?? 0
                opacity: 1 - detailClip.amount
            }
            Details {
                id: details
                anchors.horizontalCenter: parent.horizontalCenter
                center: windowRoot
                services: windowRoot.stateSource
                opacity: detailClip.amount
            }
        }
        Loader {
            id: notices
            anchors.right: parent.right
            width: windowRoot.panelWidth
            height: windowRoot.stackHeight
            active: windowRoot.showingNotifications && (windowRoot.opening || windowRoot.visible)
            sourceComponent: NotificationHistory { center: windowRoot }
            Binding {
                target: windowRoot
                property: "stackHeight"
                when: !!notices.item
                value: Math.min(notices.item?.implicitHeight || 96, windowRoot.stackLimit)
                restoreMode: Binding.RestoreNone
            }
        }
    }
}
