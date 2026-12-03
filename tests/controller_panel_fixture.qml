import QtQuick
import "../windoesnot" as UI

Item {
    width: 320; height: 260
    UI.ControllerPanel {
        anchors.fill: parent
        controllers: [
            { name: "Xbox Controller", transport: "usb" },
            { name: "Wireless Controller", transport: "bluetooth" }
        ]
    }
    Timer { interval: 500; running: true; onTriggered: Qt.quit() }
}
