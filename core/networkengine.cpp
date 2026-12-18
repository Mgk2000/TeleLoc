#include "networkengine.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QFile>
#include <QTimer>
#include <QDebug>
#include <QThread>
#include <QQuickWindow>
#include <QNetworkInterface>

bool developer = false;
bool isTablet = false;
bool remoteControl = false;
NetworkEngine *netEngine = nullptr;
QJsonObject jsonConfig;

NetworkEngine::NetworkEngine(QGuiApplication *_app, QObject *parent)
    : QObject(parent), app(_app), tcpClientSocket(nullptr)
{
    netEngine = this;
    startIdleTime = QDateTime::currentDateTime().toSecsSinceEpoch();

    tcpServer = new QTcpServer(this);
    connect(tcpServer, &QTcpServer::newConnection, this, &NetworkEngine::onNewConnection);
    tcpServer->listen(QHostAddress::Any, 28000);

    p2pUdpSocket = new QUdpSocket(this);
/*    if (p2pUdpSocket->bind(QHostAddress::AnyIPv4, P2P_UDP_PORT,
                           QAbstractSocket::ShareAddress | QAbstractSocket::ReuseAddressHint)) {*/
    if ( p2pUdpSocket->bind(P2P_UDP_PORT, QUdpSocket::ShareAddress)) {

        qDebug() << "@@@udp p2pUdpSocket bound";
        connect(p2pUdpSocket, &QUdpSocket::readyRead, this, &NetworkEngine::onReadyP2pUdpRead);
    } else
        qWarning() << "@@@udp p2pUdpSocket NOT bound";
    ctrlUdpSocket = new QUdpSocket(this);
    if (ctrlUdpSocket->bind(QHostAddress::AnyIPv4, CTRL_UDP_PORT,
                            QAbstractSocket::ShareAddress | QAbstractSocket::ReuseAddressHint)) {
        connect(ctrlUdpSocket, &QUdpSocket::readyRead, this, &NetworkEngine::onReadyCtrlUdpRead);
    }

    audioEngine = new AudioEngine(this);
    getConfig(true);

    usersModel = new UsersModel(this);
    usersModel->setUsers(m_users);

    initPlatformNetwork();

    QTimer *updateUsersTimer = new QTimer(this);
    connect(updateUsersTimer, &QTimer::timeout, this, &NetworkEngine::updateUsersList);
    updateUsersTimer->start(10000);

    timer20.setInterval(20000);
    connect(&timer20, &QTimer::timeout, this, [this]() {
        onPlatformTimerTick();
        QDateTime t = QDateTime::currentDateTime();
        qint64 tt = t.toSecsSinceEpoch();
        bool old = tt - lastPingTime > 15;
        emit serviceAlive(!old);
        readJsonConfig();
        tt = jsonConfig["local_tcp_ping"].toInt();
        t.setSecsSinceEpoch(tt);
        emit showLocalTcpPing(t.toString("hh:mm:ss"));
        sendPings();
    });
    timer20.start();

    discoveryPing();

    connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive) {
            onPlatformAppActive();
            for (QWindow *window : app->allWindows()) {
                if (auto *quickWin = qobject_cast<QQuickWindow *>(window)) {
                    quickWin->update();
                }
            }
            getConfig(true);
        }
    });
}

NetworkEngine::~NetworkEngine()
{
    if (callInfo.state == CallInfo::speaking) {
        audioEngine->stop();
    }
}

