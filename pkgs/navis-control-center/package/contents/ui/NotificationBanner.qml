pragma ComponentBehavior: Bound
import QtQuick
import org.kde.notificationmanager as NM
import "Native" 1.0 as Native

// Plasma places the delegate, while the actual surface can stay hidden for
// alerts already displayed in the open stack. Timers and sound remain live.
QtObject {
    id: banner
    required property var host
    required property var center
    required property var model
    required property int index
    required property string notificationId
    readonly property var items: host.popupNotificationsModel
    readonly property var settings: host.notificationSettings
    readonly property bool runningJob: model?.type === NM.Notifications.JobType
                                       && model.jobState !== NM.Notifications.JobStateStopped
    readonly property bool autoDismiss: runningJob && !settings.permanentJobPopups
    readonly property int duration: autoDismiss || model?.timeout === -1
        ? settings.popupTimeout + (model?.urls?.length ? 5000 : 0) : model?.timeout ?? 0
    readonly property var updated: model?.updated

    property int x
    property int y
    property bool visible: false
    readonly property bool covered: center.visible && center.showingNotifications && !card.replying
    readonly property int width: Math.min(host.popupWidth + 2 * surface.inset,
                                          Math.max(1, host.screenRect.width - 2 * host.popupEdgeDistance))
    readonly property int height: covered ? 0 : card.implicitHeight + surface.inset
    onHeightChanged: schedulePlacement()
    onWidthChanged: schedulePlacement()
    onUpdatedChanged: if (lifetime?.running) lifetime.restart()

    readonly property Native.BannerWindow surface: Native.BannerWindow {
        notification: banner.items.index(banner.index, 0)
        x: banner.x
        y: banner.y
        width: banner.width
        height: banner.card.implicitHeight + inset
        visible: banner.visible && !banner.covered
        critical: banner.model?.urgency === NM.Notifications.CriticalUrgency
                  || (banner.model?.urgency === NM.Notifications.NormalUrgency
                      && !banner.settings.inhibitNotificationsWhenFullscreen)
        replying: banner.card.replying
    }

    function schedulePlacement() {
        if (host) Qt.callLater(host.positionPopups)
    }

    function expire() {
        if (!model || index < 0) return
        if (autoDismiss) {
            model.dismissed = true
        } else if (model.resident || (!model.transient && card.actionable)) {
            // Keep the original action token usable from history.
            model.expired = true
        } else {
            items.expire(items.index(index, 0))
        }
    }

    readonly property Timer lifetime: Timer {
        interval: Math.max(1, banner.duration)
        running: banner.visible && !banner.covered && banner.duration > 0 && !banner.card.interacting
        onTriggered: banner.expire()
    }

    readonly property Item card: NotificationCard {
        parent: banner.surface.contentItem
        x: banner.surface.inset; y: banner.surface.inset
        width: banner.width - 2 * banner.surface.inset
        itemData: banner.surface.noticeData
        row: banner.index
        sourceModel: banner.items
        center: banner.center
        onOpenHistory: {
            if (!banner.center.visible || banner.center.page !== "Notifications")
                banner.center.notificationCenterTriggered()
            if (banner.visible && !banner.runningJob) banner.expire()
        }
        onHoveredChanged: if (hovered && banner.index >= 0 && banner.model) banner.model.read = true
        onReplyingChanged: if (replying) Qt.callLater(focusReply)
        Component.onCompleted: {
            if (banner.host.inhibited && banner.model) banner.model.wasAddedDuringInhibition = false
            if (!job && entry.desktopEntry && !entry.notifyRcName) {
                banner.settings.registerKnownApplication(entry.desktopEntry)
                banner.settings.save()
            }
            banner.items.stopTimeout(banner.items.index(row, 0))
        }
    }
}
