pragma ComponentBehavior: Bound
import QtQuick

Item {
    id: slider
    required property string label
    required property real value
    property real maximum: 1
    property real step: maximum / 16
    property bool showThumb: false
    signal adjusted(real amount)
    readonly property bool interacting: area.pressed
    readonly property bool hot: area.containsMouse || area.pressed || activeFocus || showThumb
    readonly property real effective: area.pressed || settle.running ? requested : value
    property real requested: 0
    property real pull: 0
    property real drift: 0
    readonly property real thumbInset: 15
    implicitHeight: 42
    enabled: maximum > 0
    activeFocusOnTab: true
    Accessible.role: Accessible.Slider
    Accessible.name: label
    readonly property real minimumValue: 0
    readonly property real maximumValue: maximum
    readonly property real stepSize: step
    Accessible.description: Math.round(100 * effective / Math.max(1, maximum)) + "%"
    Accessible.onIncreaseAction: change(effective + step)
    Accessible.onDecreaseAction: change(effective - step)
    Keys.onLeftPressed: event => increment(event, -1)
    Keys.onRightPressed: event => increment(event, 1)
    Keys.onUpPressed: event => increment(event, 1)
    Keys.onDownPressed: event => increment(event, -1)
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
            change(event.key === Qt.Key_Home ? 0 : maximum)
            event.accepted = true
        }
    }
    function increment(event, direction) {
        change(effective + direction * step / ((event.modifiers & Qt.ShiftModifier) ? 4 : 1))
    }
    function change(next) {
        if (!enabled) return
        next = Math.max(0, Math.min(maximum, next))
        requested = next
        settle.restart()
        adjusted(next)
    }
    // Display/DDC readback may arrive after the pointer has already moved.
    Timer { id: settle; interval: 210 }
    ShaderEffect {
        anchors.fill: parent
        property vector2d extent: Qt.vector2d(width, height)
        property real fraction: Math.max(0, Math.min(1, slider.effective / Math.max(1, slider.maximum)))
        property real reveal: slider.hot ? 1 : 0
        property real held: area.pressed ? 1 : 0
        property real bend: slider.pull
        property real offsetY: slider.drift
        property real thumbInset: slider.thumbInset
        fragmentShader: "Native/thumb.frag.qsb"
        Behavior on reveal { HoverMotion {} }
        Behavior on held { NumberAnimation { duration: 155; easing.type: Easing.OutCubic } }
        Behavior on bend { SmoothedAnimation { duration: 85; velocity: -1 } }
        Behavior on offsetY { SmoothedAnimation { duration: 70; velocity: -1 } }
    }
    Timer { id: relax; interval: 75; onTriggered: slider.pull = 0 }
    MouseArea {
        id: area
        anchors.fill: parent
        hoverEnabled: true
        preventStealing: true
        property real grabOffset
        property real lastX
        function seek(px) {
            slider.change((px - slider.thumbInset - grabOffset) * slider.maximum
                          / Math.max(1, width - 2 * slider.thumbInset))
        }
        onPressed: mouse => {
            slider.requested = settle.running ? slider.requested : slider.value
            const center = slider.thumbInset + (width - 2 * slider.thumbInset)
                           * Math.min(1, slider.requested / slider.maximum)
            grabOffset = Math.abs(mouse.x - center) < 18 ? mouse.x - center : 0
            lastX = mouse.x
            if (!grabOffset && Math.abs(mouse.x - center) > 0.5) seek(mouse.x)
        }
        onPositionChanged: mouse => {
            if (!pressed) return
            slider.pull = Math.max(-3.2, Math.min(3.2, (mouse.x - lastX) * 0.44))
            slider.drift = Math.max(-3, Math.min(3, (mouse.y - height / 2) * 0.21))
            lastX = mouse.x
            relax.restart()
            seek(mouse.x)
        }
        onReleased: { slider.drift = 0; slider.pull = 0; settle.restart() }
        onCanceled: { slider.drift = 0; slider.pull = 0; settle.stop() }
        onWheel: event => {
            let delta = event.pixelDelta.y ? event.pixelDelta.y / 36 : (event.angleDelta.y || event.angleDelta.x) / 120
            if (delta) slider.increment(event, delta)
            event.accepted = true
        }
    }
}
