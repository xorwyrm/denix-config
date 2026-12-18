pragma ComponentBehavior: Bound
import QtQuick
import Qt5Compat.GraphicalEffects
import org.kde.kirigami as Kirigami
import org.kde.notificationmanager as NM
import org.kde.taskmanager as Tasks
import "Native" 1.0 as Native

Item {
    id: card
    required property var itemData
    readonly property var entry: itemData ?? ({})
    required property var sourceModel
    required property int row
    required property var center
    property bool inHistory: false
    property bool expanded: false
    property bool fullText: false
    property bool moreOptions: false
    property bool replying: false
    property real stackProgress: 0
    signal openHistory()
    signal showStack()
    signal clearStack()
    signal detailsSettled()
    readonly property bool stacked: inHistory && entry.stackCount > 1 && !entry.stackOpen
    readonly property int layers: inHistory && entry.stackCount > 1 && !entry.stackIndex
                                  ? Math.min(2, entry.stackCount - 1) : 0
    readonly property int stackDepth: Math.round(layers * 8 * (1 - stackProgress))
    readonly property bool job: entry.type === NM.Notifications.JobType
    readonly property bool running: job && entry.jobState !== NM.Notifications.JobStateStopped
    readonly property bool paused: running && entry.jobState === NM.Notifications.JobStateSuspended
    readonly property bool critical: entry.urgency === NM.Notifications.CriticalUrgency
    readonly property bool hoverableClose: !!entry.closable || ((!inHistory || !!entry.currentBanner) && !!entry.dismissable)
    readonly property bool hovered: hover.hovered || closeButton.hovered
    readonly property bool interacting: hovered || replying || activate.down || drop.containsDrag || activeFocus
    readonly property bool actionable: entry.hasDefaultAction || entry.hasReplyAction
                                       || !!entry.actionLabels?.length || !!entry.configureActionLabel
    readonly property int behavior: entry.resident ? NM.Notifications.None : NM.Notifications.Close
    readonly property bool dark: center.darkMode
    readonly property color ink: dark ? "#f7f8fc" : "#17191f"
    readonly property string sender: entry.applicationName || ""
    readonly property bool systemService: /^(kded[56]?|plasmashell|plasma workspace|kde daemon|notify-send)$/i.test(sender)
    readonly property string appName: systemService ? "System" : sender || "Notifications"
    readonly property bool conversation: !!entry.image && (/^(im|email)\./.test(entry.category) ||
        /discord|telegram|messages|signal|element|slack|whatsapp/i.test(sender))
    readonly property string appIcon: {
        if (!systemService) return entry.applicationIconName || entry.iconName || entry.desktopEntry || ""
        if (/^screenshot\b/i.test(entry.summary)) return "accessories-screenshot"
        if (/\bUSB\b/i.test(entry.summary) || /^drive-/.test(entry.iconName)) return "system-file-manager"
        return "preferences-system"
    }
    readonly property string headline: {
        const summary = entry.summary || ""
        if (job && !running)
            return (summary || "Transfer") + (entry.jobError ? " — Failed" : " — Finished")
        return summary || (systemService ? "System" : sender) || "Notification"
    }
    readonly property string sourceLine: critical ? "TIME SENSITIVE" : ""
    // Plasma supplies sanitized XHTML, with a document declaration and
    // wrapper. StyledText preserves links and line breaks with bounded elision.
    readonly property string message: (entry.body || "").replace(/^<\?xml[^>]*>\s*/i, "")
        .replace(/^<html>|<\/html>\s*$/gi, "").replace(/<img\b[^>]*>/gi, "").trim()
    readonly property int corner: center.noticeRadius
    readonly property bool jobActions: running ? !!entry.suspendable || !!entry.killable
                                              : job && !entry.jobError && !!entry.destination
    readonly property bool hasOptions: stacked || jobActions || !!entry.hasReplyAction || !!entry.actionLabels?.length
                                       || !!entry.urls?.length || (!!entry.configurable && !entry.hasDefaultAction)
    readonly property bool longText: fullText || messageText.truncated || titleText.truncated
    readonly property bool hasActions: longText || !!entry.hasDefaultAction || !!entry.hasReplyAction
                                       || !!entry.actionLabels?.length || !!entry.urls?.length
                                       || jobActions
    readonly property bool secondary: hasActions && (!!entry.configurable || stacked || !inHistory)
    readonly property bool showingTools: hovered || expanded || replying || activate.visualFocus
                                         || more.visualFocus || closeButton.visualFocus || quickAction.visualFocus
    readonly property string timeLabel: {
        const when = isNaN(entry.updated) ? entry.created : entry.updated
        if (!inHistory || !when || isNaN(when)) return ""
        const day = date => Date.UTC(date.getFullYear(), date.getMonth(), date.getDate())
        const age = Math.round((day(new Date()) - day(when)) / 86400000)
        const time = Qt.formatTime(when, "h:mm AP")
        if (age < 1) return time
        if (age === 1) return "Yesterday, " + time
        return age < 7 ? age + " days ago" : Qt.formatDate(when, "MMM d")
    }

    implicitHeight: Math.max(center.minimumNoticeHeight, contents.implicitHeight + 26 - Math.round(actionArea.reveal * 6))
    height: implicitHeight
    function itemIndex() { return sourceModel.index(row, 0) }
    function dismiss(wholeStack = false) {
        if (row < 0 || !sourceModel) return
        if (stacked && wholeStack) clearStack()
        else if (entry.closable) sourceModel.close(itemIndex())
        else if (entry.dismissable) sourceModel.setData(itemIndex(), true, NM.Notifications.DismissedRole)
    }
    function openAction(name) {
        if (row < 0 || !sourceModel) return
        if (entry.notifyRcName === "libnotificationmanager") {
            if (!inHistory) openHistory()
            else dismiss()
            return
        }
        const model = sourceModel, index = itemIndex(), mode = behavior
        if (name) model.invokeAction(index, name, mode)
        else model.invokeDefaultAction(index, mode)
        if (inHistory) center.hide()
    }
    // Plasma can associate a passive notification with an already-open app.
    // Choose its frontmost window when there is a group of matching tasks.
    function activateSender() {
        const tasks = center.notificationHost?.tasksModel
        if (!tasks || !entry.desktopEntry || job || row < 0) return false
        for (let i = 0; i < tasks.rowCount(); ++i) {
            const parent = tasks.index(i, 0)
            if (tasks.data(parent, Tasks.AbstractTasksModel.AppId) !== entry.desktopEntry + ".desktop") continue
            let selected = parent
            let top = -1
            for (let j = 0; j < tasks.rowCount(parent); ++j) {
                const child = tasks.index(j, 0, parent)
                const order = tasks.data(child, Tasks.AbstractTasksModel.StackingOrder)
                if (order > top) {
                    selected = child
                    top = order
                }
            }
            tasks.requestActivate(selected)
            if (!entry.resident && entry.closable) sourceModel.close(itemIndex())
            return true
        }
        return false
    }

    function activateCard() {
        if (stacked) showStack()
        else if (entry.hasDefaultAction) openAction("")
        else if (hasOptions || longText) toggleDetails()
        else if (activateSender()) {
            if (inHistory) center.hide()
        } else if (inHistory && entry.configurable) toggleDetails()
        else if (inHistory) return
        else openHistory()
    }
    function toggleDetails() {
        expanded = !expanded
    }
    onExpandedChanged: if (!expanded) {
        replying = false
        moreOptions = false
        fullText = false
    }
    function focusReply() { replyBox.item?.input.forceActiveFocus(Qt.MouseFocusReason) }
    function sendReply() {
        const replyInput = replyBox.item?.input
        if (!replyInput || !replyInput.text.trim() || row < 0 || !entry.hasReplyAction) return
        const message = replyInput.text
        replyInput.clear()
        replying = false
        sourceModel.reply(itemIndex(), message, behavior)
    }
    function openUrl(url) {
        if (row < 0 || !url || !Qt.openUrlExternally(url)) return
        if (!entry.resident && entry.closable) dismiss()
        if (inHistory) center.hide()
    }
    function urlTitle(url) {
        const name = url.toString().split("/").pop() || "item"
        try { return decodeURIComponent(name) } catch (error) { return name }
    }

    HoverHandler { id: hover }
    // Just the lower edges of the next two cards peek out of the stack.
    Item {
        y: card.height; height: card.stackDepth; width: parent.width
        clip: true
        Repeater {
            model: card.stackDepth ? card.layers : 0
            delegate: Rectangle {
                required property int index
                readonly property int level: card.layers - index
                x: level * 10
                y: level * 8 - height
                height: 46; radius: card.corner
                width: card.width - 2 * x
                color: card.dark ? "#252731" : "#f3f4f6"
                opacity: level === 1 ? 0.18 : 0.25
            }
        }
        TapHandler { enabled: card.stacked; onTapped: card.showStack() }
    }
    Rectangle {
        anchors.fill: parent
        radius: card.corner
        color: card.hovered ? (card.dark ? "#5d343640" : "#beffffff") : card.center.noticeTint
        Behavior on color { ColorAnimation { duration: 115 } }
    }
    Hit {
        id: activate
        anchors.fill: parent
        curvature: card.corner
        emphasize: false
        text: [card.stacked ? card.entry.stackCount + " notifications" : "",
               card.sourceLine, card.headline, card.entry.accessibleDescription].filter(Boolean).join(", ")
        onClicked: card.activateCard()
        contentItem: Item {}
        TapHandler {
            acceptedButtons: Qt.MiddleButton
            onTapped: if (card.hoverableClose) card.dismiss()
        }
    }
    DropArea {
        id: drop
        anchors.fill: parent
        enabled: !card.inHistory && !!card.entry.hasDefaultAction
        Timer {
            interval: 300
            running: drop.containsDrag
            onTriggered: card.openAction("")
        }
    }

    Column {
        id: contents
        y: 13
        width: parent.width
        spacing: 0

        Item {
            id: header
            width: parent.width
            height: Math.max(34, labels.implicitHeight)
            Item {
                x: 11; width: 36; height: 36
                anchors.verticalCenter: parent.verticalCenter
                Kirigami.Icon {
                    id: icon
                    anchors.fill: parent
                    roundToIconSize: false
                    source: card.conversation ? card.entry.image
                        : card.appIcon || card.entry.image || "preferences-system-notifications"
                    smooth: true
                    layer.enabled: card.conversation
                    layer.effect: OpacityMask {
                        maskSource: Rectangle { width: icon.width; height: icon.height; radius: width / 2 }
                    }
                }
                Kirigami.Icon {
                    visible: card.conversation && valid
                    width: 18; height: width; x: 23; y: 23
                    roundToIconSize: false
                    source: card.conversation ? card.appIcon : ""
                }
                Rectangle {
                    visible: !icon.valid
                    anchors.centerIn: parent
                    width: 32; height: 32; radius: 9
                    color: "#2587ed"
                    Glyph { width: 20; anchors.centerIn: parent; glyph: "bell" }
                }
            }
            Column {
                id: labels
                x: 58
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - x - 15 - (picture.valid ? 42 : 0)
                readonly property int trailing: Math.max(picture.valid ? 0 : 24,
                    card.expanded && card.secondary ? 48 : stamp.implicitWidth + 5)
                CCText {
                    width: labels.width - labels.trailing
                    text: card.sourceLine
                    visible: !!text
                    color: card.ink
                    textSize: card.critical ? 11 : 13
                    opacity: card.critical ? 0.64 : 1
                    lineHeightMode: Text.FixedHeight
                    lineHeight: 16
                }
                CCText {
                    id: titleText
                    width: labels.width - (card.sourceLine ? 0 : labels.trailing)
                    text: card.headline
                    color: card.ink
                    wrapMode: Text.Wrap
                    maximumLineCount: card.fullText ? 4 : 1
                    lineHeightMode: Text.FixedHeight
                    lineHeight: 16
                }
                CCText {
                    id: messageText
                    width: parent.width
                    visible: !!text
                    textWeight: Font.Normal
                    color: card.ink
                    opacity: 0.95
                    textFormat: card.job ? Text.PlainText : Text.StyledText
                    text: card.message
                    linkColor: card.dark ? "#9cd1ff" : "#0057bf"
                    onLinkActivated: link => card.stacked ? card.showStack() : card.openUrl(link)
                    wrapMode: Text.Wrap
                    maximumLineCount: card.fullText ? (card.inHistory ? 48 : 9) : card.inHistory ? 4 : 3
                    lineHeightMode: Text.FixedHeight
                    lineHeight: 16
                    // Mask the last two lines under the hover action, without
                    // changing wrapping or covering the glass with a solid fill.
                    layer.enabled: quickAction.visible
                    layer.effect: OpacityMask {
                        maskSource: Item {
                            width: messageText.width; height: messageText.height
                            Rectangle {
                                width: parent.width
                                height: Math.max(0, parent.height - 32)
                            }
                            Rectangle {
                                id: fadeMask
                                width: parent.width; height: Math.min(32, parent.height)
                                anchors.bottom: parent.bottom
                                readonly property real limit: Math.max(0.25, Math.min(1,
                                    (quickAction.x - labels.x) / Math.max(1, width)))
                                gradient: Gradient {
                                    orientation: Gradient.Horizontal
                                    GradientStop { position: fadeMask.limit - 0.18; color: "white" }
                                    GradientStop { position: fadeMask.limit; color: Qt.rgba(1, 1, 1, 1 - quickAction.opacity) }
                                }
                            }
                        }
                    }
                }
            }
            Kirigami.Icon {
                id: picture
                x: parent.width - 50; width: 35; height: 35
                anchors.verticalCenter: parent.verticalCenter
                source: !card.conversation && card.appIcon && card.entry.image ? card.entry.image : null
                visible: valid && !card.showingTools
                roundToIconSize: false
                smooth: true
            }
            CCText {
                id: stamp
                anchors.right: labels.right
                visible: opacity > 0
                text: card.timeLabel
                textWeight: Font.Normal; textSize: 11
                color: card.ink
                opacity: card.showingTools ? 0 : 0.48
                Behavior on opacity { PanelMotion { duration: 205 } }
            }
            Hit {
                id: extras
                x: more.x - 23; y: more.y; width: 23; height: 25
                visible: card.expanded && card.secondary && !card.replying
                text: card.moreOptions ? "Notification actions" : "More options"
                symbol: "more"; symbolSize: 15; ink: card.ink
                opacity: hovered || card.moreOptions ? 1 : 0.66
                onClicked: card.moreOptions = !card.moreOptions
            }
            Hit {
                id: more
                x: parent.width - 37; y: -5; width: 25; height: 25
                text: card.expanded ? "Show less" : "Show details and actions"
                enabled: card.showingTools && (card.expanded || card.hasOptions || card.longText)
                visible: opacity > 0
                emphasize: false
                symbol: "chevron"; symbolSize: 12; ink: card.ink
                opacity: !enabled ? 0 : hovered || card.expanded ? 0.95 : 0.56
                rotation: card.expanded ? 90 : 0
                Behavior on rotation { PanelMotion { duration: 320 } }
                Behavior on opacity { PanelMotion { duration: 205 } }
                onClicked: card.toggleDetails()
            }
        }

        Row {
            visible: card.running
            x: 58; height: 23; spacing: 8
            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                width: card.width - 124; height: 4; radius: 2
                color: "#398a91a0"
                Rectangle {
                    height: 4; radius: 2
                    width: parent.width * Math.max(0, Math.min(100, card.entry.percentage)) / 100
                    color: card.paused ? "#a5a7ae" : "#459dff"
                }
            }
            CCText {
                anchors.verticalCenter: parent.verticalCenter
                text: card.paused ? "Paused" : card.entry.percentage > 0 ? card.entry.percentage + "%" : "Working"
                textSize: 11; color: card.ink
            }
        }

        Item {
            id: actionArea
            x: 14; width: parent.width - 28
            property real reveal: card.expanded && !card.replying ? 1 : 0
            height: Math.round((actions.implicitHeight + 12) * reveal)
            opacity: reveal
            visible: reveal > 0 && actions.implicitHeight > 0
            enabled: card.expanded && reveal > 0.8
            clip: reveal < 1
            Behavior on reveal {
                PanelMotion { onFinished: if (card.expanded) card.detailsSettled() }
            }
            Loader {
                id: actions
                active: card.expanded || actionArea.reveal > 0
                width: parent.width
                anchors.bottom: parent.bottom
                sourceComponent: Column {
                    id: buttons
                    component Action: Hit {
                        id: action
                        width: buttons.width
                        height: 29
                        curvature: 8
                        property bool accent: false
                        Rectangle {
                            width: parent.width; height: 1
                            color: card.ink
                            opacity: 0.11
                        }
                        contentItem: CCText {
                            text: action.text
                            horizontalAlignment: Text.AlignHCenter
                            color: action.accent ? (card.dark ? "#a8d4ff" : "#045ec2") : card.ink
                            textWeight: Font.Medium
                            textSize: 12
                        }
                    }
                    Action {
                        visible: card.longText && !card.moreOptions
                        text: card.fullText ? "Show Less" : "Show More"
                        onClicked: {
                            card.fullText = !card.fullText
                            Qt.callLater(() => card.detailsSettled())
                        }
                    }
                    Action {
                        visible: card.stacked && (!card.secondary || card.moreOptions)
                        text: "Show all (" + (card.entry.stackCount ?? 0) + ")"
                        onClicked: {
                            card.expanded = false
                            card.showStack()
                        }
                    }
                    Action {
                        visible: !card.moreOptions && !!card.entry.hasDefaultAction
                        text: card.entry.defaultActionLabel || "Show"
                        onClicked: card.openAction("")
                    }
                    Action {
                        visible: !card.moreOptions && !!card.entry.hasReplyAction
                        text: card.entry.replyActionLabel || "Reply"
                        accent: true
                        onClicked: {
                            card.replying = true
                            Qt.callLater(card.focusReply)
                        }
                    }
                    Repeater {
                        model: actionArea.reveal && !card.moreOptions ? card.entry.actionLabels ?? [] : null
                        delegate: Action {
                            required property int index
                            required property string modelData
                            text: modelData.replace(/&(?!&)/g, "")
                            onClicked: {
                                const name = card.entry.actionNames[index]
                                if (name) card.openAction(name)
                            }
                        }
                    }
                    Action {
                        visible: !card.moreOptions && card.running && !!card.entry.suspendable
                        text: card.paused ? "Resume" : "Pause"
                        onClicked: card.paused ? card.sourceModel.resumeJob(card.itemIndex())
                                              : card.sourceModel.suspendJob(card.itemIndex())
                    }
                    Action {
                        visible: !card.moreOptions && card.running && !!card.entry.killable
                        text: "Cancel"
                        onClicked: card.sourceModel.killJob(card.itemIndex())
                    }
                    Action {
                        readonly property url destination: card.entry.destination || ""
                        visible: !card.moreOptions && card.job && !card.running && !card.entry.jobError && !!destination.toString()
                        text: "Open"
                        onClicked: card.openUrl(destination)
                    }
                    Repeater {
                        model: actionArea.reveal && !card.moreOptions ? card.entry.urls ?? [] : null
                        delegate: Action {
                            required property url modelData
                            text: "Open " + card.urlTitle(modelData)
                            onClicked: card.openUrl(modelData)
                        }
                    }
                    Action {
                        visible: !!card.entry.configurable && (!card.secondary || card.moreOptions)
                        text: card.entry.configureActionLabel || "Settings…"
                        onClicked: card.sourceModel.configure(card.itemIndex())
                    }
                    Action {
                        visible: !card.inHistory && (!card.secondary || card.moreOptions)
                        text: "Notification Center"
                        onClicked: card.openHistory()
                    }
                }
            }
        }
        Loader {
            id: replyBox
            x: 15; width: parent.width - 30; height: 32
            active: card.replying
            visible: active
            sourceComponent: Rectangle {
                property alias input: replyInput
                radius: 16
                color: card.dark ? "#40000000" : "#70ffffff"
                border.color: "#7093c9ff"
                TextInput {
                    id: replyInput
                    x: 13; width: send.x - x - 5; height: parent.height
                    font: Native.PanelFonts.face(13, Font.Normal)
                    renderType: TextInput.NativeRendering
                    verticalAlignment: TextInput.AlignVCenter
                    color: card.ink; selectByMouse: true
                    clip: true
                    Accessible.name: card.entry.replyPlaceholderText || "Reply"
                    onAccepted: card.sendReply()
                    Keys.onEscapePressed: card.replying = false
                    CCText {
                        visible: !replyInput.text && !replyInput.inputMethodComposing
                        text: replyInput.Accessible.name
                        width: parent.width; height: parent.height
                        color: card.ink; opacity: 0.6; textWeight: Font.Normal
                    }
                }
                NoticeButton {
                    id: send
                    anchors.right: parent.right; anchors.rightMargin: 3
                    anchors.verticalCenter: parent.verticalCenter
                    text: card.entry.replySubmitButtonText || "Send"
                    width: Math.min(implicitWidth, parent.width / 2)
                    enabled: !!replyInput.text.trim()
                    accent: true
                    onClicked: card.sendReply()
                }
            }
        }
    }
    NoticeButton {
        id: quickAction
        anchors.right: parent.right; anchors.rightMargin: 10
        y: contents.y + header.height - height + 3
        height: 22; width: disclosure ? 80 : 64
        visible: opacity > 0
        enabled: card.showingTools && !card.expanded && !card.replying
        opacity: enabled ? 1 : 0
        Behavior on opacity { PanelMotion { duration: 210 } }
        text: card.hasOptions ? "Options" : "Show"
        disclosure: card.hasOptions
        inkColor: card.ink
        onClicked: {
            if (card.hasOptions) card.expanded = true
            else card.activateCard()
        }
    }
    NoticeClose {
        id: closeButton
        x: -6; y: -4
        dark: card.dark; overhang: true
        onHoveredChanged: if (!hovered) showLabel = false
        onVisibleChanged: if (!visible) showLabel = false
        Timer {
            running: card.stacked && closeButton.hovered && !closeButton.down
            interval: 550
            onTriggered: closeButton.showLabel = true
        }
        enabled: card.hoverableClose && card.showingTools
        visible: opacity > 0
        opacity: enabled ? 1 : 0
        Behavior on opacity { PanelMotion { duration: 210 } }
        text: showLabel ? "Clear All" : card.running ? "Hide progress" : "Dismiss notification"
        onClicked: card.dismiss(showLabel)
    }
}