void NetworkEngine::getConfig(bool readAll)
{
    qint64 currMsec = QDateTime::currentMSecsSinceEpoch();
    qint64 dt = currMsec - lastReadConfigTime;
    lastReadConfigTime = currMsec;
    if (dt >= 0 && dt <= 5000) return;

    developer = jsonConfig["developer"].toBool();

    QJsonArray peersArray = jsonConfig["peers"].toArray();
    if (!peersArray.isEmpty()) {
        m_users.clear();
        for (int i = 0; i < peersArray.size(); ++i) {
            QJsonObject peerObj = peersArray.at(i).toObject();
            UserInfo u;
            u.name = peerObj["name"].toString();
            u.lastPing = peerObj["lastPing"].toInteger();
            u.android = peerObj["android"].toBool(true);
            QJsonArray ipArr = peerObj["ip"].toArray();
            for (int j = 0; j < 3; j++) {
                u.ip[j] = ipArr[j].toString();
            }
            m_users.append(u);
        }
    } else {
        UserInfo u;
        u.name = "Newuser";
        u.android = defaultIsAndroidUser();
        m_users.append(u);

        QJsonArray arr = {"", "", ""};
        QJsonObject obj0;
        obj0["name"] = u.name;
        obj0["ip"] = arr;
        obj0["android"] = u.android;
        peersArray.append(obj0);
        jsonConfig["peers"] = peersArray;
    }

    if (!readAll) return;

    if (jsonConfig.contains("lastCall")) {
        QJsonObject callObj = jsonConfig["lastCall"].toObject();
        qint64 msec = callObj["time"].toInteger();
        qint64 diffSec = (QDateTime::currentMSecsSinceEpoch() - msec) / 1000;
        if (diffSec >= 0 && diffSec < 30) {
            pendingCall = true;
            callInfo.name = callObj["name"].toString();
            callInfo.netType = callObj["netType"].toInt();
            QString sip = callObj["ip"].toString();
            if (sip.isEmpty()) {
                for (int i = 1; i < m_users.count(); i++) {
                    if (m_users[i].name == callInfo.name) {
                        sip = m_users[i].ip[callInfo.netType];
                    }
                }
            }
            callInfo.ip = sip;
            QTimer::singleShot(1000, this, []() {
                if (netEngine) netEngine->incomingCall();
            });
        }
    }

    jsonConfig.remove("lastCall");
    saveConfig();
    emit peerListChanged();
}

void NetworkEngine::sendDataByTcp(QByteArray data, const QString &targetIp, int port,
                                  bool audioCall, bool warn)
{
     QTimer::singleShot(100, this, [this, data, port, targetIp, audioCall, warn]() {
        QTcpSocket *socket = new QTcpSocket();
        bindSocketToWiFi(socket, callInfo.netType);

        connect(socket, &QTcpSocket::disconnected, socket, &QTcpSocket::deleteLater);
        connect(socket, &QTcpSocket::errorOccurred, socket, [socket](QAbstractSocket::SocketError) {
            qCritical() << "Ошибка сокета:" << socket->errorString();
        });

        socket->connectToHost(targetIp, port);
        if (warn) {
            qWarning() << "@@@tcp SendDataTCP to" << targetIp << "port=" << port;
            qWarning() << "@@@tcp " << QString(data);
        }

        if (socket->waitForConnected(3000)) {
            socket->write(data);
            socket->flush();
            socket->disconnectFromHost();
        } else {
            QString s = socket->errorString();
            qCritical() << "@@@call Ошибка вызова по TCP:" << s << "call=" << audioCall;
            qCritical() << "@@@call" << QString(data);
            if (developer) emit showTcpErr(s);
            if (audioCall && callInfo.attempts >= maxCallAttempts) {
                if (!developer) emit showTcpErr("Абонент недоступен");
                playBusy();
            }
            socket->deleteLater();
        }
    });
}
void NetworkEngine::sendDataByUdp(const QByteArray &data, const QString &targetIp)
{
    const quint16 udpPort = 28001;
    QUdpSocket socket;
    if (callInfo.netType == 2 && !m_users.isEmpty() && !m_users[0].ip[2].isEmpty()) {
        socket.bind(QHostAddress(m_users[0].ip[2]), 0);
    }

    for (int i = 0; i < 3; ++i) {
        if (callInfo.state == CallInfo::idle) return;
        socket.writeDatagram(data, QHostAddress(targetIp), udpPort);
        if (i < 2) QThread::msleep(150);
    }
}
void NetworkEngine::onReadyCtrlUdpRead()
{
    if (!ctrlUdpSocket) return;
    while (ctrlUdpSocket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(static_cast<int>(ctrlUdpSocket->pendingDatagramSize()));
        QHostAddress senderHost;
        ctrlUdpSocket->readDatagram(datagram.data(), datagram.size(), &senderHost);

        QString ip = senderHost.toString().toLower();
        if (ip.startsWith("::ffff:")) ip.remove("::ffff:");
        parseIncomingSyncData(datagram, ip);
    }
}

