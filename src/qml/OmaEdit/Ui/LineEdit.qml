import QtQuick
import QtQuick.Controls as C
C.TextField {
    id: input
    property string hint: ""
    // Tooltip: what this control changes, shown after the usual delay.
    property string tip: ""
    hoverEnabled: true
    placeholderText: ""
    Accessible.name: hint
    Accessible.description: tip
    Text {
        anchors.fill: parent
        anchors.leftMargin: input.leftPadding
        anchors.rightMargin: input.rightPadding
        text: input.hint
        visible: input.text.length === 0 && input.preeditText.length === 0
        color: Theme.textMuted
        font: input.font
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    implicitHeight: Theme.hControl + Theme.s2
    padding: Theme.s2
    leftPadding: padding; rightPadding: padding
    topPadding: Math.min(padding, Theme.s1, Math.max(0, (height - font.pixelSize) / 2))
    bottomPadding: topPadding
    leftInset: 0; rightInset: 0
    topInset: 0; bottomInset: 0
    verticalAlignment: TextInput.AlignVCenter
    color: Theme.textPrimary
    placeholderTextColor: Theme.textMuted
    selectionColor: Theme.accent
    selectedTextColor: Theme.accentText
    font.family: Theme.fontFamily; font.pixelSize: Theme.fsBase
    selectByMouse: true
    background: Rectangle { color: Theme.controlBg; radius: Theme.rControl; border.width: Theme.hairline; border.color: input.activeFocus ? Theme.accent : Theme.border }

    Tooltip { text: input.tip; visible: input.hovered && !input.activeFocus && input.tip !== "" }
}
