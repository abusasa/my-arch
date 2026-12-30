import QtQuick
import SddmComponents 2.0

Rectangle {
    id: root
    anchors.fill: parent
    color: cfgStr("backgroundColor", "#000000")

    readonly property color textColor: cfgStr("textColor", "#e3e3e3")
    readonly property color errorColor: cfgStr("errorColor", "#ff4444")
    readonly property color borderColor: cfgStr("borderColor", "#3a3a3a")
    readonly property color borderActiveColor: cfgStr("borderActiveColor", "#b0b0b0")
    readonly property string fontFamily: cfgStr("fontFamily", "JetBrainsMono Nerd Font")
    readonly property int baseFontSize: cfgInt("baseFontSize", 14)
    readonly property bool useIpaMask: cfgBool("useIpaMask", true)
    readonly property string simpleMaskChar: cfgStr("simpleMaskChar", "●")
    readonly property bool autoFocusPassword: cfgBool("autoFocusPassword", true)

    property bool showUserSelector: cfgBool("showUserSelector", true)
    property bool showSessionSelector: cfgBool("showSessionSelector", true)
    property bool passwordVisible: false
    property bool isBusy: false
    property string passwordMask: ""

    property int userIndex: userModel && userModel.lastIndex >= 0 ? userModel.lastIndex : 0
    property int sessionIndex: sessionModel && sessionModel.lastIndex >= 0 ? sessionModel.lastIndex : 0

    readonly property int userNameRole: Qt.UserRole + 1
    readonly property int sessionNameRole: Qt.UserRole + 4
    readonly property var ipaChars: [
        "ɐ","ɑ","ɒ","æ","ɓ","β","ɔ","ɕ","ç","ɗ","ɖ","ð","ə","ɘ","ɛ","ɜ",
        "ɟ","ɡ","ɢ","ɦ","ħ","ɥ","ɨ","ɪ","ʝ","ɫ","ɬ","ɭ","ɮ","ɯ","ɲ","ɳ",
        "ŋ","ɵ","ɶ","ɸ","ʂ","ʃ","ʇ","θ","ʉ","ʊ","ʋ","ʌ","ɣ","χ","ʎ","ʐ","ʒ","ʔ"
    ]

    function cfgStr(k, fb) {
        var v = config.stringValue(k)
        return (typeof v === "string" && v.trim().length > 0) ? v.trim() : fb
    }
    function cfgInt(k, fb) {
        var n = Number(config.intValue(k))
        return isFinite(n) && n > 0 ? Math.round(n) : fb
    }
    function cfgBool(k, fb) {
        var v = config.boolValue(k)
        if (typeof v === "boolean") return v
        var s = cfgStr(k, "").toLowerCase()
        if (s === "true") return true
        if (s === "false") return false
        return fb
    }

    function currentUsername() {
        if (!userModel || userModel.count <= 0) return ""
        var i = Math.max(0, Math.min(userIndex, userModel.count - 1))
        return userModel.data(userModel.index(i, 0), userNameRole) || ""
    }
    function currentSessionName() {
        if (!sessionModel || sessionModel.rowCount() <= 0) return ""
        var i = Math.max(0, Math.min(sessionIndex, sessionModel.rowCount() - 1))
        return sessionModel.data(sessionModel.index(i, 0), sessionNameRole) || ""
    }
    function cycleUser(dir) {
        if (!userModel || userModel.count <= 1) return
        userIndex = (userIndex + dir + userModel.count) % userModel.count
    }
    function cycleSession(dir) {
        if (!sessionModel || sessionModel.rowCount() <= 1) return
        var n = sessionModel.rowCount()
        sessionIndex = (sessionIndex + dir + n) % n
    }
    function updateMask() {
        var t = passwordInput.text || ""
        if (passwordVisible) { passwordMask = t; return }
        var out = ""
        for (var i = 0; i < t.length; ++i) {
            out += useIpaMask ? ipaChars[(t.charCodeAt(i) + i * 7) % ipaChars.length] : simpleMaskChar
        }
        passwordMask = out
    }
    function attemptLogin() {
        if (isBusy || !passwordInput.text.length) return
        isBusy = true
        sddm.login(currentUsername(), passwordInput.text, sessionIndex)
    }

    Connections {
        target: sddm
        function onLoginFailed() {
            isBusy = false
            passwordInput.clear()
            passwordVisible = false
            updateMask()
            errorFlash.restart()
            passwordInput.forceActiveFocus()
        }
        function onLoginSucceeded() { isBusy = false }
    }

    Component.onCompleted: {
        updateMask()
        if (autoFocusPassword) passwordInput.forceActiveFocus()
    }

    component FlatSelector: Item {
        id: sel
        property string label: ""
        signal prev()
        signal next()
        width: parent.width
        height: 36

        Text {
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            text: "<"
            color: prevMa.containsMouse ? root.textColor : root.borderActiveColor
            font.family: root.fontFamily
            font.pixelSize: root.baseFontSize + 2
            MouseArea {
                id: prevMa
                anchors.fill: parent
                anchors.margins: -8
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: sel.prev()
            }
        }
        Text {
            anchors.centerIn: parent
            text: sel.label
            color: root.textColor
            font.family: root.fontFamily
            font.pixelSize: root.baseFontSize + 1
            elide: Text.ElideRight
            width: parent.width - 56
            horizontalAlignment: Text.AlignHCenter
        }
        Text {
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            text: ">"
            color: nextMa.containsMouse ? root.textColor : root.borderActiveColor
            font.family: root.fontFamily
            font.pixelSize: root.baseFontSize + 2
            MouseArea {
                id: nextMa
                anchors.fill: parent
                anchors.margins: -8
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: sel.next()
            }
        }
    }

    component PowerBtn: Rectangle {
        id: btn
        property string iconSource: ""
        signal activated()
        width: 40
        height: 40
        radius: 0
        color: ma.pressed ? "#222222" : (ma.containsMouse ? "#121212" : "#000000")
        border.color: ma.containsMouse ? root.borderActiveColor : root.borderColor
        border.width: 1

        Image {
            anchors.centerIn: parent
            source: btn.iconSource
            sourceSize: Qt.size(20, 20)
            fillMode: Image.PreserveAspectFit
            smooth: true
        }
        MouseArea {
            id: ma
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: btn.activated()
        }
    }

    Column {
        width: Math.min(340, parent.width * 0.75)
        anchors.centerIn: parent
        spacing: 20

        FlatSelector {
            visible: root.showUserSelector
            label: root.currentUsername()
            onPrev: root.cycleUser(-1)
            onNext: root.cycleUser(1)
        }

        Rectangle {
            id: passwordBox
            width: parent.width
            height: 48
            radius: 0
            color: "#000000"
            border.color: passwordInput.activeFocus ? root.borderActiveColor : root.borderColor
            border.width: 1

            TextInput {
                id: passwordInput
                anchors.fill: parent
                anchors.leftMargin: 36
                anchors.rightMargin: 36
                color: "transparent"
                echoMode: TextInput.NoEcho
                cursorVisible: false
                selectByMouse: false
                enabled: !root.isBusy
                onTextChanged: root.updateMask()
                onAccepted: root.attemptLogin()
                Keys.onEscapePressed: { clear(); root.updateMask() }
            }

            Text {
                anchors.fill: parent
                anchors.leftMargin: 36
                anchors.rightMargin: 36
                text: root.passwordMask
                color: root.textColor
                font.family: root.fontFamily
                font.pixelSize: root.baseFontSize + 4
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                clip: true
            }

            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.IBeamCursor
                onClicked: passwordInput.forceActiveFocus()
            }

            Rectangle {
                width: 28
                height: 28
                radius: 0
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                color: "transparent"
                Image {
                    anchors.centerIn: parent
                    source: root.passwordVisible ? "assets/hide.svg" : "assets/show.svg"
                    sourceSize: Qt.size(16, 16)
                    smooth: true
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: { root.passwordVisible = !root.passwordVisible; root.updateMask() }
                }
            }

            Rectangle {
                id: errorBorder
                anchors.fill: parent
                radius: 0
                color: "transparent"
                border.color: root.errorColor
                border.width: 2
                opacity: 0
            }

            SequentialAnimation {
                id: errorFlash
                loops: 2
                NumberAnimation { target: errorBorder; property: "opacity"; to: 1; duration: 140 }
                NumberAnimation { target: errorBorder; property: "opacity"; to: 0; duration: 180 }
            }
        }

        FlatSelector {
            visible: root.showSessionSelector
            label: root.currentSessionName()
            onPrev: root.cycleSession(-1)
            onNext: root.cycleSession(1)
        }
    }

    Row {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 24
        spacing: 10

        PowerBtn { visible: sddm.canSuspend; iconSource: "assets/suspend.svg"; onActivated: sddm.suspend() }
        PowerBtn { visible: sddm.canReboot; iconSource: "assets/reboot.svg"; onActivated: sddm.reboot() }
        PowerBtn { visible: sddm.canPowerOff; iconSource: "assets/shutdown.svg"; onActivated: sddm.powerOff() }
    }

    Shortcut { sequence: "F2"; onActivated: showUserSelector = !showUserSelector }
    Shortcut { sequence: "F3"; onActivated: showSessionSelector = !showSessionSelector }
    Shortcut { sequence: "F10"; onActivated: if (sddm.canSuspend) sddm.suspend() }
    Shortcut { sequence: "F11"; onActivated: if (sddm.canPowerOff) sddm.powerOff() }
    Shortcut { sequence: "F12"; onActivated: if (sddm.canReboot) sddm.reboot() }
}