void NetworkEngine::sendCtrlUdp(const QJsonObject &obj, const QString &targetIp, int repeat)
{
    if (!ctrlUdpSocket) return;
    QString ip = targetIp.isEmpty() ? callInfo.ip : targetIp;
    if (ip.startsWith("::ffff:")) ip.remove("::ffff:");
    if (ip.isEmpty()) return;

    QJsonObject packetObj = obj;
    packetObj["msgId"] = static_cast<qint64>(++m_ctrlMsgSeq);
    QByteArray data = QJsonDocument(packetObj).toJson(QJsonDocument::Compact);
    QHostAddress addr(ip);
    if (ip.startsWith("192.168.49.") && p2pUdpSocket) {
        for (int i = 0; i < repeat; ++i) {
            p2pUdpSocket->writeDatagram(data, addr, P2P_UDP_PORT);
            //qWarning() << "@@@udp sendCtrlUdp" << addr << P2P_UDP_PORT << data;
        }
        return;
    }

    for (int i = 0; i < repeat; ++i) {
        ctrlUdpSocket->writeDatagram(data, addr, CTRL_UDP_PORT);
    }
}

void NetworkEngine::setRemoteMicLevel(int level)
{
    QJsonObject obj;
    obj["type"] = "mic_level";
    obj["level"] = level;
    sendCtrlUdp(obj, QString(), 1);
}

void NetworkEngine::setRemoteSpeakerLevel(int level)
{
    QJsonObject obj;
    obj["type"] = "speaker_level";
    obj["level"] = level;
    sendCtrlUdp(obj, QString(), 1);
}

void NetworkEngine::synchronizeConfig()
{
    QString s("{\"type\":\"synchronize_config\"}");
    sendDataByTcp(s.toLocal8Bit(), "127.0.0.1", 28501, false, false);
}

void NetworkEngine::checkConnection()
{
    QJsonObject obj;
    obj["type"] = "check_connection";
    sendDataByTcp(QJsonDocument(obj).toJson(QJsonDocument::Compact), callInfo.ip, 28000, true, true);
}

void NetworkEngine::sendCallByTcp(const QString &targetIp, int netType, int port)
{
    if (m_users.isEmpty()) return;
    QByteArray data = getCallData(netType, port, true);
    if (netType == 2) port = 45454;
    sendDataByTcp(data, targetIp, port, true, true);
}

QString NetworkEngine::getIpByName(const QString &name, int netType, int *port)
{
    for (int i = 0; i < m_users.count(); i++) {
        if (m_users[i].name == name) {
            if (port && netType == 0) {
                *port = m_users[i].isSleeping() ? 28000 : 28501;
            }
            return m_users[i].ip[netType];
        }
    }
    return "";
}

void NetworkEngine::handleVoipWakeup(const QString &callerName)
{
    globalSpeakerLevel = getSpeakerVolumePercentage(false);
    setSpeakerVolumePercentage(false, 100, true);
    emit messageReceived("СИСТЕМА", "Приложение разбужено! Вызов от: " + callerName);
    playRing();
    emit incomingCall(callerName, 0);
}

bool NetworkEngine::isNetTypeAvailable(int netType)
{
    if (m_users.isEmpty()) return false;
    return !m_users.at(0).ip[netType].isEmpty();
}

QStringList NetworkEngine::getUsers(int netType)
{
    QStringList list;
    if (m_users.isEmpty()) return list;

    if (netType == -1) {
        int peersCount = 0;
        for (int i = 1; i < m_users.size(); ++i) {
            if (m_users[i].isAlive() &&
                (!m_users[i].ip[0].isEmpty() || !m_users[i].ip[1].isEmpty() || !m_users[i].ip[2].isEmpty())) {
                list.append(m_users[i].name);
                peersCount++;
            }
        }
        if (peersCount > 1) list.append("Все");
        return list;
    }

    if (m_users[0].ip[netType].isEmpty()) return list;
    for (int i = 1; i < m_users.size(); ++i) {
        if (m_users[i].isAlive() && !m_users[i].ip[netType].isEmpty()) {
            list.append(m_users[i].name);
        }
    }
    return list;
}

