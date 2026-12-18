import QtQuick
import "Native" 1.0 as Native

Text {
    property int textSize: 13
    property int textWeight: Font.DemiBold
    font: Native.PanelFonts.face(textSize, textWeight)
    renderType: Text.NativeRendering
    color: "#ecedf0"
    elide: Text.ElideRight
    textFormat: Text.PlainText
    verticalAlignment: Text.AlignVCenter
}
