import QtQuick

// Critically damped response, sampled over ten time constants. Using a
// shared curve keeps a moving lens, its content and its neighbours in step.
NumberAnimation {
    duration: 390
    easing.type: Easing.BezierSpline
    easing.bezierCurve: [
        0.04812, 0,       0.10654, 0.34120, 0.2, 0.59429,
        0.25860, 0.75298, 0.32052, 0.85062, 0.4, 0.90888,
        0.51562, 0.99362, 0.66755, 0.99849, 1,   1
    ]
}