void NetworkEngine::parseIncomingSyncData(const QByteArray &data, const QString &senderIpStr)
{
    QJsonDocument doc = QJsonDocument::fromJson(data);
    if (doc.isNull()) return;

    QJsonObject obj = doc.object();
    QString type = obj["type"].toString();
    QString name = obj["name"].toString();
    if (!m_users.isEmpty() && name == m_users[0].name) return;

    // Отсекаем дубли при 3-кратной отправке по UDP 28003
    if (obj.contains("msgId")) {
        quint32 msgId = static_cast<quint32>(obj["msgId"].toInteger());
        QString senderKey = name.isEmpty() ? senderIpStr : name;
        if (msgId != 0 && senderKey == m_lastCtrlSender && msgId == m_lastCtrlMsgId) {
            return;
        }
        m_lastCtrlSender = senderKey;
        m_lastCtrlMsgId = msgId;
    }

    if (type == "incoming_call") {
        if (callInfo.busy()) {
            if (name != callInfo.name) rejectBusy(name, obj["netType"].toInt(obj["net_type"].toInt()));
            return;
        }
        // Читаем "netType" (с поддержкой старого "net_type" на всякий случай)
        callInfo.netType = obj.contains("netType") ? obj["netType"].toInt() : obj["net_type"].toInt();

        // Берём актуальный IP звонящего прямо из пакета вызова, а если его нет — из таблицы пиров
        callInfo.ip = obj["ip"].toString();
        if (callInfo.ip.isEmpty()) {
            callInfo.ip = getIpByName(name, callInfo.netType);
        }
        if (callInfo.ip.startsWith("::ffff:")) callInfo.ip.remove("::ffff:");

        callInfo.name = name;
        callInfo.micLevel = obj["mic_level"].toInt(50);
        callInfo.speakerLevel = obj["speaker_level"].toInt(50);
        audioEngine->setWriteToFile(obj.contains("write"));
        incomingCall();
    } else if (type == "accept_call") {
        if (callInfo.state == CallInfo::speaking) return;
        playStop();
        setCallingState(CallInfo::speaking);
        callInfo.useOpus = !m_users.isEmpty() && m_users[0].android && isUserAndroid(name);
        QString localBindIp = (callInfo.netType == 2 && !m_users.isEmpty()) ? m_users[0].ip[2] : QString();
        audioEngine->startRecording(callInfo.ip, localBindIp);
        emit callAccepted();
        audioEngine->setRemoteMicLevel(obj["mic_level"].toInt());
        audioEngine->setRemoteSpeakerLevel(obj["speaker_level"].toInt());
    } else if (type == "line_busy" || type == "reject_call") {
        stopAndroidResSound();
        playBusy();
        setCallingState(CallInfo::idle);
        if (type == "reject_call") emit callStopped();
    } else if (type == "stop_call") {
        if (callInfo.state == CallInfo::idle) return;
        if (name != callInfo.name && !name.isEmpty() && !callInfo.name.isEmpty()) return;
        stopAndroidResSound();
        audioEngine->stop();
        setCallingState(CallInfo::idle);
        emit callStopped();
    } else if (type == "message") {
        emit messageReceived(name, obj["text"].toString());
    } else if (type == "discovery") {
        onPlatformDiscovery(name, obj);
        emit peerListChanged();
    } else if (type == "start_audio_recording") {
        audioEngine->setWriteToFile(true);
    } else if (type == "stop_audio_recording") {
        audioEngine->stopWriteToFile();
    } else if (type == "mic_level") {
        audioEngine->setMicLevel(obj["level"].toInt(), true, false);
    } else if (type == "speaker_level") {
        audioEngine->setSpeakerLevel(obj["level"].toInt(), true, false);
    } else if (type == "stop_service") {
        stopService();
    } else if (type == "request_levels") {
        audioEngine->sendLevels();
    } else if (type == "send_levels") {
        audioEngine->updateRemoteLevels(obj["mic_level"].toInt(), obj["speaker_level"].toInt());
    } else if (type == "ping_abonent") {
        lastUdpReceive = QDateTime::currentMSecsSinceEpoch();
        //qDebug() << "@@@ ping_abonent";
    } else if (type == "p2p_discovery") {
        // Выполняется на МАСТЕРЕ (192.168.49.1): регистрируем/обновляем клиента
        QString clientIp2 = obj["ip2"].toString();
        if (clientIp2.isEmpty()) clientIp2 = senderIpStr;
        bool isAndr = obj["android"].toBool(true);

        bool found = false;
        for (int i = 1; i < m_users.size(); ++i) {
            if (m_users[i].name == name) {
                m_users[i].ip[2] = clientIp2;
                m_users[i].lastPing = QDateTime::currentMSecsSinceEpoch();
                m_users[i].android = isAndr;
                found = true;
                break;
            }
        }
        if (!found && !name.isEmpty()) {
            UserInfo u;
            u.name = name;
            u.ip[2] = clientIp2;
            u.lastPing = QDateTime::currentMSecsSinceEpoch();
            u.android = isAndr;
            m_users.append(u);
        }
        savePeersToConfig();
        usersModel->setUsers(m_users);
        emit peerListChanged();

        // Сразу же отдаём клиенту актуальный список участников P2P-группы
        tickWifiDirectP2p();

    } else if (type == "p2p_peers_sync") {
        // Выполняется на КЛИЕНТЕ (192.168.49.x): обновляем копию таблицы от Мастера
        QJsonArray arr = obj["peers"].toArray();
        qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (int k = 0; k < arr.size(); ++k) {
            QJsonObject p = arr.at(k).toObject();
            QString pName = p["name"].toString();
            QString pIp2 = p["ip2"].toString();
            if (pName.isEmpty() || pName == m_users[0].name) continue;

            bool found = false;
            for (int i = 1; i < m_users.size(); ++i) {
                if (m_users[i].name == pName) {
                    m_users[i].ip[2] = pIp2;
                    m_users[i].lastPing = now;
                    m_users[i].android = p["android"].toBool(true);
                    found = true;
                    break;
                }
            }
            if (!found) {
                UserInfo u;
                u.name = pName;
                u.ip[2] = pIp2;
                u.lastPing = now;
                u.android = p["android"].toBool(true);
                m_users.append(u);
            }
        }
        savePeersToConfig();
        usersModel->setUsers(m_users);
        emit peerListChanged();
    }


}
void NetworkEngine::startAudioCall(const QString &name, int netType)
{
    audioEngine->initConfigLevels();
    callInfo.attempts = 0;
    setCallingState(CallInfo::outCalling);

    int port = 28501;
    QString targetIp = getIpByName(name, netType, &port);
    if (targetIp.isEmpty()) {
        emit messageReceived("СИСТЕМА", "Ошибка: IP для " + name + " не найден в конфиге.");
        return;
    }

/*    callInfo.attempts++;
    sendCallByTcp(targetIp, netType, 28501);
    callInfo.attempts++;
    sendCallByTcp(targetIp, netType, 28000);*/
    if (netType == 2) {
        QJsonObject callObj = QJsonDocument::fromJson(getCallData(netType, CTRL_UDP_PORT, false)).object();
        sendCtrlUdp(callObj, "192.168.49.255" /*targetIp*/, 3);
    } else {
        sendDataByUdp(getCallData(netType, 28001, false), targetIp);
    }

    if (callInfo.state == CallInfo::idle) return;
    callInfo.ip = targetIp;
    callInfo.name = name;
    playRingBack();
}

