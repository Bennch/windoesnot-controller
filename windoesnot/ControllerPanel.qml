import QtQuick
import QtQuick.Layouts

Item {
    id: panel
    implicitWidth: 320
    implicitHeight: 260
    property var controllers: []
    property color accentColor: "#fe6f2d"
    property int borderRadius: 10
    property bool darkMode: true
    property string uiLanguage: "de"
    readonly property color accentTextColor: (0.2126 * accentColor.r + 0.7152 * accentColor.g + 0.0722 * accentColor.b) > 0.65 ? "#17120e" : "white"
    signal openControllerApp()

    Rectangle {
        anchors.fill: parent
        color: panel.darkMode ? "#ee202020" : "#f2f2f2"
        border.color: panel.darkMode ? "#3a3a3f" : "#c0c0c0"
        border.width: 1
        topLeftRadius: panel.borderRadius
        topRightRadius: panel.borderRadius
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 18
        spacing: 12
        Text {
            text: panel.uiLanguage === "de" ? "Controller" : "Controllers"
            color: panel.darkMode ? "white" : "#202020"
            font.pixelSize: 19
            font.bold: true
        }
        Text {
            visible: panel.controllers.length === 0
            text: panel.uiLanguage === "de" ? "Kein Controller verbunden" : "No controller connected"
            color: panel.darkMode ? "#aaaaaa" : "#555555"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
        }
        ListView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: panel.controllers
            delegate: Text {
                required property var modelData
                width: ListView.view.width
                height: 32
                text: "🎮  " + modelData.name + (modelData.transport === "usb" ? " · USB" :
                      modelData.transport === "bluetooth" ? " · Bluetooth" : "")
                color: panel.darkMode ? "white" : "#202020"
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
            }
        }
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 38
            radius: panel.borderRadius
            color: panel.accentColor
            Text {
                anchors.centerIn: parent
                text: panel.uiLanguage === "de" ? "Controller-App öffnen" : "Open controller app"
                color: panel.accentTextColor
            }
            MouseArea { anchors.fill: parent; onClicked: panel.openControllerApp() }
        }
    }
}
