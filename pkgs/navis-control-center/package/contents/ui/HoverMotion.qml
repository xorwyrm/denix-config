import QtQuick

// The thumb and the disclosure arrow share the tile's slower hover ramp.
NumberAnimation {
    duration: 300
    easing.type: Easing.BezierSpline
    easing.bezierCurve: [0.123, 0.065, 0.468, 1, 1, 1]
}
