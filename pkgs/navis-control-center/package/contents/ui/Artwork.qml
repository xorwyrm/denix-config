pragma ComponentBehavior: Bound
import QtQuick
import Qt5Compat.GraphicalEffects

Rectangle {
    id: cover
    required property var player
    width: 44; height: width; radius: width * 0.25
    color: image.status === Image.Ready ? "transparent" : "#19d4e4ff"
    Image {
        id: image
        anchors.fill: parent
        source: cover.player?.artUrl || ""
        asynchronous: true
        fillMode: Image.PreserveAspectCrop
        sourceSize: Qt.size(width * 2, height * 2)
        layer.enabled: true
        layer.effect: OpacityMask {
            maskSource: Rectangle { width: cover.width; height: cover.height; radius: cover.radius }
        }
    }
}
