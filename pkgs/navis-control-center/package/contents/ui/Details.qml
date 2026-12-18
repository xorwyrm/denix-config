pragma ComponentBehavior: Bound
import QtQuick
import org.kde.plasma.private.batterymonitor as Power

Item {
    id: panel
    required property var center
    required property Services services
    readonly property string page: center.page
    readonly property bool levelPage: page === "Display" || ["Sound", "Output", "Microphone"].includes(page)
    width: 332
    height: Math.max(152, Math.min(548, body.implicitHeight + (levelPage ? 12 : 76)))
    onPageChanged: {
        scroll.contentY = 0
        if (page && !center.showingNotifications && !levelPage) back.forceActiveFocus(Qt.OtherFocusReason)
    }
    Hit {
        id: back
        visible: !panel.levelPage
        x: 12; y: 11; width: 36; height: 36
        symbol: "back"; symbolSize: 20; text: "Back"
        onClicked: panel.center.back()
    }
    CCText {
        visible: !panel.levelPage
        x: 50; y: 10; width: parent.width - 100; height: 38
        text: panel.center.editing >= 0 ? "Edit Controls" : panel.page
        horizontalAlignment: Text.AlignHCenter
        textSize: 16
    }
    Flickable {
        id: scroll
        x: panel.levelPage ? 0 : 16
        y: panel.levelPage ? 6 : 56
        width: parent.width - x * 2
        height: parent.height - y - (panel.levelPage ? 6 : 18)
        clip: true
        contentWidth: width
        contentHeight: body.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.VerticalFlick
        Column {
            id: body
            width: parent.width; spacing: 2

            Devices { center: panel.center; services: panel.services }
            DisplayPage {
                visible: panel.page === "Display"
                center: panel.center; services: panel.services
            }
            AudioPage {
                visible: ["Sound", "Output", "Microphone"].includes(panel.page)
                center: panel.center; services: panel.services
            }
            MediaPage {
                visible: panel.page === "Now Playing"
                center: panel.center; services: panel.services
            }

            Column {
                visible: panel.page === "Screen Mirroring"
                width: 300; spacing: 2
                Repeater {
                    model: panel.page === "Screen Mirroring" ? Qt.application.screens : []
                    delegate: Choice {
                        required property var modelData
                        text: modelData.name
                        detail: modelData.width + " × " + modelData.height
                        symbol: "monitor"; passive: true
                    }
                }
                Choice {
                    text: "Display Settings…"; symbol: "mirror"
                    detail: "Configure mirroring and arrangement"
                    onClicked: panel.center.launch("kcm_kscreen")
                }
            }

            Choice {
                visible: panel.page === "Focus"
                text: "Do Not Disturb"; symbol: "moon"; accent: "#9257e5"
                toggle: true; selected: panel.services.quiet
                onClicked: panel.center.focusMode()
            }
            Choice {
                visible: panel.page === "Focus"
                text: "Notifications"; symbol: "bell"
                onClicked: panel.center.navigate(text)
            }
            Choice {
                visible: panel.page === "Focus"
                text: "Notification Settings…"; symbol: "more"
                onClicked: panel.center.launch("kcm_notifications")
            }

            Column {
                visible: panel.page === "Privacy"
                width: 300; spacing: 2
                Choice {
                    visible: panel.services.cameraActive
                    text: "Camera in use"; symbol: "camera"; passive: true
                    selected: true; accent: "#119e39"
                }
                Repeater {
                    model: panel.page === "Privacy" ? panel.services.microphones.concat(panel.services.monitors) : []
                    delegate: Choice {
                        required property var modelData
                        readonly property bool mic: panel.services.microphones.includes(modelData)
                        text: panel.services.appName(modelData) || "Audio recording"
                        detail: mic ? "Microphone" : "System Audio"
                        symbol: mic ? "mic" : "monitor"
                        passive: true; selected: true
                        accent: mic ? "#ff9f0a" : "#ad46ed"
                    }
                }
                Choice {
                    visible: !panel.services.capturing
                    text: "No active capture"; symbol: "mic"; passive: true
                }
                Choice {
                    text: "Microphone"; symbol: "mic"
                    onClicked: panel.center.navigate(text)
                }
            }

            Power.InhibitionControl { id: sleepControl; isSilent: true }
            Power.PowerProfilesControl { id: profiles; isSilent: true }
            Choice {
                visible: panel.page === "Power"
                text: "Keep Awake"; symbol: "power"
                toggle: true; selected: sleepControl.isManuallyInhibited
                onClicked: selected ? sleepControl.uninhibit() : sleepControl.inhibit("Keep Awake")
            }
            Repeater {
                model: panel.page === "Power" ? profiles.profiles : []
                delegate: Choice {
                    required property string modelData
                    symbol: "power"; selected: profiles.activeProfile === modelData; link: false
                    text: ({"balanced":"Balanced", "power-saver":"Power Saver", "performance":"Performance"})[modelData] || modelData
                    onClicked: profiles.setProfile(modelData)
                }
            }
            Choice {
                visible: panel.page === "Power"
                text: "Energy Settings…"; symbol: "more"
                onClicked: panel.center.launch("kcm_powerdevilprofilesconfig")
            }
            Repeater {
                model: panel.page === "Storage" ? panel.center.volumes() : []
                delegate: Choice {
                    required property var modelData
                    text: modelData.name; symbol: "eject"
                    detail: modelData.available + " available"
                    onClicked: {
                        Qt.openUrlExternally(modelData.path)
                        panel.center.hide()
                    }
                }
            }

            Editor { visible: panel.page === "More Controls"; center: panel.center }
            Column {
                visible: panel.page === "More Controls" && panel.center.editing < 0
                width: 300; spacing: 2
                Repeater {
                    model: ["bell", "mic", "music", "mirror", "eject", "power"]
                    delegate: Choice {
                        required property string modelData
                        text: panel.center.available[modelData]; symbol: modelData
                        onClicked: panel.center.run(modelData)
                    }
                }
                Choice {
                    visible: !!panel.center.tray
                    text: "All Tray Items"; symbol: "more"
                    onClicked: panel.center.navigate(text)
                }
            }
            TrayItems { visible: panel.page === "All Tray Items"; center: panel.center }
        }
    }
    Rectangle {
        visible: scroll.contentHeight > scroll.height
        width: 3; radius: 1.5
        height: scroll.height * scroll.visibleArea.heightRatio
        y: scroll.y + scroll.height * scroll.visibleArea.yPosition
        anchors.right: parent.right; anchors.rightMargin: 8
        color: "#4dffffff"
    }
}
