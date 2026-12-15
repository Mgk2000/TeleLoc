// qmllint disable import-unresolved
import QtQuick
// qmllint disable import-unresolved
import QtQuick.Controls
import QtQuick.Layouts

Popup {
    id: callScreenPopup
    width: parent ? parent.width : 360
    height: parent ? parent.height : 640
    modal: !developer
    focus: true
    closePolicy: Popup.NoAutoClose

    x: 0
    y: 0
    parent: Overlay.overlay

    property int liveMicVolume: 0
    property int liveSpeakerVolume: 0

    property int micLevel: 50
    property int speakerLevel: 50
    property string callerName: ""
    property int callNetType: -1
    property bool isIncoming: true
    property bool callActive: false
    property string stime: ""

    function setSpekVal(val) {
        speakerLevel = val
        volumeSlider.value = volumeSliderLayout.percentToSlider(val)
    }

    function setMicVal(val) {
        micSpinBox.value = val
        micLevel = val
    }

    Connections {
        target: audioEngine

        function onMicVolumeUpdated(volume) {
            callScreenPopup.liveMicVolume = volume
        }

        function onNetVolumeUpdated(volume) {
            callScreenPopup.liveSpeakerVolume = volume
        }

        function onShowMicLevel(level) {
            micLevel = level
            micSpinBox.value = level
        }

        function onShowSpeakerLevel(level) {
            speakerLevel = level
            volumeSlider.value = volumeSliderLayout.percentToSlider(level)
        }

        function onUpdateSpeakerTimer(s) {
            stime = s
        }

        function onShowLevels(m, s) {
            callScreenPopup.speakerLevel = s
            callScreenPopup.micLevel = m
            micSpinBox.value = m
            volumeSlider.value = volumeSliderLayout.percentToSlider(s)
        }
    }

    Connections {
        target: netEngine
        function onShowTcpErr(err) {
            stime = err
        }
        function onCallAccepted() {
            callScreenPopup.callActive = true
        }
    }

    background: Rectangle {
        color: "#291444"
        anchors.fill: parent
    }

    Rectangle {
        id: speakertimer
        color: "#291444"
        anchors.top: parent.top
        anchors.topMargin: developer ? parent.height * 0.44 : parent.height * 0.14
        anchors.horizontalCenter: parent.horizontalCenter
        height: 40
        width: 180

        Text {
            text: stime
            font.pixelSize: 16
            font.bold: true
            color: "#e091c9"
            anchors.centerIn: parent
        }
    }
    contentItem: Item {
        anchors.fill: parent

        // --- ВЕРХНЯЯ ЧАСТЬ: Иконка телефона ---
        Rectangle {
            id: iconContainer
            width: 120
            height: 120
            radius: 60
            color: callingColor
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.top: parent.top
            anchors.topMargin: developer ? parent.height * 0.50 : parent.height * 0.20

            Text {
                text: "📞"
                font.pixelSize: 50
                anchors.centerIn: parent

                SequentialAnimation on scale {
                    running: callScreenPopup.isIncoming && !callScreenPopup.callActive && callScreenPopup.visible
                    loops: Animation.Infinite
                    PropertyAnimation { to: 1.1; duration: 600; easing.type: Easing.InOutQuad }
                    PropertyAnimation { to: 1.0; duration: 600; easing.type: Easing.InOutQuad }
                }
            }
        }

        // --- СЛЕВА ОТ ИКОНКИ: Регулятор микрофона + VU-Meter (только для разработчиков) ---
        Row {
            id: micController
            visible: developer
            spacing: 10
            anchors.right: iconContainer.left
            anchors.rightMargin: 18
            anchors.verticalCenter: iconContainer.verticalCenter

            Rectangle {
                width: 6
                height: 76
                color: "#252525"
                radius: 3
                anchors.verticalCenter: parent.verticalCenter

                Rectangle {
                    width: parent.width
                    height: parent.height * (callScreenPopup.liveMicVolume / 100.0)
                    color: callScreenPopup.liveMicVolume > 85 ? "#ef5350" : "#0fa958"
                    radius: parent.radius
                    anchors.bottom: parent.bottom

                    Behavior on height {
                        NumberAnimation { duration: 100; easing.type: Easing.OutQuad }
                    }
                }
            }

            Column {
                spacing: 5
                Text {
                    text: "🎙 " + callScreenPopup.micLevel + "%"
                    color: "#aaaaaa"
                    font.pixelSize: 12
                    font.weight: Font.Medium
                    anchors.horizontalCenter: parent.horizontalCenter
                }
                GreenSpinBox {
                    id: micSpinBox
                    from: 0; to: 560; value: callScreenPopup.micLevel
                    editable: true; stepSize: 5

                    onValueModified: {
                        micLevel = value
                        audioEngine.setMicLevel(value, true, true)
                    }
                }
            }
        }
        // --- СПРАВА ОТ ИКОНКИ: Вертикальный слайдер громкости (0..500%) + VU-Meter ---
        Row {
            id: volumeSliderLayout
            spacing: 12
            anchors.left: iconContainer.right
            anchors.leftMargin: 22
            anchors.verticalCenter: iconContainer.verticalCenter

            function sliderToPercent(pos) {
                if (pos <= 50) {
                    return Math.round((pos / 50.0) * 100 / 5) * 5
                } else {
                    return 100 + Math.round(((pos - 50) / 50.0) * 400 / 10) * 10
                }
            }

            function percentToSlider(pct) {
                var clamped = Math.max(0, Math.min(500, pct))
                if (clamped <= 100) {
                    return (clamped / 100.0) * 50.0
                } else {
                    return 50.0 + ((clamped - 100.0) / 400.0) * 50.0
                }
            }

            Timer {
                id: remoteMicTimer
                interval: 150
                repeat: false
                property int pendingLevel: 0
                onTriggered: {
                    if (netEngine.isCallSpeaking()) {
                        netEngine.setRemoteMicLevel(pendingLevel)
                    }
                }
            }

            Column {
                spacing: 6
                anchors.verticalCenter: parent.verticalCenter

                // Верхняя иконка: орущий динамик (клик -> 100% / 300%)
                Text {
                    text: "🔊"
                    font.pixelSize: 20
                    color: callScreenPopup.speakerLevel > 0 ? volumeSlider.activeZoneColor : "#888888"
                    anchors.horizontalCenter: parent.horizontalCenter

                    MouseArea {
                        anchors.fill: parent
                        anchors.margins: -6
                        onClicked: {
                            var nextVal = callScreenPopup.speakerLevel < 100 ? 100 : 300
                            volumeSlider.value = volumeSliderLayout.percentToSlider(nextVal)
                            volumeSlider.moved()
                            volumeSlider.pressedChanged()
                        }
                    }
                }

                // Вертикальный слайдер громкости
                Slider {
                    id: volumeSlider
                    orientation: Qt.Vertical
                    width: 36
                    height: 150
                    from: 0
                    to: 100
                    stepSize: 1
                    value: volumeSliderLayout.percentToSlider(callScreenPopup.speakerLevel)
                    anchors.horizontalCenter: parent.horizontalCenter

                    readonly property color activeZoneColor: callScreenPopup.speakerLevel > 250 ? "#ef5350" :
                                                             (callScreenPopup.speakerLevel > 100 ? "#ffa726" : "#2f8ccb")

                    background: Rectangle {
                        x: volumeSlider.leftPadding + volumeSlider.availableWidth / 2 - width / 2
                        y: volumeSlider.topPadding
                        width: 6
                        height: volumeSlider.availableHeight
                        radius: 3
                        color: "#252525"
                        border.color: "#333333"
                        border.width: 1

                        // Активная заливка снизу вверх
                        Rectangle {
                            width: parent.width
                            height: (1.0 - volumeSlider.visualPosition) * parent.height
                            anchors.bottom: parent.bottom
                            radius: 3
                            color: volumeSlider.activeZoneColor
                        }

                        // Горизонтальная засечка на отметке 100% (середина)
                        Rectangle {
                            x: -3
                            y: parent.height * 0.5 - 1
                            width: 12
                            height: 2
                            radius: 1
                            color: "#777777"
                        }
                    }

                    handle: Rectangle {
                        x: volumeSlider.leftPadding + volumeSlider.availableWidth / 2 - width / 2
                        y: volumeSlider.topPadding + volumeSlider.visualPosition * (volumeSlider.availableHeight - height)
                        width: 24
                        height: 24
                        radius: 12
                        color: volumeSlider.pressed ? "#ffffff" : "#e0e0e0"
                        border.color: volumeSlider.activeZoneColor
                        border.width: 2.5

                        // Всплывающий бейдж слева от бегунка при перетаскивании
                        Rectangle {
                            visible: volumeSlider.pressed
                            width: badgeText.implicitWidth + 14
                            height: 24
                            radius: 12
                            color: "#1e1e1e"
                            border.color: volumeSlider.activeZoneColor
                            border.width: 1
                            anchors.right: parent.left
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter

                            Text {
                                id: badgeText
                                text: callScreenPopup.speakerLevel + "%"
                                color: "#ffffff"
                                font.pixelSize: 12
                                font.bold: true
                                anchors.centerIn: parent
                            }
                        }
                    }

                    onMoved: {
                        var realPercent = volumeSliderLayout.sliderToPercent(value)
                        callScreenPopup.speakerLevel = realPercent
                        audioEngine.setSpeakerLevel(realPercent, true, true)

                        remoteMicTimer.pendingLevel = realPercent
                        if (!remoteMicTimer.running) {
                            remoteMicTimer.start()
                        }
                    }

                    onPressedChanged: {
                        if (!pressed && netEngine.isCallSpeaking()) {
                            remoteMicTimer.stop()
                            netEngine.setRemoteMicLevel(callScreenPopup.speakerLevel)
                        }
                    }
                }

                // Нижняя иконка: перечеркнутый динамик (клик -> 0%)
                Text {
                    text: "🔇"
                    font.pixelSize: 20
                    color: callScreenPopup.speakerLevel === 0 ? "#ef5350" : "#888888"
                    anchors.horizontalCenter: parent.horizontalCenter

                    MouseArea {
                        anchors.fill: parent
                        anchors.margins: -6
                        onClicked: {
                            volumeSlider.value = 0
                            volumeSlider.moved()
                            volumeSlider.pressedChanged()
                        }
                    }
                }
            }

            // Вертикальный VU-Meter динамика справа от слайдера
            Rectangle {
                width: 6
                height: 150
                color: "#252525"
                radius: 3
                anchors.verticalCenter: parent.verticalCenter

                Rectangle {
                    width: parent.width
                    height: parent.height * (callScreenPopup.liveSpeakerVolume / 100.0)
                    color: callScreenPopup.liveSpeakerVolume > 85 ? "#ef5350" : "#2f8ccb"
                    radius: parent.radius
                    anchors.bottom: parent.bottom

                    Behavior on height {
                        NumberAnimation { duration: 100; easing.type: Easing.OutQuad }
                    }
                }
            }
        }
        // --- СРЕДНЯЯ ЧАСТЬ: Имя абонента и статус ---
        Column {
            id: infoColumn
            anchors.top: iconContainer.bottom
            anchors.topMargin: 28
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 8
            width: parent.width * 0.85

            Text {
                text: callScreenPopup.callerName
                color: "#ffffff"
                font.pixelSize: 28
                font.weight: Font.Bold
                horizontalAlignment: Text.AlignHCenter
                anchors.horizontalCenter: parent.horizontalCenter
                elide: Text.ElideRight
            }

            Text {
                text: callScreenPopup.callActive ? "Идёт разговор" :
                      (callScreenPopup.isIncoming ? "Входящий вызов..." : "Исходящий вызов...")
                color: callScreenPopup.callActive ? "#4caf50" :
                       (callScreenPopup.isIncoming ? "#2f8ccb" : "#0fa958")
                font.pixelSize: 16
                font.weight: Font.Medium
                horizontalAlignment: Text.AlignHCenter
                anchors.horizontalCenter: parent.horizontalCenter
            }
        }

        // --- НИЖНЯЯ ЧАСТЬ: ЯРКИЙ 2-STATE СЛАЙДЕР ЗВОНКА ---
        Item {
            id: sliderContainer
            width: Math.min(parent.width * 0.58, 340)
            height: 78
            anchors.bottom: parent.bottom
            anchors.bottomMargin: parent.height * 0.08
            anchors.horizontalCenter: parent.horizontalCenter

            // Два состояния слайдера:
            // 1. Входящий вызов (до ответа): зелёно-красный двухполюсный трек (вправо -> Принять, влево -> Отклонить)
            // 2. Исходящий вызов / Разговор: ярко-красный трек (влево -> Сбросить)
            readonly property bool isAnsweringMode: callScreenPopup.isIncoming && !callScreenPopup.callActive

            Rectangle {
                anchors.fill: parent
                radius: height / 2
                border.width: 2
                border.color: sliderContainer.isAnsweringMode ? "#2e7d32" : "#d32f2f"

                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop {
                        position: 0.0
                        color: sliderContainer.isAnsweringMode ? "#8e1c6c" : "#b71c9c"
                    }
                    GradientStop {
                        position: 0.5
                        color: sliderContainer.isAnsweringMode ? "#1b3b24" : "#8e1c1c"
                    }
                    GradientStop {
                        position: 1.0
                        color: sliderContainer.isAnsweringMode ? "#1b5e20" : "#5c1010"
                    }
                }

                // Левая подпись (Отклонить / Отбой)
                Text {
                    text: sliderContainer.isAnsweringMode ? "◀ Отклонить" : "◀ Завершить"
                    color: "#ffcdd2"
                    font.pixelSize: 15
                    font.bold: true
                    anchors.left: parent.left
                    anchors.leftMargin: 22
                    anchors.verticalCenter: parent.verticalCenter
                }

                // Правая подпись (Принять — только для входящего вызова до ответа)
                Text {
                    visible: sliderContainer.isAnsweringMode
                    text: "Принять ▶"
                    color: "#c8e6c9"
                    font.pixelSize: 15
                    font.bold: true
                    anchors.right: parent.right
                    anchors.rightMargin: 22
                    anchors.verticalCenter: parent.verticalCenter
                }
            }

            // Крупный цветной бегунок
            Rectangle {
                id: handle
                width: 70
                height: 70
                radius: 35
                anchors.verticalCenter: parent.verticalCenter

                readonly property real restX: sliderContainer.isAnsweringMode
                    ? (sliderContainer.width - width) / 2
                    : (sliderContainer.width - width - 4)

                x: restX

                color: handle.x < ((sliderContainer.width - width) * 0.35) ? "#e53935" :
                       (sliderContainer.isAnsweringMode && handle.x > ((sliderContainer.width - width) * 0.65) ? "#2e7d32" :
                       (sliderContainer.isAnsweringMode ? "#0fa958" : "#d32f2f"))
                border.color: "#ffffff"
                border.width: 2

                /*Text {
                    text: sliderContainer.isAnsweringMode ? "📞" : "✕"
                    font.pixelSize: 26
                    font.bold: true
                    color: "#ffffff"
                    anchors.centerIn: parent
                }*/

                MouseArea {
                    id: dragArea
                    anchors.fill: parent
                    drag.target: handle
                    drag.axis: Drag.XAxis
                    drag.minimumX: 4
                    drag.maximumX: sliderContainer.width - handle.width - 4

                    onReleased: {
                        var leftThreshold = sliderContainer.width * 0.18
                        var rightThreshold = sliderContainer.width - handle.width - sliderContainer.width * 0.18

                        if (sliderContainer.isAnsweringMode && handle.x >= rightThreshold) {
                            // Сдвиг вправо -> Принять входящий вызов
                            handle.x = sliderContainer.width - handle.width - 4
                            callScreenPopup.callActive = true
                            window.activeConferencePeers = callScreenPopup.callerName
                            window.activeCallNetType = callScreenPopup.callNetType
                            netEngine.acceptAudioCall(callScreenPopup.callerName, callScreenPopup.callNetType)
                        } else if (handle.x <= leftThreshold) {
                            // Сдвиг влево -> Отклонить или завершить звонок
                            handle.x = 4
                            netEngine.stopAudioCall()
                            netEngine.masterStopRecording()
                            callScreenPopup.close()
                        } else {
                            returnToRestAnim.to = handle.restX
                            returnToRestAnim.start()
                        }
                    }
                }

                NumberAnimation on x {
                    id: returnToRestAnim
                    duration: 200
                    easing.type: Easing.OutQuad
                    running: false
                }
            }
        }
    }
    // --- ФУТЕР РАЗРАБОТЧИКА ---
    RowLayout {
        id: developerFooter
        y: parent.height - 60
        x: 10
        visible: developer

        CheckBox {
            id: remoteCheckbox
            checked: false
            text: "R"
            Layout.preferredWidth: 60
            Layout.preferredHeight: 60
            Layout.alignment: Qt.AlignVCenter

            contentItem: Text {
                text: remoteCheckbox.text
                font.pixelSize: 30
                font.weight: Font.Medium
                color: remoteCheckbox.checked ? "#2f8ccb" : "#aaaaaa"
                leftPadding: remoteCheckbox.indicator.width + remoteCheckbox.spacing
                verticalAlignment: Text.AlignVCenter
            }

            indicator: Rectangle {
                implicitWidth: 20
                implicitHeight: 20
                x: remoteCheckbox.leftPadding
                y: parent.height / 2 - height / 2
                radius: 5
                color: remoteCheckbox.checked ? "#2f8ccb" : "transparent"
                border.color: remoteCheckbox.checked ? "#2f8ccb" : "#555555"
                border.width: 1.5

                Rectangle {
                    width: 10; height: 5
                    border.color: "white"; border.width: 1.5; color: "transparent"
                    visible: remoteCheckbox.checked
                    rotation: -45
                    anchors.centerIn: parent
                    anchors.verticalCenterOffset: -1
                }
            }

            onCheckedChanged: {
                netEngine.setRemoteControl(checked)
            }
        }

        Button {
            id: btnRecord1
            Layout.preferredWidth: 60
            Layout.preferredHeight: 60
            checkable: true
            checked: false
            visible: developer

            onCheckedChanged: {
                if (checked) netEngine.masterStartRecording()
                else netEngine.masterStopRecording()
            }

            background: Rectangle {
                color: btnRecord1.checked ? "#331111" : "#252525"
                border.color: btnRecord1.checked ? "#ef5350" : "#444444"
                border.width: 1
                radius: 8
            }

            contentItem: Item {
                anchors.fill: parent
                Rectangle {
                    anchors.centerIn: parent
                    width: btnRecord1.checked ? 12 : 10
                    height: btnRecord1.checked ? 12 : 10
                    radius: btnRecord1.checked ? 2 : 5
                    color: "#ef5350"
                }
            }
        }

        Button {
            id: noisesuppreessbutton
            Layout.preferredWidth: 60
            Layout.preferredHeight: 60
            checkable: true
            checked: false

            background: Rectangle {
                color: noisesuppreessbutton.checked ? "#770000" : "#cccccc"
                border.color: noisesuppreessbutton.checked ? "#bb0000" : "#224466"
                border.width: 6
                radius: 8
            }

            contentItem: Item {
                anchors.fill: parent
                Text {
                    text: "N"
                    font.pixelSize: 40
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }

            onCheckedChanged: {
                audioEngine.setFilter1(checked)
            }
        }

        Button {
            id: preventwhistlebutton
            Layout.preferredWidth: 60
            Layout.preferredHeight: 60
            checkable: true
            checked: true

            background: Rectangle {
                color: preventwhistlebutton.checked ? "#770000" : "#cccccc"
                border.color: preventwhistlebutton.checked ? "#bb0000" : "#224466"
                border.width: 6
                radius: 8
            }

            contentItem: Item {
                anchors.fill: parent
                Text {
                    text: "PW"
                    font.pixelSize: 28
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }

            onCheckedChanged: {
                audioEngine.setPreventWhistle(checked)
            }
        }
    }

    onOpened: {
        callScreenPopup.callActive = false
        handle.x = handle.restX
        micSpinBox.value = callScreenPopup.micLevel
        volumeSlider.value = volumeSliderLayout.percentToSlider(callScreenPopup.speakerLevel)
        remoteCheckbox.checked = false
        stime = ""

        // Если это исходящий вызов (нажали на кнопку сети на экране абонента) — запускаем звонок сразу
        if (!callScreenPopup.isIncoming && !netEngine.isCallSpeaking()) {
            netEngine.startAudioCall(callScreenPopup.callerName, callScreenPopup.callNetType)
        }
    }

    onClosed: {
        callScreenPopup.callActive = false
        remoteCheckbox.checked = false
        btnRecord1.checked = false
        netEngine.stopAudioCall()
    }
}