void NetworkEngine::acceptAudioCall(const QString &targetPeerName, int netType)
{
    Q_UNUSED(netType);
    if (m_users.isEmpty()) return;

    UserInfo me = m_users.at(0);
    stopAndroidResSound();
    setCallingState(CallInfo::speaking);

    QJsonObject obj;
    obj["type"] = "accept_call";
    obj["name"] = me.name;
    obj["mic_level"] = audioEngine->getMicLevel();
    obj["speaker_level"] = audioEngine->getSpeakerLevel();

    if (callInfo.ip.startsWith("::ffff:")) callInfo.ip.remove("::ffff:");
    sendCtrlUdp(obj, callInfo.ip, 3);

    callInfo.useOpus = m_users[0].android && isUserAndroid(targetPeerName);
    audioEngine->setRemoteMicLevel(callInfo.micLevel);
    audioEngine->setRemoteSpeakerLevel(callInfo.speakerLevel);
    audioEngine->startRecording(callInfo.ip);
}

void NetworkEngine::sendTCP(const QJsonObject &obj)
{
    if (m_users.isEmpty()) return;
    sendCtrlUdp(obj, callInfo.ip, 3);
}

void NetworkEngine::stopAudioCall(bool send)
{
    if (m_users.isEmpty()) return;
    audioEngine->stopWriteToFile();

    QJsonObject obj;
    obj["type"] = "stop_call";
    obj["name"] = m_users.at(0).name;

    QString targetIp = callInfo.ip;
    if (targetIp.startsWith("::ffff:")) targetIp.remove("::ffff:");
    if (callInfo.state == CallInfo::idle) return;

    if (send) {
        sendCtrlUdp(obj, targetIp, 3);
    }

    playStop();
    audioEngine->stop();
    setCallingState(CallInfo::idle);
    callInfo.netType = -1;
    emit callStopped();
}
void NetworkEngine::saveName(const QString &name, bool _developer)
{
    if (m_users.isEmpty()) return;
    m_users[0].name = name.trimmed();
    developer = _developer;
    jsonConfig["developer"] = developer;
    savePlatformName(name);
    emit peerListChanged();
}

