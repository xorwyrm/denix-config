import QtQuick
import Qt5Compat.GraphicalEffects

Image {
    id: icon
    property string glyph: ""
    property color ink: "#f6f7f9"
    source: glyph ? "../icons/" + glyph + ".svg" : ""
    width: 22
    height: width
    fillMode: Image.PreserveAspectFit
    sourceSize: Qt.size(width * 2, height * 2)
    smooth: true
    layer.enabled: true
    layer.effect: ColorOverlay { color: icon.ink }
}
