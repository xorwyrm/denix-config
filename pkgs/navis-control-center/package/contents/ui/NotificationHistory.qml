pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Effects
import org.kde.notificationmanager as NM
import "Native" 1.0 as Native

ListView {
    id: listRoot
    required property var center
    readonly property bool dark: center.darkMode
    readonly property color ink: dark ? "#f7f8fc" : "#17191f"
    readonly property var settings: center.notificationHost?.notificationSettings ?? localSettings
    readonly property var banners: center.notificationHost?.popupNotificationsModel ?? null
    property bool clearMenu: false
    property string movingGroup: ""
    property real spread: 0
    property int movingRows: 0

    // The mask identifies each glass lens. KWin applies a softer, continuous
    // blur behind the gaps and the free-standing section headings.
    function collectPanes(left) {
        const result = []
        for (const row of contentItem.children) {
            if (!row.collectPanes) continue
            const offset = Math.round(row.y - contentY)
            if (offset < height && offset + row.height > 0)
                row.collectPanes(result, left, offset)
        }
        return result
    }

    implicitHeight: Math.max(64, Math.ceil(contentHeight))
    boundsBehavior: Flickable.StopAtBounds
    pixelAligned: true
    clip: true
    currentIndex: -1
    keyNavigationEnabled: true
    header: Item { width: listRoot.width; height: 12 }
    onMovementStarted: clearMenu = false
    Keys.onEscapePressed: event => {
        if (clearMenu) clearMenu = false
        else event.accepted = false
    }

    NM.Settings { id: localSettings }
    NM.Notifications {
        id: saved
        showExpired: true
        showDismissed: true
        showAddedDuringInhibition: true
        ignoreBlacklistDuringInhibition: true
        showJobs: listRoot.settings.jobsInNotifications
        blacklistedDesktopEntries: listRoot.settings.historyBlacklistedApplications
        blacklistedNotifyRcNames: listRoot.settings.historyBlacklistedServices
        urgencies: NM.Notifications.CriticalUrgency | NM.Notifications.NormalUrgency
                   | (listRoot.settings.lowPriorityHistory ? NM.Notifications.LowUrgency : 0)
        groupMode: NM.Notifications.GroupDisabled
        sortMode: NM.Notifications.SortByDate
        sortOrder: Qt.DescendingOrder
    }

    model: Native.NotificationStacks {
        id: stacks
        history: saved
        banners: listRoot.banners
    }

    PanelMotion {
        id: fold
        target: listRoot
        property: "spread"
        duration: 465
        onFinished: listRoot.finishFold()
    }
    function finishFold() {
        if (movingGroup) stacks.setExpanded(movingGroup, fold.to === 1, 0)
        movingGroup = ""
    }
    function switchStack(head) {
        const key = head.dataRow.stackKey
        if (!key || head.index < 0 || head.dataRow.stackCount < 2) return
        const reversing = movingGroup === key
        const opening = reversing ? fold.to === 0 : !head.dataRow.stackOpen
        fold.stop()
        if (!reversing) {
            finishFold()
            // Include the gap after each card. Keep rows beyond the
            // viewport virtual until motion settles.
            movingRows = Math.min(head.dataRow.stackCount - 1,
                                  Math.ceil(center.stackLimit / (center.minimumNoticeHeight + 6)))
            spread = opening ? 0 : 1
            movingGroup = key
            stacks.setExpanded(key, true, movingRows + 1)
        }
        fold.to = opening ? 1 : 0
        fold.start()
        if (head.index >= 0 && head.y + head.height + 44 > contentY + height)
            positionViewAtIndex(head.index, ListView.Beginning)
    }
    function clearSaved(row) {
        // The model supplies stable indexes including the folded-away items.
        for (const savedItem of stacks.historyItems(row)) {
            if (!savedItem.valid) continue
            const item = saved.index(savedItem.row, 0)
            if (saved.data(item, NM.Notifications.ClosableRole)) saved.close(item)
        }
    }
    function clearBanners(all) {
        clearMenu = false
        if (all) clearSaved(-1)
        if (!banners) return
        // Work backwards as a dismissal removes its row from the popup model.
        for (let i = banners.rowCount() - 1; i >= 0; --i) {
            const item = banners.index(i, 0)
            if (!item.valid) continue
            if (all && banners.data(item, NM.Notifications.ClosableRole))
                banners.close(item)
            else if (banners.data(item, NM.Notifications.DismissableRole))
                banners.setData(item, true, NM.Notifications.DismissedRole)
            else if (banners.data(item, NM.Notifications.TransientRole))
                banners.expire(item)
            else
                banners.setData(item, true, NM.Notifications.ExpiredRole)
        }
    }

    component Heading: CCText {
        height: 22
        textSize: 17
        textWeight: Font.DemiBold
        color: "#dfffffff"
        layer.enabled: true
        layer.effect: MultiEffect {
            shadowEnabled: true
            shadowColor: "#99000000"
            shadowVerticalOffset: 1
            shadowHorizontalOffset: 0
            shadowBlur: 0.55
            blurMax: 6
        }
    }

    delegate: Item {
        id: rowItem
        required property var noticeData
        required property int index
        readonly property var dataRow: noticeData ?? ({})
        readonly property bool section: !!dataRow.startsHistory
        readonly property bool group: !!dataRow.startsStack
        readonly property int depth: dataRow.stackIndex ?? 0
        readonly property bool folding: listRoot.movingGroup !== "" && listRoot.movingGroup === dataRow.stackKey
        readonly property real amount: {
            if (!folding) return dataRow.stackOpen ? 1 : 0
            // The two visible layers follow the head. Deeper cards start
            // beneath them in order but all finish on the same beat.
            return Math.max(0, 1 - (1 - listRoot.spread) * (1 + Math.max(0, depth - 2) * 0.7))
        }
        readonly property int inset: folding ? Math.round(Math.min(depth, 2) * 10 * (1 - amount)) : 0
        readonly property int titleY: index > 0 ? 10 : 0
        readonly property int groupY: section ? titleY + 44 : 16
        function collectPanes(result, left, offset) {
            // Only expose the portion that has emerged from behind the
            // preceding card, or KWin will join the two glass outlines.
            const cardHeight = notice.height + Math.min(0, notice.y)
            const cardY = offset + Math.max(0, notice.y)
            if (cardHeight > 1 && cardY < listRoot.height && cardY + cardHeight > 0)
                result.push(Qt.rect(left + 12 + inset, cardY, notice.width - 2 * inset, cardHeight))
            // Each exposed edge is a separate part of the glass stack.
            // Keep one pixel between contours in the Wayland blur region.
            for (let layer = 0; layer < notice.layers; ++layer) {
                const edge = Math.min(8, notice.stackDepth - layer * 8)
                if (edge < 2) break
                const dx = (layer + 1) * 10
                const top = offset + notice.y + notice.height + layer * 8 + 1
                if (top < listRoot.height && top + edge > 0)
                    result.push(Qt.rect(left + 12 + dx, top, notice.width - 2 * dx, edge - 1))
            }
            if (section && offset + titleY + 21 > 0)
                result.push(Qt.rect(left + width - 32, offset + titleY + 1, 20, 20))
            if (group && groupY + 23 < notice.y && offset + groupY + 21 > 0) {
                result.push(Qt.rect(left + width - 112, offset + groupY + 1, 73, 20))
                result.push(Qt.rect(left + width - 32, offset + groupY + 1, 20, 20))
            }
        }
        width: listRoot.width
        height: depth > 0 && folding ? Math.round((notice.height + 6) * amount)
                                 : notice.y + notice.height + notice.stackDepth + 6
        clip: depth > 0 && folding && amount < 1
        z: 1 + 1 / (1 + depth)

        Loader {
            x: 13; y: rowItem.titleY; height: 22; width: parent.width - 25
            active: rowItem.section
            sourceComponent: Item {
                Heading { text: "Notification Center"; width: parent.width - 28 }
                NoticeClose {
                    anchors.right: parent.right; y: 1
                    dark: listRoot.dark
                    text: "Clear notification history"
                    onClicked: listRoot.clearSaved(-1)
                }
            }
        }

        Loader {
            x: 13; y: rowItem.groupY; height: 22; width: parent.width - 25
            active: rowItem.group
            opacity: Math.max(0, rowItem.amount * 1.5 - 0.5)
            enabled: rowItem.amount > 0.85
            sourceComponent: Item {
                Heading {
                    text: notice.appName
                    width: fewer.x - 8
                    textSize: 16
                }
                NoticeButton {
                    id: fewer
                    anchors.right: clear.left; anchors.rightMargin: 7; y: 1
                    width: 73; height: 20
                    text: "Show less"
                    inkColor: listRoot.ink
                    onClicked: listRoot.switchStack(rowItem)
                }
                NoticeClose {
                    id: clear
                    anchors.right: parent.right; y: 1
                    dark: listRoot.dark
                    text: "Clear notifications from " + notice.appName
                    onClicked: if (rowItem.index >= 0) listRoot.clearSaved(rowItem.index)
                }
            }
        }

        Loader {
            id: notice
            // Qt can prepare deeper cards between frames while they are
            // still entirely covered. Finish synchronously on first exposure.
            asynchronous: rowItem.folding && rowItem.depth > 0 && rowItem.amount === 0
            readonly property int layers: item?.layers ?? 0
            readonly property int stackDepth: item?.stackDepth ?? 0
            readonly property string appName: item?.appName ?? ""
            x: 12
            y: rowItem.depth && rowItem.folding ? rowItem.height - height - 6
                 : (rowItem.section ? rowItem.titleY + 29 : 0)
                   + (rowItem.group ? Math.round(44 * rowItem.amount) : 0)
            width: parent.width - 24
            opacity: rowItem.depth && rowItem.folding ? rowItem.amount : 1
            visible: rowItem.height > 0
            transform: Scale {
                origin.x: notice.width / 2
                xScale: 1 - rowItem.inset * 2 / Math.max(1, notice.width)
            }
            sourceComponent: NotificationCard {
                stackProgress: rowItem.amount
                itemData: rowItem.dataRow
                row: rowItem.dataRow.sourceRow ?? -1
                inHistory: true
                sourceModel: rowItem.dataRow.currentBanner ? listRoot.banners : saved
                center: listRoot.center
                onShowStack: {
                    expanded = false
                    listRoot.switchStack(rowItem)
                }
                onClearStack: if (rowItem.index >= 0) listRoot.clearSaved(rowItem.index)
                onDetailsSettled: Qt.callLater(() => {
                    if (rowItem.index >= 0) listRoot.positionViewAtIndex(rowItem.index, ListView.Contain)
                })
            }
        }
        MouseArea {
            anchors.fill: notice
            visible: rowItem.folding && rowItem.amount <= 0.9
            hoverEnabled: true
            acceptedButtons: Qt.AllButtons
        }
    }

    footer: Item {
        id: bottom
        width: listRoot.width
        height: actions.y + actions.height + (listRoot.clearMenu ? 73 : 12)
        function collectPanes(result, left, offset) {
            result.push(Qt.rect(left + actions.x, offset + actions.y, edit.width, edit.height))
            if (options.visible) result.push(Qt.rect(left + actions.x + options.x, offset + actions.y, options.width, options.height))
            if (popup.visible) result.push(Qt.rect(left + popup.x, offset + popup.y, popup.width, popup.height))
            if (empty.visible) result.push(Qt.rect(left + empty.x, offset + empty.y, empty.width, empty.height))
        }
        Rectangle {
            id: empty
            visible: !listRoot.count
            x: 12; width: listRoot.width - 24
            height: listRoot.center.minimumNoticeHeight
            radius: listRoot.center.noticeRadius
            color: listRoot.center.noticeTint
            CCText {
                anchors.centerIn: parent
                text: "No Recent Notifications"
                color: listRoot.ink
                textWeight: Font.Medium
                opacity: 0.8
            }
        }

        Row {
            id: actions
            anchors.horizontalCenter: parent.horizontalCenter
            y: empty.visible ? empty.y + empty.height + 16 : 10
            spacing: 7
            NoticeButton {
                id: edit
                text: "Edit Widgets"
                width: 87; height: 24
                inkColor: listRoot.ink
                onClicked: listRoot.center.editWidgets()
            }
            NoticeClose {
                id: options
                visible: listRoot.count > 0
                height: 24
                dark: listRoot.dark
                text: "Clear notifications"
                onClicked: {
                    listRoot.clearMenu = !listRoot.clearMenu
                    if (listRoot.clearMenu) Qt.callLater(() => listRoot.positionViewAtEnd())
                }
            }
        }
        Rectangle {
            id: popup
            visible: listRoot.clearMenu && options.visible
            width: 164; height: 58; radius: 12
            color: listRoot.dark ? "#8e242631" : "#caffffff"
            x: Math.min(parent.width - width - 6, actions.x + options.x - 16)
            y: actions.y + actions.height + 5
            Column {
                anchors.centerIn: parent
                Repeater {
                    model: ["Clear Banners Only", "Clear All Notifications"]
                    delegate: Hit {
                        required property int index
                        required property string modelData
                        width: 156; height: 25; curvature: 8
                        text: modelData
                        enabled: index === 1 || listRoot.banners?.count > 0
                        onClicked: listRoot.clearBanners(index === 1)
                        contentItem: CCText {
                            leftPadding: 11
                            text: parent.text
                            textWeight: Font.Medium
                            color: listRoot.ink
                        }
                    }
                }
            }
        }
    }
    displaced: Transition {
        enabled: !listRoot.movingGroup
        PanelMotion { property: "y"; duration: 320 }
    }
    Rectangle {
        visible: listRoot.contentHeight > listRoot.height
        width: 3; radius: 1.5
        height: listRoot.height * listRoot.visibleArea.heightRatio
        y: listRoot.height * listRoot.visibleArea.yPosition
        x: listRoot.width - 7
        color: listRoot.ink
        opacity: listRoot.moving ? 0.55 : 0
        Behavior on opacity { NumberAnimation { duration: 180 } }
    }
}
