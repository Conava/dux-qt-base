import QtQuick
import Quickshell

FloatingWindow {
	color: contentItem.palette.window

	Text {
		anchors.centerIn: parent
		text: "hello from dux-qt-runtime"
		color: palette.windowText
	}
}
