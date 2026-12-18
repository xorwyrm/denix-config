pragma ComponentBehavior: Bound
import QtQuick

Column {
    id: editor
    required property var center
    width: 300; spacing: 3
    Row {
        anchors.horizontalCenter: parent.horizontalCenter
        spacing: 12
        Repeater {
            model: 4
            delegate: Hit {
                required property int index
                width: 54; height: 54
                symbol: editor.center.shortcuts[index]
                symbolSize: 26
                text: "Position " + (index + 1) + ", " + editor.center.available[symbol]
                filled: index === editor.center.editing
                ink: filled ? "#096de5" : "white"
                onClicked: editor.center.editing = index
            }
        }
    }
    CCText {
        height: 34; anchors.horizontalCenter: parent.horizontalCenter
        text: editor.center.editing < 0 ? "Select a control to replace" :
              "Choose a control for position " + (editor.center.editing + 1)
        textWeight: Font.Normal; opacity: 0.8
    }
    Repeater {
        model: editor.center.editing >= 0 ? Object.keys(editor.center.available) : []
        delegate: Choice {
            required property string modelData
            symbol: modelData; text: editor.center.available[symbol]
            selected: editor.center.shortcuts[editor.center.editing] === symbol
            link: false
            onClicked: editor.center.assign(symbol)
        }
    }
}