QString NetworkEngine::getSavedName()
{
    return !m_users.isEmpty() ? m_users[0].name : NEWUSER;
}

void readJsonConfig()
{
    QFile readFile(configName());
    if (readFile.open(QIODevice::ReadOnly)) {
        QJsonDocument readDoc = QJsonDocument::fromJson(readFile.readAll());
        if (!readDoc.isNull() && readDoc.isObject()) {
            jsonConfig = readDoc.object();
        }
        readFile.close();
    }
}

void NetworkEngine::savePeersToConfig()
{
    if (m_users.isEmpty()) return;
    QJsonArray peersArray;
    for (int i = 0; i < m_users.size(); ++i) {
        QJsonObject peerObj;
        QJsonArray ipArray;
        for (int j = 0; j < 3; j++) ipArray.append(m_users[i].ip[j]);
        peerObj["name"] = m_users[i].name;
        peerObj["ip"] = ipArray;
        peerObj["android"] = m_users[i].android;
        peerObj["lastPing"] = m_users[i].lastPing;
        peersArray.append(peerObj);
    }
    jsonConfig["peers"] = peersArray;
    saveConfig();
}

void NetworkEngine::incomingCall()
{
    if (callInfo.busy()) return;
    if (!m_users.isEmpty() && m_users[0].isSleeping()) startService();

    globalSpeakerLevel = getSpeakerVolumePercentage(false);
    playRing();
    setCallingState(CallInfo::inCalling);

    emit setNetType(callInfo.netType);
    emit incomingCall(callInfo.name, callInfo.netType);

    onPlatformIncomingCallCleanup();

    if (developer) {
        QTimer::singleShot(5000, this, [this]() { autoAcceptCall(); });
    }
    audioEngine->initConfigLevels();
}

void NetworkEngine::rejectBusy(const QString &name, int netType)
{
    if (m_users.isEmpty()) return;
    QJsonObject obj;
    obj["type"] = "line_busy";
    obj["name"] = m_users.at(0).name;
    QString ip = getIpByName(name, netType);
    sendCtrlUdp(obj, ip, 3);
}
void NetworkEngine::setCallingState(CallInfo::State st)
{
    callInfo.setState(st);
    emit setCallState(st);
}

void NetworkEngine::discoveryPing()
{
    QDateTime t = QDateTime::currentDateTime();
    lastPingTime = t.toSecsSinceEpoch();
    emit lastPing(t.toString("hh:mm:ss"));
    emit serviceAlive(true);
}

void NetworkEngine::sendPings()
{
    QJsonObject obj;
    obj["type"] = "local_tcp_ping";
    sendDataByTcp(jsonData(obj), "127.0.0.1", 28501, false, false);
}

