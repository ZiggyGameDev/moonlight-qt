import QtQuick 2.0
import QtQuick.Controls 2.2

import ComputerManager 1.0
import AutoReconnect 1.0

// moonlight-fixed: shown after a stream ends without the user quitting it. Keeps starting
// the stream to the last PC again (see backend/autoreconnect.h) while the window is focused.
// Esc, gamepad B or the Stop button go back and pause auto-reconnect until the next stream.
Item {
    objectName: qsTr("Reconnecting")

    // Set once we've handed a session to StreamSegue, so leaving the page isn't a cancel
    property bool launching: false

    function tryLaunch()
    {
        if (launching) {
            return
        }

        if (!AutoReconnect.armed) {
            // Paused somewhere else; nothing to do here anymore
            stackView.pop()
            return
        }

        if (!window.visible || !window.active) {
            return
        }

        var session = AutoReconnect.tryCreateSession(ComputerManager)
        if (session === null) {
            return
        }

        launching = true
        retryTimer.stop()

        var component = Qt.createComponent("StreamSegue.qml")
        var segue = component.createObject(stackView, {
            "appName": AutoReconnect.appName,
            "session": session,
            "isResume": true
        })
        stackView.replace(stackView.currentItem, segue, StackView.Immediate)
    }

    StackView.onActivated: {
        toolBar.visible = false
        retryTimer.start()
        tryLaunch()
    }

    StackView.onDeactivating: {
        retryTimer.stop()
        toolBar.visible = true
    }

    StackView.onRemoved: {
        if (!launching) {
            AutoReconnect.pause("cancelled on the reconnect screen")
        }
    }

    Timer {
        id: retryTimer
        interval: 1000
        repeat: true
        onTriggered: tryLaunch()
    }

    Column {
        anchors.centerIn: parent
        width: parent.width * 0.8
        spacing: 15

        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 5

            BusyIndicator {
                id: spinner
                running: visible
            }

            Label {
                height: spinner.height
                text: qsTr("Reconnecting to %1...").arg(AutoReconnect.computerName)
                font.pointSize: 20
                verticalAlignment: Text.AlignVCenter
            }
        }

        Label {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            font.pointSize: 14
            text: (window.visible && window.active) ? AutoReconnect.status
                                                    : qsTr("Waiting for this window to be focused")
        }

        Label {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            font.pointSize: 11
            opacity: 0.7
            visible: AutoReconnect.lastError !== ""
            text: qsTr("Last: %1").arg(AutoReconnect.lastError)
        }

        Button {
            anchors.horizontalCenter: parent.horizontalCenter
            text: qsTr("Stop reconnecting")
            onClicked: stackView.pop()
        }
    }

    Label {
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 50
        anchors.horizontalCenter: parent.horizontalCenter
        font.pointSize: 14
        opacity: 0.7
        text: qsTr("Press Esc to stop reconnecting")
    }
}