void NetworkEngine::sendMessage(const QString &targetPeer, const QString &text)
{
    if (m_users.isEmpty()) return;
    UserInfo me = m_users.at(0);
    QJsonObject obj;
    obj["type"] = "message";
    obj["name"] = me.name;
    obj["text"] = text;

    if (targetPeer == "Все") {
        if (!me.ip[0].isEmpty()) sendCtrlUdp(obj, "255.255.255.255", 2);
        if (!me.ip[1].isEmpty()) {
            sendCtrlUdp(obj, "192.168.43.255", 2);
            sendCtrlUdp(obj, "192.168.137.255", 2);
        }
        return;
    }

    QString targetIp;
    for (int i = 1; i < m_users.size(); ++i) {
        if (m_users[i].name == targetPeer && m_users[i].isAlive()) {
            if (!m_users[i].ip[0].isEmpty() && !me.ip[0].isEmpty()) targetIp = m_users[i].ip[0];
            else if (!m_users[i].ip[1].isEmpty() && !me.ip[1].isEmpty()) targetIp = m_users[i].ip[1];
            else if (!m_users[i].ip[2].isEmpty() && !me.ip[2].isEmpty()) targetIp = m_users[i].ip[2];
            break;
        }
    }
    if (!targetIp.isEmpty()) {
        sendCtrlUdp(obj, targetIp, 3);
    }
}
QByteArray NetworkEngine::getCallData(int netType, int port, bool tcp)
{
    UserInfo me = m_users.at(0);
    QJsonObject obj;
    obj["type"] = "incoming_call";
    obj["name"] = me.name;
    obj["netType"] = netType;
    obj["ip"] = me.ip[netType];
    if (audioEngine->isWritingToFile()) obj["write"] = 1;
    obj["mic_level"] = audioEngine->getMicLevel();
    obj["speaker_level"] = audioEngine->getSpeakerLevel();
    obj["port"] = port;
    obj["tcp"] = static_cast<int>(tcp);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

void NetworkEngine::onNewConnection()
{
    if (tcpClientSocket) {
        tcpClientSocket->disconnectFromHost();
        tcpClientSocket->deleteLater();
    }
    tcpClientSocket = tcpServer->nextPendingConnection();
    connect(tcpClientSocket, &QTcpSocket::readyRead, this, &NetworkEngine::onReadyTcpRead);
}

void NetworkEngine::onReadyTcpRead()
{
    QTcpSocket *senderSocket = qobject_cast<QTcpSocket *>(sender());
    if (!senderSocket) return;
    QByteArray data = senderSocket->readAll();
    QString ip = senderSocket->peerAddress().toString().toLower();
    if (ip.startsWith("::ffff:")) ip.remove("::ffff:");
    parseIncomingSyncData(data, ip);
}

void NetworkEngine::onReadyUdpRead()
{
    if (!udpSocket) return;
    while (udpSocket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(udpSocket->pendingDatagramSize());
        QHostAddress senderHost;
        udpSocket->readDatagram(datagram.data(), datagram.size(), &senderHost);
        QString s(datagram);
        if (!m_users.isEmpty() && !s.contains(m_users[0].name)) {
            parseIncomingSyncData(datagram, senderHost.toString());
        }
    }
}
void NetworkEngine::onReadyP2pUdpRead()
{
    //qDebug() << "================onReadyUdpRead";

    if (!p2pUdpSocket) return;
    while (p2pUdpSocket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(static_cast<int>(p2pUdpSocket->pendingDatagramSize()));
        QHostAddress senderHost;
        p2pUdpSocket->readDatagram(datagram.data(), datagram.size(), &senderHost);

        QString ip = senderHost.toString().toLower();
        if (ip.startsWith("::ffff:")) ip.remove("::ffff:");
        parseIncomingSyncData(datagram, ip);
        //qWarning() << "@@@udp onReadyP2pUdpRead" << QString(datagram);

    }
}

void NetworkEngine::debugUsers()
{
    m_users.resize(1);
    updateUsersList();
}

void NetworkEngine::setDeveloper(bool d) { developer = d; }

void NetworkEngine::setRemoteControl(bool b)
{
    remoteControl = b;
    if (b) audioEngine->requestRemoteLevels();
    else audioEngine->updateLevels();
}

void NetworkEngine::stopRemoteService()
{
    QJsonObject obj;
    obj["type"] = "stop_service";
    sendTCP(obj);
}

void NetworkEngine::debugMsg(const QString &s) { emit messageReceived("Dbg", s); }
void NetworkEngine::updateUsersList()
{
    readJsonConfig();
    getConfig(false);
    tickWifiDirectP2p();
    usersModel->setUsers(m_users);
    discoveryPing();
}

void CallInfo::setState(State _state)
{
    if (state != idle && _state == idle && netEngine) {
        netEngine->startIdleTime = QDateTime::currentDateTime().toSecsSinceEpoch();
    }
    state = _state;
}

void NetworkEngine::unpressCallButtons()
{
    emit callStopped();
    callInfo.netType = -1;
}

void NetworkEngine::setNetType(int _netType)
{
    callInfo.netType = _netType;
    emit setActiveNetType(_netType);
}

bool NetworkEngine::activeNetType() { return callInfo.netType; }

void NetworkEngine::saveSettings()
{
    jsonConfig["developer"] = developer;
    saveConfig();
}

void NetworkEngine::masterStartRecording()
{
    audioEngine->setWriteToFile(true);
    if (callInfo.state == CallInfo::speaking) {
        QJsonObject obj;
        obj["type"] = "start_audio_recording";
        sendTCP(obj);
    }
}

void NetworkEngine::masterStopRecording()
{
    audioEngine->setWriteToFile(false);
    QJsonObject obj;
    obj["type"] = "stop_audio_recording";
    sendTCP(obj);
}

QString NetworkEngine::getMyIp( int netType)
{
    return m_users.isEmpty() ? "" : m_users[0].ip[netType];
}
bool NetworkEngine::isUserAndroid(const QString &name) const
{
    for (int i = 1; i < m_users.count(); i++) {
        if (m_users[i].name == name) return m_users[i].android;
    }
    return true;
}
void NetworkEngine::autoAcceptCall()
{
    acceptAudioCall(callInfo.name, callInfo.netType);
}
void NetworkEngine::closeCallDialog()
{
    setCallingState(CallInfo::idle);
    emit callStopped();
}
void NetworkEngine::connectWifiDirect()
{
    QJsonObject obj;
    obj["type"] = "connect_wifi_direct";
    sendCommandToTeleLocService(0, obj);
}
void NetworkEngine::tickWifiDirectP2p()
{
    if (m_users.isEmpty()) return;

    // 1. Ищем локальный адрес 192.168.49.x среди всех сетевых интерфейсов (работает и на Android, и на ПК)
    QString p2pIp;
    for (const QHostAddress &addr : QNetworkInterface::allAddresses()) {
        if (!addr.isLoopback() && addr.protocol() == QAbstractSocket::IPv4Protocol) {
            QString ip = addr.toString();
            if (ip.startsWith("192.168.49.")) {
                p2pIp = ip;
                break;
            }
        }
    }

    if (m_users[0].ip[2] != p2pIp) {
        m_users[0].ip[2] = p2pIp;
        savePeersToConfig();
        emit myIpsChanged();
    }

    if (p2pIp.isEmpty()) return;

    // 2. Если мы КЛИЕНТ (192.168.49.x, где x != 1) — шлём свой discovery строго Мастеру на 192.168.49.1
    if (p2pIp != "192.168.49.1") {
        QJsonObject obj;
        obj["type"] = "p2p_discovery";
        obj["name"] = m_users[0].name;
        obj["ip2"] = p2pIp;
        obj["android"] = m_users[0].android;
        // Шлём на 192.168.49.255 (как BROADCAST_IP в рабочем примере MainWindow) + на 192.168.49.1
        sendCtrlUdp(obj, "192.168.49.255", 1);
        sendCtrlUdp(obj, "192.168.49.1", 1);
    } else {
        // 3. Если мы МАСТЕР (192.168.49.1) — рассылаем актуальную таблицу пиров всем активным P2P-клиентам
        QJsonArray peersArr;
        for (int i = 0; i < m_users.size(); ++i) {
            if (!m_users[i].ip[2].isEmpty()) {
                QJsonObject p;
                p["name"] = m_users[i].name;
                p["ip2"] = m_users[i].ip[2];
                p["lastPing"] = m_users[i].lastPing;
                p["android"] = m_users[i].android;
                peersArr.append(p);
            }
        }
        QJsonObject syncObj;
        syncObj["type"] = "p2p_peers_sync";
        syncObj["name"] = m_users[0].name;
        syncObj["peers"] = peersArr;

        for (int i = 1; i < m_users.size(); ++i) {
            const QString &clientIp = m_users[i].ip[2];
            if (!clientIp.isEmpty() && clientIp != "192.168.49.1") {
                sendCtrlUdp(syncObj, clientIp, 1);
            }
        }
        sendCtrlUdp(syncObj, "192.168.49.255", 1);
    }
}

bool UserInfo::isAlive() const
{
    return true || QDateTime::currentMSecsSinceEpoch() - lastPing < 600000;
}
bool UserInfo::isSleeping() const
{
    return QDateTime::currentMSecsSinceEpoch() - lastPing > 20000;
}
bool NetworkEngine::bindSocketToWiFi(QAbstractSocket *socket, int netType)
{
    Q_UNUSED(socket);
    Q_UNUSED(netType);
    return true;
}
void saveConfig()
{
    QFile writeFile(configName());
    if (writeFile.open(QIODevice::WriteOnly)) {
        writeFile.write(QJsonDocument(jsonConfig).toJson(QJsonDocument::Compact));
        writeFile.close();
    }
}
void saveConfig(const QString &parm, const QJsonObject &obj)
{
    jsonConfig[parm] = obj;
    saveConfig();
}
void debugConfig()
{
    qDebug().noquote() << "@@@conf" << QString(QJsonDocument(jsonConfig).toJson(QJsonDocument::Indented));
}
