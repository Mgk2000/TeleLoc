#include "networkengine.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QStandardPaths>
#include <QFile>
#include <QTextStream>
#include <QDir>
#include <QTimer>
#include <QCoreApplication>
#include <QDebug>
#include <QJsonArray>
#include <QJsonValue>
#include <QThread>
#include <QLocalServer>
#include <QLocalSocket>
#include <QGuiApplication>
#include <QQuickWindow>
bool developer = false;
bool isTablet = false;
bool remoteControl = false;
NetworkEngine * netEngine;
QJsonObject jsonConfig;
NetworkEngine::NetworkEngine(QGuiApplication * _app, QObject *parent)
    : app(_app), QObject(parent), tcpClientSocket(nullptr) {
    qDebug() << "@@@ NetworkEngine::NetworkEngine 0";
    netEngine = this;
    qDebug() << "@@@ NetworkEngine::NetworkEngine 1";
    startIdleTime = QDateTime::currentDateTime().toSecsSinceEpoch();
#ifndef Q_OS_ANDROID
    // UDP-приемник на порту 28001 инициализируется и слушает сеть ТОЛЬКО на Windows
    udpSocket = new QUdpSocket(this);
    if (udpSocket->bind(QHostAddress::AnyIPv4, 28001, QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        connect(udpSocket, &QUdpSocket::readyRead, this, &NetworkEngine::onReadyUdpRead);
        qDebug() << "@@@ СЕТЬ C++: Приемник Discovery успешно запущен на порту 28000 (Платформа без Android)";
    }
    connect(&ringServer, &QTcpServer::newConnection, this, &NetworkEngine::onRingConnection);
    ringServer.listen(QHostAddress::Any, 28501 /*PORT*/);
#else
    qDebug() << "@@@ СЕТЬ C++: На Android прием UDP 28000 полностью отключен. Этим занимается Java-служба.";
#endif

    tcpServer = new QTcpServer(this);
    connect(tcpServer, &QTcpServer::newConnection, this, &NetworkEngine::onNewConnection);

    // C++ ядро слушает свой порт 28000 на всех платформах
    tcpServer->listen(QHostAddress::Any, 28000 /*PORT*/);

    //tcpSocket = new QTcpSocket(this);
    //connect(tcpSocket, &QTcpSocket::readyRead, this, &NetworkEngine::onReadyTcpRead);

    audioEngine = new AudioEngine(this);
    qDebug() << "@@@ NetworkEngine::NetworkEngine 2";

    getConfig(true);
    qDebug() << "@@@ NetworkEngine::NetworkEngine 3";
    usersModel = new UsersModel(this);
    usersModel->setUsers(m_users);

    qDebug() << "@@@ NetworkEngine::NetworkEngine 4";
#ifndef Q_OS_ANDROID
    QTimer *discoveryTimer = new QTimer(this);
    connect(discoveryTimer, &QTimer::timeout, this, &NetworkEngine::sendDiscovery);
    discoveryTimer->start(10000);
#else
    bindCppProcessToWiFi();
#endif
    QTimer *updateUsersTimer = new QTimer(this);
    connect(updateUsersTimer, &QTimer::timeout, this, &NetworkEngine::updateUsersList);
    updateUsersTimer->start(10000);
    timer20.setInterval(20000);
    connect(&timer20, &QTimer::timeout, this, [this] () {
        QDateTime t = QDateTime::currentDateTime();
        qint64 tt = t.toSecsSinceEpoch();
        bool old = tt - lastPingTime > 15;
        emit serviceAlive(!old);
        readJsonConfig();
        qDebug() << jsonConfig;
        tt = jsonConfig["local_tcp_ping"].toInt();
        t.setSecsSinceEpoch(tt);
        QString s(t.toString("hh:mm:ss"));
        emit showLocalTcpPing(s);
        sendPings();
        //if (callInfo.state == CallInfo::idle && tt-startIdleTime > 20 * 2) {            {
        //    qWarning() << "@@@ Exit";
        //    exit(0);
        //    }

    });
    timer20.start();
    discoveryPing();
    QObject::connect(app, &QGuiApplication::applicationStateChanged, [&](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive) {
            qWarning() << "@@@ QGuiApplication::applicationStateChanged";
            // 1. Принудительно обновляем окно (против черного экрана)
            for (QWindow *window : app->allWindows()) {
                if (auto *quickWin = qobject_cast<QQuickWindow *>(window)) {
                    quickWin->update();
                }
            }
            // 2. Читаем файл конфигурации на предмет активного входящего звонка!
            getConfig(true);
        }
    });

}

NetworkEngine::~NetworkEngine() {

    if (callInfo.state == CallInfo::speaking) {
        audioEngine->stop();
    }
    qWarning() << "@@@---NetworkEngine terminated--------------------------------------------------------------------------------";
}
void NetworkEngine::getConfig(bool readAll) {
    qint64 currMsec = QDateTime::currentMSecsSinceEpoch();
    qint64 dt = currMsec - lastReadConfigTime;
    lastReadConfigTime = currMsec;
    if (dt >=0 && dt <=5000)
        return;
    developer = (bool) jsonConfig["developer"].toBool();
    //qDebug() << "@@@conf getConfig developer=" << developer;

    //qDebug() << "@@@ get config 3" << rootObj;
    QJsonArray peersArray = jsonConfig["peers"].toArray();
    if (!peersArray.isEmpty())
    {
        m_users.clear();
        for (int i = 0; i < peersArray.size(); ++i) {
            QJsonObject peerObj = peersArray.at(i).toObject();
            // qDebug() << "@@@ get config 3.2";
            UserInfo u;
            // qDebug() << "@@@ get config 3.4";
            u.name = peerObj["name"].toString();
            u.lastPing = peerObj["lastPing"].toInteger();
            QJsonArray ipArr = peerObj["ip"].toArray();
            // qDebug() << "@@@ get config 3.5 ipArr=" << ipArr;
            for (int i =0; i< 3; i++)
                u.ip[i] = ipArr[i].toString();
            m_users.append(u);
            //qDebug() << "@@@ get config 3.6";
        }
    }
    else
    {
        UserInfo u;
        u.name = "Newuser";
        for (int i = 0; i< 3; i++)
            u.ip[i] =  "";
#ifdef Q_OS_ANDROID
        u.android = true;
#else
        u.android = false;
#endif
        m_users.append(u);
        QJsonArray arr;
        for (int i =0; i< 3; i++)
            arr.append("");
        QJsonObject obj0;
        obj0["name"] = u.name;
        obj0["ip"] = arr;
        obj0["android"] = u.android;
        peersArray.append(obj0);
        jsonConfig["peers"] = peersArray;
    }
    //qDebug() << "@@@ get config 4" ;
    if (!readAll)
        return;
    if(jsonConfig.contains("lastCall"))
    {
        QJsonObject callObj = jsonConfig["lastCall"].toObject();
        qint64 msec = callObj["time"].toInteger();
        qint64 currMsec = QDateTime::currentMSecsSinceEpoch();
        qint64 dt = (currMsec-msec) /1000;
        //qDebug() << "@@@Last call" << dt;
        if (dt >= 0 &&  dt< 30)
        {
            pendingCall = true;
            callInfo.name = callObj["name"].toString();
            callInfo.netType = callObj["netType"].toInt();
            QString sip = callObj["ip"].toString();
            if (sip.isEmpty())
            {
                for (int i = 1; i< m_users.count(); i++)
                    if (m_users[i].name == callInfo.name)
                        sip = m_users[i].ip[callInfo.netType];
            }
            callInfo.ip =  sip;
            qDebug() << "@@@incomingCall  lastCall=" << callObj;
            //if (false)
            QTimer::singleShot(1000, []() {
                qDebug() << "@@@incomingCall from getConfig";
                netEngine->incomingCall();
            });
        }
        else {
            QDateTime tfile, tnow;
            tfile.setMSecsSinceEpoch(msec);
            tnow.setMSecsSinceEpoch(msec);
            qDebug() << "tfile,tnow=" << tfile << tnow;

        }
    }
    else
    {
        //qDebug() << "@@@  lastCall too old";
    }
    //qDebug() << "@@@ get config 5";
    jsonConfig.remove("lastCall");
    //qDebug() << "@@@ get config 6" ;
    saveConfig();
    emit peerListChanged();
    // qDebug() << "@@@ getConfig exit";

}
void NetworkEngine::usersToConfig() {
    QJsonArray peersArr;
    for (int i =0; i< m_users.count(); i++){
        UserInfo& u = m_users[i];
        QJsonObject uobj;
        uobj["name"] = u.name;
        uobj["android"] = u.android;
        uobj["last_ping"] = u.lastPing;
        QJsonArray ipArr;
        for (int j =0; j< 3; j++)
            ipArr.append(u.ip[j]);
        uobj["ip"] = ipArr;
        peersArr.append(uobj);
    }
    jsonConfig["peers"] = peersArr;
}
void NetworkEngine::sendDataByTcp(QByteArray data, const QString &targetIp, int port,
                                  bool audioCall)
{
    QTimer:: singleShot(100, this, [this, data, port, targetIp, audioCall] () {
    QTcpSocket *socket = new QTcpSocket();
    bindSocketToWiFi(socket, callInfo.netType);

    QObject::connect(socket, &QTcpSocket::disconnected, socket, &QTcpSocket::deleteLater);
    QObject::connect(socket, &QTcpSocket::errorOccurred, [&](QAbstractSocket::SocketError) {
        qWarning() << "Ошибка сокета:" << socket->errorString();
    });
    socket->connectToHost(targetIp, port);
    qWarning() << "@@@call SendDataTCP to" << targetIp << "port=" << port << "state=" << socket-> state();
    qDebug() << "@@@call SendDataTCP" <<QString(data);

    if (socket->waitForConnected(3000)) {
        // Форматируем данные так же, как их ждет Java-сервис
        // QString payload = QString("%1;%2").arg(callerName, callerIp);

        socket->write(data);
        socket->flush();
        socket->disconnectFromHost();
    } else {
        QString s(socket->errorString());
        qCritical() << "@@@call Ошибка вызова по TCP:" << s;
        qCritical() << "@@@call  state="<< socket->state() << "err=" << socket->error();
        emit showTcpErr(s);
        if (audioCall)
        {
                playBusy();
        }
        socket->deleteLater();
    }
    });
}
void NetworkEngine::sendDataByUdp(const QByteArray &data, const QString &targetIp)
{
    const quint16 udpPort = 28001; // Тот же UDP_PORT, который слушает TeleLocService
    QUdpSocket socket;
    bindSocketToWiFi(&socket, callInfo.netType);

    qDebug() << "@@@call SendCallUDP to" << targetIp << "port=" << udpPort << QString(data);

    // Отправляем серию из 3 пакетов с интервалом 150 мс для гарантированной доставки по Wi-Fi
    for (int i = 0; i < 3; ++i) {
        if (callInfo.state == CallInfo::idle) {
            return;
        }
        qint64 sent = socket.writeDatagram(data, QHostAddress(targetIp), udpPort);
        if (sent == -1) {
            qWarning() << "@@@call Ошибка отправки UDP #" << (i + 1) << ":" << socket.errorString();
        }
        if (i < 2) {
            QThread::msleep(150);
        }
    }
}

void NetworkEngine::setRemoteMicLevel(int level)
{
    QJsonObject obj;
    obj["type"] = "mic_level";
    obj["level"] = level;
    sendTCP(obj);
    qDebug() << "@@@sound setremotemic" << level;
    qDebug() << "@@@sound" << obj;
}

void NetworkEngine::setRemoteSpeakerLevel(int level)
{
    if (level == 0)
        qCritical() <<  "@@@sound setRemoteSpeakerLevel 0000000000000000";
    QJsonObject obj;
    obj["type"] = "speaker_level";
    obj["level"] = level;
    sendTCP(obj);
    qDebug() << "@@@sound setremoteSpeaker" << level;
    qDebug() << "@@@sound" << obj;

}

void NetworkEngine::synchronizeConfig()
{
    QString s ("{\"type\":\"synchronize_config\"}");
    sendDataByTcp( s.toLocal8Bit(),"127.0.0.1", 28501 ) ;

}

void NetworkEngine::checkConnection()
{
    QJsonObject obj;
    obj["type"] = "check_connection";
    QByteArray data= QJsonDocument(obj).toJson(QJsonDocument::Compact);
    sendDataByTcp(data, callInfo.ip, 28000, true);
}

void NetworkEngine::sendCallByTcp(const QString &targetIp, int netType, int port) {
    if (m_users.isEmpty()) return;
    QByteArray data = getCallData(netType, port, true);
    qDebug() << "@@@@@@@@@@@@@NetworkEngine::sendCall to" << targetIp << port;
    switch (netType)
    {
    case 2: port = 45454; break;
    default:;
    }
    sendDataByTcp(data, targetIp, port, true);
}
QString NetworkEngine::getIpByName(const QString &name, int netType, int* port)
{
    qDebug() << "@@@ getIpByName" << name << netType;
    for (int i =0; i< m_users.count(); i++)
        if (m_users[i].name == name)
        {
            if (port)
            {
                if (netType ==0)
                {
                    *port = m_users[i].isSleeping() ? 28000 : 28501;
                    qDebug() << "@@@ getIpByName" << name << netType << "sleep=" << m_users[i].isSleeping();

                }
            }
            return m_users[i].ip[netType];
        }
    return "";

}

void NetworkEngine::handleVoipWakeup(const QString &callerName) {
    globalSpeakerLevel = getSpeakerVolumePercentage(false);
    setSpeakerVolumePercentage(false, 100, true);

    emit messageReceived("СИСТЕМА", "Приложение разбужено Java-интентом! Вызов от: " + callerName);
    playRing();
    qDebug() << "@@@incoming call from handleVoipWakeup";
    emit incomingCall(callerName, 0);
}

bool NetworkEngine::isNetTypeAvailable(int netType) {
    if (m_users.isEmpty()) return false;
    UserInfo me = m_users.at(0);
    return !me.ip[netType].isEmpty();
}

QStringList NetworkEngine::getUsers(int netType) {
    qDebug() << "@@@getusers abonents от net" << netType << "users=" << m_users.size();
    QStringList list;
    if (m_users.isEmpty())
        return list;
    if (netType == -1) {
        int peersCount = 0;
        for (int i = 1; i < m_users.size(); ++i) {
            if (m_users[i].isAlive()) {
               if (!m_users[i].ip[0].isEmpty() ||
               !m_users[i].ip[1].isEmpty() ||
               !m_users[i].ip[2].isEmpty()) {
               list.append(m_users[i].name);
                peersCount++;
                }
            }
        }
        if (peersCount > 1) {
            list.append("Все");
        }
        return list;
    }
    if (m_users[0].ip[netType].isEmpty())
        return list;
    for (int i = 1; i < m_users.size(); ++i) {
        qDebug() << "@@@getusers[" << i <<"]=" << m_users[i].name << m_users[i].ip[0] << m_users[i].isAlive()
                 << m_users[i].lastPing << (QDateTime::currentMSecsSinceEpoch() - m_users[i].lastPing);
        if (m_users[i].isAlive()) {
            if (netType == 0 && !m_users[i].ip[0].isEmpty()) list.append(m_users[i].name);
            else if (netType == 1 && !m_users[i].ip[1].isEmpty()) list.append(m_users[i].name);
            else if (netType == 2 && !m_users[i].ip[2].isEmpty()) list.append(m_users[i].name);
        }
    }
    qDebug() << "@@@getusers list=" << list;
    return list;
}
void NetworkEngine::parseIncomingSyncData(const QByteArray &data, const QString &senderIpStr) {

    QJsonDocument doc = QJsonDocument::fromJson(data);

    //qDebug() << "@@@exc parseIncomingSyncData ndata=" << doc ;
    if (doc.isNull()) return;
    QJsonObject obj = doc.object();
    QString type = obj["type"].toString();

    QString name = obj["name"].toString();
    if (name == m_users[0].name)
        return;
    if (type != "discovery"){
    qWarning() << "@@@exc parse type=" << type << "name=" << name;
        qWarning() << obj;
    if (type.isEmpty())
        {
            qCritical() << "@@@error parse" << QString(data) << "ip=" << senderIpStr;
            return;
        }
    }
    if (type == "incoming_call") {
        qDebug() << "@@@exc incomingCall state=" << callInfo.state << QString(data);
        if (callInfo.busy())
        {
            if (name != callInfo.name)
                rejectBusy(obj["ip"].toString());
            return;
        }
        callInfo.netType = obj["net_type"].toInt();
        callInfo.ip = getIpByName(name, callInfo.netType);;

        if (callInfo.ip.startsWith("::ffff:"))
            callInfo.ip.remove("::ffff:");

        callInfo.name = name;
        callInfo.micLevel = obj["mic_level"].toInt(50);
        callInfo.speakerLevel = obj["speaker_level"].toInt(50);
        bool wr = obj.contains("write");
        audioEngine->setWriteToFile(wr);
        QString prot = obj["tcp"].toInt() ? "tcp" : "udp";
        qDebug() << "@@@sound incomingCall from parse write=" << wr << "port=" << prot;
        incomingCall();
    }
    else if (type == "accept_call") {
        qDebug() << "@@@exc from parse accept_call";
        playStop();
        setCallingState(CallInfo::speaking);
        bool android = m_users[0].android && isUserAndroid(name);
        callInfo.useOpus = android;
        audioEngine->startRecording(callInfo.ip);
        int ml = obj["mic_level"].toInt();
        int sl = obj["speaker_level"].toInt();
        qDebug() << "@@@sound incomingCall from parse accept_call mic=" << ml << "speak=" << sl;;
        emit callAccepted();
        audioEngine->setRemoteMicLevel(ml);
        audioEngine->setRemoteSpeakerLevel(sl);
    }
    else if (type == "line_busy") {
        qDebug() << "@@@incomingCall from parse busy";
        stopAndroidResSound();
        playBusy();
        setCallingState(CallInfo::idle);
        //emit callStopped();
    }
    else if (type == "reject_call") {
            qDebug() << "@@@incomingCall from parse reject_call";
            stopAndroidResSound();
            playBusy();
            setCallingState(CallInfo::idle);
            emit callStopped();
    }
    else if (type == "stop_call") {
        qWarning() << "@@@parse stop_call" << name << callInfo.name;
        if (name != callInfo.name && !name.isEmpty() && !callInfo.name.isEmpty())
            return;
        qDebug() << "@@@incomingCall from parse stop_call";
        stopAndroidResSound();
        audioEngine->stop();
        setCallingState(CallInfo::idle);
        emit callStopped();
    }
    else if (type == "message") {
        emit messageReceived(name, obj["text"].toString());
    }
    else if (type == "discovery") {
#ifndef Q_OS_ANDROID
        processDiscovery(name, obj);
#endif
        emit peerListChanged();
    }
    else if (type == "start_audio_recording") {
        qDebug() << "@@@aound [NetworkEngine] Получена сетевая команда! Включаем запись Получателя.";
        // Вызываем AudioEngine в роли получателя
 //       if (audioEngine->writeToFile)
 //       audioEngine->startWriteToFile("receiver");
        audioEngine->setWriteToFile(true);
    }
    else if (type == "stop_audio_recording") {
        qDebug() << "@@@- [NetworkEngine] Получена сетевая команда! Останавливаем запись Получателя.";
        audioEngine->stopWriteToFile();
    }
    else if (type == "mic_level")
    {
        int level= obj["level"].toInt();
        qDebug() << "@@@exc mic_level from remote" << level;
        audioEngine->setMicLevel(level, true, true);
    }
    else if (type == "speaker_level")
    {
        int level= obj["level"].toInt();
        qDebug() << "@@@exc mic_level from remote" << level;
        audioEngine->setSpeakerLevel(level, true, true);
    }
    else if (type == "stop_service")
    {
        stopService();
    }
    else if (type == "request_levels")
    {
        audioEngine->sendLevels();
    }


    else if (type == "send_levels")
    {
        int mic = obj["mic_level"].toInt();
        int speak = obj["speaker_level"].toInt();
        qDebug() << "@@@sound setLevels" << mic << speak;
        audioEngine->updateRemoteLevels(mic, speak);
    }
    else if (type[0] == '{')
    {
        QJsonDocument doc = QJsonDocument::fromJson(type.toUtf8());
        qCritical() << "@@@exc {{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{doc=" << doc;
        if (!doc.isNull())
        {
            type = obj["type"].toString();
            QJsonObject obj = doc.object();
            qDebug () << "@@@exc obj=" << obj;
            if (type == "mic_level")
            {
                int level= obj["level"].toInt();
                qDebug() << "@@@exc mic_level from remote" << level;
                audioEngine->setMicLevel(level, true, true);
            }
            else if (type == "speaker_level")
            {
                int level= obj["level"].toInt();
                qDebug() << "@@@exc mic_level from remote" << level;
                audioEngine->setSpeakerLevel(level, true, true);
            }
        }
    }
    qDebug() << "@@@incoming exit from parse";
}
void NetworkEngine::startAudioCall(const QString &name, int netType) {
    audioEngine->initConfigLevels();
    qDebug() << "@@@ СЕТЬ C++: Вызов startAudioCall() для:" << name <<"netType=" << netType;
    setCallingState(CallInfo::outCalling);
    int port;
    QString targetIp = getIpByName(name, netType, &port);
    if (targetIp.isEmpty()) {
        qDebug() << "@@@ СЕТЬ C++ ОШИБКА: Не найден IP-адрес для пользователя:" << name;
        emit messageReceived("СИСТЕМА", "Ошибка: IP для " + name + " не найден в конфиге.");
        return;
    }
    //    sendCallByTcp(targetIp, netType, port);
        sendCallByTcp(targetIp, netType, 28501);
        sendCallByTcp(targetIp, netType, 28000);
    if (callInfo.state == CallInfo::idle)
        return;
    QString s = QString("@@@ StartAudioCall %1 net=%2 %3").arg(name).arg(netType).arg(targetIp);
    qDebug() << s;
    debugMsg(s);
//    m_activeCallNetType = netType;
    callInfo.ip = targetIp;
    callInfo.name = name;
    playRingBack();
}
void NetworkEngine::acceptAudioCall(const QString &targetPeerName, int netType) {
    if (m_users.isEmpty()) return;
    UserInfo me = m_users.at(0);
    stopAndroidResSound();
    setCallingState(CallInfo::speaking);
    //setSpeakerVolumePercentage(false, globalSpeakerLevel, false);

    QJsonObject obj;
    obj["type"] = "accept_call";
    obj["name"] = me.name;
    obj["mic_level"] = audioEngine->getMicLevel();
    obj["speaker_level"] = audioEngine->getSpeakerLevel();

    QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Compact);


    if (callInfo.ip.startsWith("::ffff:")) {
        callInfo.ip.remove("::ffff:");
    }

    sendDataByTcp(data, callInfo.ip, 28000);

    qDebug() << "@@@incomingCall accept ip=" << callInfo.ip;
    bool android = m_users[0].android && isUserAndroid(targetPeerName);
    callInfo.useOpus = android;
    audioEngine->setRemoteMicLevel(callInfo.micLevel);
    audioEngine->setRemoteSpeakerLevel(callInfo.speakerLevel);
    audioEngine->startRecording(callInfo.ip);
}
void NetworkEngine::sendTCP(const QJsonObject &obj)
{
    if (m_users.isEmpty()) return;
    UserInfo me = m_users.at(0);

    QString targetIp = callInfo.ip;
    if (targetIp.startsWith("::ffff:")) {
        targetIp.remove("::ffff:");
    }
    sendDataByTcp(QJsonDocument(obj).toJson(QJsonDocument::Compact),targetIp, 28000);
    return;
    QTcpSocket * tcpSocket = new QTcpSocket;
    QJsonDocument doc(obj);
    QByteArray data = doc.toJson(QJsonDocument::Compact);
    qDebug() << "@@@sendtcp 1 ip=" << targetIp << "data=" << data;
    if (!targetIp.isEmpty()) {
        qDebug() << "@@@sendtcp 2 ip=" << targetIp << "data=" << data;
        tcpSocket->abort();
        qDebug() << "@@@sendtcp 3 ip=" << targetIp << "data=" << data;
        qDebug() << "@@@tcp connect to 28000 2";
        bindSocketToWiFi(tcpSocket, callInfo.netType);
        tcpSocket->connectToHost(targetIp, PORT);
        qDebug() << "@@@sendtcp 4 ip=" << targetIp << "data=" << data;
        if (tcpSocket->waitForConnected(500)) {
            qDebug() << "@@@sendtcp 5 ip=" << targetIp << "data=" << data;
            tcpSocket->write(data);
            qDebug() << "@@@sendtcp 6 ip=" << targetIp << "data=" << data;
            tcpSocket->waitForBytesWritten(500);
            qDebug() << "@@@sendtcp 7 ip=" << targetIp << "data=" << data;
        }
    }

}
void NetworkEngine::stopAudioCall(bool send) {
    if (m_users.isEmpty()) return;
    audioEngine->stopWriteToFile();
    UserInfo me = m_users.at(0);
    QJsonObject obj;
    obj["type"] = "stop_call";
    obj["name"] = me.name;
    QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Compact);

    QString targetIp = callInfo.ip;
    if (targetIp.startsWith("::ffff:")) {
        targetIp.remove("::ffff:");
    }
    qDebug() << "@@@stop Call ip=" << targetIp << "state=" << callInfo.state << "mic=" << m_micLevel;
    if (callInfo.state == CallInfo::idle)
        return;
    if (send)
        sendDataByTcp(data, targetIp, 28000);
/*    if (!targetIp.isEmpty() && tcpSocket) {
        tcpSocket->abort();
        qDebug() << "@@@tcp connect to 28000 3";
        tcpSocket->connectToHost(targetIp, PORT);
        qDebug() << "@@@ StopAudio connect to" << targetIp << PORT;
        if (tcpSocket->waitForConnected(500)) {
            tcpSocket->write(data);
            tcpSocket->waitForBytesWritten(500);
        }
    }*/

    playStop();
    audioEngine->stop();
    setCallingState(CallInfo::idle);
    //callInfo.ip = "";
    callInfo.netType = -1;
    emit callStopped();
}
QString configName()
{
#ifdef Q_OS_ANDROID
    QString fName = "/data/user_de/0/org.qtproject.example.appTeleLoc/files/teleloc.conf";
#else
    QString fName = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/teleloc.conf";
#endif
    return fName;
}
void NetworkEngine::saveName(const QString &name, bool _developer) {
    m_users[0].name = name.trimmed();
    //savePeersToConfig();
    qDebug()<< "@@@exc Try to save name 2" << name;
#ifdef Q_OS_ANDROID
    m_users[0].name = name;
    QJsonObject obj;
    obj["type"] = "set_name";
    obj["name"] = name;
    jsonConfig["developer"] = developer;
    saveConfig();
    sendCommandToTeleLocService(0, obj);
//    qDebug()<< "@@@exc Try to save name 3" << name;
#else
    saveConfig();
#endif

    emit peerListChanged();
}

QString NetworkEngine::getSavedName() {
//    qDebug() << "@@@getSavedName() 1 ";
//    debugUsers();
    if (!m_users.isEmpty()) {
//        qDebug() << "@@@getSavedName() 2 ";
        return m_users[0].name;
    }
    return NEWUSER;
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

void NetworkEngine::savePeersToConfig() {
    if (m_users.isEmpty()) return;
    qDebug() << "@@@ 0000000000000000000000000000 savePeersToConfig 000000000000000000000000";
    // Сериализуем всех друзей из оперативной памяти в JSON-массив
    QJsonArray peersArray;
    for (int i = 1; i < m_users.size(); ++i) {
        QJsonObject peerObj;
        QJsonArray ipArray = peerObj["ip"].toArray();
        peerObj["name"] = m_users[i].name;
        for (int j =0; j<3; j++)
            ipArray.append(m_users[i].ip[j]);
        peerObj["ip"] = ipArray;
        peerObj["lastPing"]=true; //m_users[i].isAlive;
        peersArray.append(peerObj);
    }
    jsonConfig["peers"] = peersArray;
    saveConfig();
}

void NetworkEngine::incomingCall()
{
    qDebug() << "@@@incomingCall incomingCall Busy=" << callInfo.busy() << callInfo.ip ;
    if (callInfo.busy())
        return;
    if (m_users[0].isSleeping())
        startService();
    globalSpeakerLevel =  getSpeakerVolumePercentage(false);
    playRing();
    setCallingState(CallInfo::inCalling);

    emit setNetType(callInfo.netType);
    emit incomingCall(callInfo.name,callInfo.netType);
#ifdef Q_OS_ANDROID
    qDebug() << "@@@incomingCall from incomimCall developer=" << developer;
#else
    deleteLastCall();
#endif
    qDebug() << "@@@incomingCall exit ip=" << callInfo.ip ;
    if (developer)
    {
        QTimer::singleShot(5000, this, [this]() {
            autoAcceptCall();
        });
    }
    audioEngine->initConfigLevels();
}

void NetworkEngine::reject(const QString &ip)
{

}

void NetworkEngine::rejectBusy(const QString &ip)
{
    QJsonObject busyObj;
    busyObj["type"] = "line_busy";
    busyObj["name"] = m_users.at(0).name;
    QByteArray busyData = QJsonDocument(busyObj).toJson(QJsonDocument::Compact);
    qDebug() << "@@@tcp rejectBusy";
    sendDataByTcp(QJsonDocument(busyObj).toJson(QJsonDocument::Compact), ip, 28000);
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
    QString s = t.toString("hh:mm:ss");
    emit lastPing(s);
    emit serviceAlive(true);
}

void NetworkEngine::sendPings()
{
    QJsonObject obj;
    obj["type"] = "local_tcp_ping";
    //void NetworkEngine::sendDataByTcp(QByteArray data, const QString &targetIp, int port,
    //                                  bool audioCall)
    sendDataByTcp(jsonData(obj), "127.0.0.1", 28501);
    obj["type"] = "local_udp_ping";
    sendDataByUdp(jsonData(obj), "127.0.0");

}
#ifndef Q_OS_ANDROID
void NetworkEngine::processDiscovery(const QString &name, const QJsonObject & obj)
{
    if (name == m_users[0].name)
        return;
    QJsonArray ipArr = obj["ip"].toArray();
    QString  ip[3];
    for (int i =0; i< 3; i++)
        ip[i]= ipArr.at(i).toString();
    for (int i = 0; i< m_users.count(); i++)
        if (name == m_users[i].name)
        {
            for (int j = 0; j<3; j++)
                m_users[i].ip[j] = ip[j];
            m_users[i].lastPing = QDateTime::currentMSecsSinceEpoch();

            for (int j = 1; j< m_users.count(); j++)
            {
                if (i==j) continue;
                for (int k = 0; k< 3; k++)
                    if(ip[k] !="" && m_users[j].ip[k] == ip[k])
                    {
                        m_users.remove(j);
                        j--;
                        goto nextj;
                    }
            nextj:;
            }
            usersToConfig();
            saveConfig();
            return;
        }
    UserInfo u;
    u.name = name;
    for (int j = 0; j<3; j++)
        u.ip[j] = ip[j];
    u.lastPing = QDateTime::currentMSecsSinceEpoch();
    m_users.append(u);
    for (int j = 1; j< m_users.count() -1; j++)
    {
        for (int k = 0; k< 3; k++)
            if(ip[k] !="" && m_users[j].ip[k] == ip[k])
            {
                m_users.remove(j);
                j--;
                goto nextj1;
            }
    nextj1:;
    }
ret:
    usersToConfig();
    saveConfig();
}
#endif
void NetworkEngine::sendMessage(const QString &targetPeer, const QString &text) {
    if (m_users.isEmpty()) return;
    UserInfo me = m_users.at(0);
    QJsonObject obj;
    obj["type"] = "message";
    obj["name"] = me.name;
    obj["text"] = text;
    QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (targetPeer == "Все") {
        bool udpSent = false;
        if (!me.ip[0].isEmpty()) {
            udpSocket->writeDatagram(data, QHostAddress("255.255.255.255"), PORT);
            udpSent = true;
        }
        if (!me.ip[1].isEmpty()) {
            udpSocket->writeDatagram(data, QHostAddress("192.168.43.255"), PORT);
            udpSocket->writeDatagram(data, QHostAddress("192.168.137.255"), PORT);
            udpSent = true;
        }
        if (!udpSent || !me.ip[2].isEmpty()) {
            for (int i = 1; i < m_users.size(); ++i) {
                if (m_users[i].isAlive() && !m_users[i].ip[2].isEmpty()) {
                    QTcpSocket tmpSocket;
                    qDebug() << "@@@tcp connect to 28000 5";

                    tmpSocket.connectToHost(m_users[i].ip[2], PORT);
                    if (tmpSocket.waitForConnected(500)) {
                        tmpSocket.write(data);
                        tmpSocket.waitForBytesWritten(500);
                    }
                }
            }
        }
        return;
    }
    QString targetIp = "";
    for (int i = 1; i < m_users.size(); ++i) {
        if (m_users[i].name == targetPeer && m_users[i].isAlive()) {
            if (!m_users[i].ip[0].isEmpty() && !me.ip[0].isEmpty()) targetIp = m_users[i].ip[0];
            else if (!m_users[i].ip[1].isEmpty() && !me.ip[1].isEmpty()) targetIp = m_users[i].ip[1];
            else if (!m_users[i].ip[2].isEmpty() && !me.ip[2].isEmpty()) targetIp = m_users[i].ip[2];
            break;
        }
    }
    if (!targetIp.isEmpty()) {
        QTcpSocket tmpSocket;
        qDebug() << "@@@tcp connect to 28000 6";

        tmpSocket.connectToHost(targetIp, PORT);
        if (tmpSocket.waitForConnected(1000)) {
            tmpSocket.write(data);
            tmpSocket.waitForBytesWritten(500);
        }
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
    if (audioEngine->isWritingToFile())
        obj["write"] = 1;
    obj["mic_level"] = audioEngine->getMicLevel();
    obj["speaker_level"] = audioEngine->getSpeakerLevel();
    obj["port"] = port;
    obj["tcp"] =  (int) tcp;
    QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Compact);

    return data;
}

#ifndef Q_OS_ANDROID
void NetworkEngine::sendDiscovery() {
    if (m_users.isEmpty()) return;
    updateInterfaces();
    UserInfo me = m_users.at(0);
    QJsonObject obj;
    obj["type"] = "discovery";
    obj["name"] = me.name;
    obj["android"] = false;
    QJsonArray ipArr;
    for (int i=0; i< 3; i++)
        ipArr.append(me.ip[i]);
    obj["ip"] = ipArr;
    QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    qint64 nb = udpSocket->writeDatagram(data, QHostAddress("192.168.0.255"), 28001);

    nb = udpSocket->writeDatagram(data, QHostAddress("255.255.255.255"), 28001);
    nb = udpSocket->writeDatagram(data, QHostAddress("192.168.43.255"), 28001);
    nb = udpSocket->writeDatagram(data, QHostAddress("192.168.137.255"), 28001);
    nb = udpSocket->writeDatagram(data, QHostAddress("192.168.137.255"), 28001);
    //qDebug() << QTime::currentTime() << "@@@ sendDiscovery" << nb << "bytes";

}
void NetworkEngine::onRingConnection() {
    qDebug() << "NetworkEngine::onRingConnection()";
    if (ringSocket) {
        ringSocket->disconnectFromHost();
        ringSocket->deleteLater();
    }
    ringSocket = ringServer.nextPendingConnection();
    connect(ringSocket, &QTcpSocket::readyRead, this, &NetworkEngine::onReadyTcpRead);
}
void NetworkEngine::onRingRead() {
    qDebug() << "@@@NetworkEngine::onRingRead() 1";
    QTcpSocket *senderSocket = qobject_cast<QTcpSocket*>(sender());
    if (!senderSocket) return;
    QByteArray data = senderSocket->readAll();
    //QString sdata = data1;
    //QByteArray data(sdata.toUtf8());
    qDebug() << "@@@ parse NetworkEngine::onReadyTcpRead() 2" << QString(data)
             << "port=" << senderSocket->localPort();
    QString ip = senderSocket->peerAddress().toString().toLower();
    if (ip.startsWith("::ffff:"))
        ip.remove("::ffff:");
    parseIncomingSyncData(data, ip);
}
#endif

void NetworkEngine::onNewConnection() {
    if (tcpClientSocket) {
        tcpClientSocket->disconnectFromHost();
        tcpClientSocket->deleteLater();
    }
    tcpClientSocket = tcpServer->nextPendingConnection();
    QString ip = tcpClientSocket->localAddress().toString();
    if (!ip.contains(("127.0.0.1")))
        qDebug() << "@@@@tcp onNewConnection" << ip  << tcpClientSocket->localPort();
    connect(tcpClientSocket, &QTcpSocket::readyRead, this, &NetworkEngine::onReadyTcpRead);
}

void NetworkEngine::onReadyTcpRead() {
    //qDebug() << "@@@tcp NetworkEngine::onReadyTcpRead() 1";
    QTcpSocket *senderSocket = qobject_cast<QTcpSocket*>(sender());
    if (!senderSocket) return;
    QByteArray data = senderSocket->readAll();
    if (QString(data).contains(("incoming_call"))) {
        qDebug() << "@@@exc parse onReadyTcpRead() 2" << QString(data)
             << "port=" << senderSocket->localPort();
        /*QJsonObject dataObj = QJsonDocument::fromJson(data).object();
        QJsonObject obj;
        obj["type"] = "incoming_call";
        obj["name"] = dataObj["name"];
        obj["net_type"] = dataObj["net_type"];
        QJsonDocument doc(obj);
        data = doc.toJson(QJsonDocument::Compact);*/
        qDebug() << "@@@exc data=" << QString(data);
    }

    QString ip = senderSocket->peerAddress().toString().toLower();
    if (ip.startsWith("::ffff:"))
        ip.remove("::ffff:");
    parseIncomingSyncData(data, ip);
}

void NetworkEngine::onReadyUdpRead() {
    while (udpSocket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(udpSocket->pendingDatagramSize());
        QHostAddress senderHost;
        udpSocket->readDatagram(datagram.data(), datagram.size(), &senderHost);
        QString s (datagram);
        qDebug() << "@@@ parse onReadyUdpRead@@@@@@@@onReadyUdpRead" << s;
        if (!s.contains(m_users[0].name))
            parseIncomingSyncData(datagram, senderHost.toString());
    }
}
#ifdef Q_OS_ANDROID
void NetworkEngine::m_unixStartServer() {
    return;
    if (m_unixServer)
        delete m_unixServer;
    m_unixServer = new QLocalServer(this);

    // Очищаем старые привязки, чтобы файл сокета не блокировался операционной системой
    QLocalServer::removeServer("TeleLocSocketKey");

    if (m_unixServer->listen("TeleLocSocketKey")) {
        qDebug() << "@@@ [NetworkEngine] Unix-сервер УСПЕШНО ЗАПУЩЕН внутри класса!";

        // Привязываем сигнал подключения к слоту нашего класса
        connect(m_unixServer, &QLocalServer::newConnection, this, &NetworkEngine::m_unixOnNewConnection);
    } else {
        qCritical() << "@@@ [NetworkEngine] Ошибка запуска Unix-сервера:" << m_unixServer->errorString();
    }

    // Настраиваем таймер пингов на 10 секунд
    m_unixAliveTimer = new QTimer(this);
    connect(m_unixAliveTimer, &QTimer::timeout, this, &NetworkEngine::m_unixSendAlivePing);
}

void NetworkEngine::m_unixOnNewConnection() {
    // Сохраняем сокет в переменную класса, чтобы он не удалялся из памяти
    m_unixClientSocket = m_unixServer->nextPendingConnection();
    qDebug() << "@@@ [NetworkEngine] Java-служба успешно подключилась по Unix-каналу!";

    // Запускаем таймер и отправляем первый пинг немедленно
    m_unixAliveTimer->start(10000); // 10 секунд
    m_unixSendAlivePing();

    // Слушаем входящие данные (CALL:...) от службы
    connect(m_unixClientSocket, &QLocalSocket::readyRead, this, [this]() {
        if (!m_unixClientSocket) return;

        QByteArray unixData = m_unixClientSocket->readAll();
        QString unixMessage = QString::fromUtf8(unixData);
        qDebug() << "@@@ unixMessage = " << unixMessage;
        debugMsg(unixMessage);
        if (unixMessage.startsWith("CALL:")) {
            QString unixCallerName = unixMessage.mid(5);
            qDebug() << "@@@ [NetworkEngine УСПЕХ!] ПОЛУЧЕН ВХОДЯЩИЙ ЗВОНОК:" << unixCallerName;
            // Здесь ваша логика обработки звонка внутри NetworkEngine
        }
    });

    // Если служба разорвала соединение
    connect(m_unixClientSocket, &QLocalSocket::disconnected, this, [this]() {
        qWarning() << "@@@ [NetworkEngine] Служба отключилась от Unix-сокета. Остановка пингов.";
        m_unixStartServer();
        return;
        if (!m_unixClientSocket) return;

//        m_unixAliveTimer->stop();
//        m_unixClientSocket->deleteLater();
//        m_unixClientSocket = nullptr;
    });
}

void NetworkEngine::m_unixSendAlivePing() {
    if (m_unixClientSocket && m_unixClientSocket->isOpen()) {
        QString alive = firstAlive ? "FIRSTALIVE" : "ALIVE";
        m_unixClientSocket->write(alive.toUtf8());
        firstAlive = false;
        m_unixClientSocket->flush();
//        qDebug() << "@@@ [NetworkEngine] Отправлен Unix-пинг: ALIVE";
    }
}
#endif
void NetworkEngine::debugUsers(){
    qDebug() << "@@@du users=" << m_users.size() << "<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<";
    for (int i = 0; i < m_users.size(); ++i) {
        qDebug() << "@@@ User:" << m_users[i].name << "LAN:"
            << m_users[i].ip[0]
            << "AP:" << m_users[i].ip[1] << "Direct:"
                 << m_users[i].ip[2] << "Alive:" << m_users[i].isAlive();
    }
    m_users.resize(1);
    updateUsersList();
    //audioEngine->toggleEchoTest();
}

void NetworkEngine::setDeveloper(bool d)
{
    developer = d;
    //saveSettings();
}

void NetworkEngine::setRemoteControl(bool b) {
    remoteControl = b;
    if (b) {
        audioEngine->requestRemoteLevels();
    }
    else {
        audioEngine->updateLevels();
    }
}

void NetworkEngine::stopRemoteService()
{
    QJsonObject obj;
    obj["type"] = "stop_service";
    sendTCP(obj);
}
void NetworkEngine::stopService()
{
#ifdef Q_OS_ANDROID
    // Работает как из Activity, так и из самого Service
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (context.isValid()) {
        QJniObject classNameStr = QJniObject::fromString("org.qtproject.example.appTeleLoc.TeleLocService");
        QJniObject serviceClass = QJniObject::callStaticObjectMethod(
            "java/lang/Class", "forName", "(Ljava/lang/String;)Ljava/lang/Class;", classNameStr.object());

        QJniObject intent("android/content/Intent", "(Landroid/content/Context;Ljava/lang/Class;)V",
                          context.object(), serviceClass.object());
        qWarning() << "@@@StopService";
        context.callMethod<jboolean>("stopService", "(Landroid/content/Intent;)Z", intent.object());
//        context.callObjectMethod("startForegroundService",
//                                 "(Landroid/content/Intent;)Landroid/content/ComponentName;",
//                                 intent.object());
    }
#endif

}

void NetworkEngine::startService()
{
#ifdef Q_OS_ANDROID
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (context.isValid()) {
        QJniObject classNameStr = QJniObject::fromString("org.qtproject.example.appTeleLoc.TeleLocService");
        QJniObject serviceClass = QJniObject::callStaticObjectMethod(
            "java/lang/Class", "forName", "(Ljava/lang/String;)Ljava/lang/Class;", classNameStr.object());

        QJniObject intent("android/content/Intent", "(Landroid/content/Context;Ljava/lang/Class;)V",
                          context.object(), serviceClass.object());
        qWarning() << "@@@StartService";
        context.callMethod<jboolean>("stopService", "(Landroid/content/Intent;)Z", intent.object());
        context.callObjectMethod("startForegroundService",
                                         "(Landroid/content/Intent;)Landroid/content/ComponentName;",
                                         intent.object());
    }
#endif

}
void NetworkEngine::debugMsg(const QString &s)
{
    emit messageReceived("Dbg" , s);
}
void CallInfo::setState(State _state)
{
    if (state != idle && _state == idle)
        netEngine->startIdleTime = QDateTime::currentDateTime().toSecsSinceEpoch();
    state = _state;
    //qDebug() << "@@@state = " << _state;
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

void NetworkEngine::updateUsersList()
{
    readJsonConfig();
    getConfig(false);
    //qDebug()<< "@@@updateUsersList";
    //usersModel->updateAllUsers(m_users);
    usersModel->setUsers(m_users);
    discoveryPing();
}

void NetworkEngine::deleteLastCall()
{

}


bool NetworkEngine::activeNetType()
{
    return callInfo.netType;
}

void NetworkEngine::saveSettings()
{
    jsonConfig["developer"] =  developer;
    qDebug() << "@@@conf before saveSettings developer=" << developer << jsonConfig["developer"];
    saveConfig();
    qDebug() << "@@@conf saveSettings developer=" << developer;
}
void NetworkEngine::masterStartRecording()
{
    qDebug() << "@@@write Мастер нажал запись. Включаем локальный Sender и шлем команду по TCP...";

    // 1. Включаем запись у себя (мы — отправитель)
    audioEngine->setWriteToFile(true);
    // 2. Отправляем команду по TCP удалённой стороне на порт 28000
    if (callInfo.state == CallInfo::speaking){
        QJsonObject obj;
        obj["type"] = "start_audio_recording";
        sendTCP(obj);
    }
}

void NetworkEngine::masterStopRecording()
{
    qDebug() << "@@@write Мастер остановил запись. Сохраняем Sender и шлем стоп по TCP...";

    // 1. Выключаем запись у себя
    audioEngine->setWriteToFile(false);

    // 2. Отправляем стоп-команду по TCP
    QJsonObject obj;
    obj["type"] = "stop_audio_recording";
    sendTCP(obj);
}
bool NetworkEngine::isUserAndroid(const QString & name) const
{
    for (int i = 1; i < m_users.count(); i++ )
        if (m_users[i].name == name)
            return m_users[i].android;
    return true;
}

void NetworkEngine::autoAcceptCall()
{
    //return;
    qDebug() << "@@@incomingCall auto accept" << callInfo.name << callInfo.netType;
    acceptAudioCall(callInfo.name,callInfo.netType);
    //emit autoAcceptCall();
    return;

}

void NetworkEngine::closeCallDialog()
{
    setCallingState(CallInfo::idle);
    qDebug() << "@@@sound NetworkEngine::closeCallDialog() before emit";
    emit callStopped();
}
#ifdef Q_OS_ANDROID
void NetworkEngine::sendCommandToTeleLocService(int commandId, const QJsonObject & obj) {

    qDebug() << "@@@tcp send" << commandId << obj;
    switch (commandId)
    {
    case 0: {
        QJsonDocument doc(obj);
        QByteArray data = doc.toJson(QJsonDocument::Compact);
        sendDataByTcp(data,"127.0.0.1", 28501 ) ;
        break;}
    default:;
    }
}

#endif

bool UserInfo::isAlive() const {
    return true|| QDateTime::currentMSecsSinceEpoch() - lastPing < 600000;
}

bool UserInfo::isSleeping() const
{
    return  QDateTime::currentMSecsSinceEpoch() - lastPing > 20000;
}
#ifndef Q_OS_ANDROID
void NetworkEngine::updateInterfaces() {
    if (m_users.isEmpty()) return;
    m_users[0].ip[0] = "";
    m_users[0].ip[1] = "";
    m_users[0].ip[2] = "";
    QList<QHostAddress> list = QNetworkInterface::allAddresses();
    qDebug() << "@@@ Alladdreses=" << list;
    for (int i = 0; i < list.count(); i++) {
        if (!list[i].isLoopback() && list[i].protocol() == QAbstractSocket::IPv4Protocol) {
            QString ip = list[i].toString();
            qDebug() << "@@@Interface[" << i << "]=" << ip;
            if (ip.startsWith("192.168.49.")) m_users[0].ip[2] = ip;
            else if (ip.startsWith("192.168.43.") ||
                     ip.startsWith("192.168.137.") ||
                     ip.startsWith("10.")) m_users[0].ip[1] = ip;
            else if (ip.startsWith("192.168."))
                m_users[0].ip[0] = ip;
        }
    }
    m_users[0].name = getSavedName();
}

#endif
bool NetworkEngine::bindSocketToWiFi1(QTcpSocket* socket, int netType)
{
    // Защита от выхода за границы массива, если netType некорректен
    int idx = (netType >= 0 && netType < 2) ? netType : 0;

    // Получаем ваш локальный IP-адрес на даче (например, "192.168.1.34")
    QString myLocalIp = m_users[0].ip[idx];

    if (myLocalIp.isEmpty()) {
        qDebug() << "!!! [VPN-Bypass] Ошибка: Мой локальный IP-адрес пуст!";
        return false;
    }

    // abort() сбрасывает сокет в исходное состояние UnconnectedState
    socket->abort();

    // Принудительно сажаем сокет на наш Wi-Fi IP. 0 означает "выбрать любой свободный порт для отправки"
    bool bound = socket->bind(QHostAddress(myLocalIp), 0);

    if (bound) {
        qDebug() << "@@@ [VPN-Bypass] Сокет успешно привязан к локальному Wi-Fi интерфейсу:" << myLocalIp;
    } else {
        qDebug() << "@@@ [VPN-Bypass] Ошибка привязки сокета к IP:" << myLocalIp << "Ошибка:" << socket->errorString();
    }

    return bound;
}
bool NetworkEngine::bindSocketToWiFi(QAbstractSocket* socket, int netType)
{
    return true;
#ifdef Q_OS_ANDROID
    socket->abort(); // Сбрасываем сокет в исходное состояние

    // Форсируем создание системного сокета внутри ОС, чтобы получить его дескриптор
    // Для этого временно переводим сокет в режим привязки к Any
     int idx = (netType >= 0 && netType < 3) ? netType : 0;
    QString myLocalIp = m_users[0].ip[idx];

    socket->abort();
    bool bound = socket->bind(QHostAddress(myLocalIp), 0);

    qintptr socketFd = socket->socketDescriptor();
    if (socketFd != -1) {
        qDebug() << "@@@ [VPN-Bypass] Передаем дескриптор сокета" << socketFd << "в Java для защиты.";

        // Отправляем команду в Java-службу.
        // Допустим, команда ID = 10 — это команда "защитить сокет"

        return true;
    }

    qWarning() << "!!! [VPN-Bypass] Не удалось получить дескриптор сокета";
    return false;
#endif
}
#ifdef Q_OS_ANDROID
void NetworkEngine::bindCppProcessToWiFi() {
    qDebug() << "@@@ [C++] Запуск принудительного обхода VPN для C++ процесса...";

    // 1. Получаем ConnectivityManager
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    QJniObject connManager = context.callObjectMethod(
        "getSystemService",
        "(Ljava/lang/String;)Ljava/lang/Object;",
        QJniObject::fromString("connectivity").object()
        );

    if (!connManager.isValid()) {
        qWarning() << "!!! [C++] Не удалось получить ConnectivityManager";
        return;
    }

    // 2. Получаем список всех активных сетей в системе
    QJniObject networks = connManager.callObjectMethod("getAllNetworks", "()[Landroid/net/Network;");
    if (!networks.isValid()) return;

    QJniEnvironment env;
    jobjectArray netArray = static_cast<jobjectArray>(networks.object());
    jsize length = env->GetArrayLength(netArray);

    for (jsize i = 0; i < length; ++i) {
        jobject netObj = env->GetObjectArrayElement(netArray, i);
        QJniObject network(netObj);

        // 3. Проверяем возможности каждой сети (нам нужен TRANSPORT_WIFI = 1)
        QJniObject caps = connManager.callObjectMethod(
            "getNetworkCapabilities",
            "(Landroid/net/Network;)Landroid/net/NetworkCapabilities;",
            network.object()
            );

        if (caps.isValid() && caps.callMethod<jboolean>("hasTransport", "(I)Z", 1 /* TRANSPORT_WIFI */)) {
            // 4. Ура, нашли Wi-Fi сеть! Привязываем к ней весь C++ процесс
            jboolean success = connManager.callMethod<jboolean>(
                "bindProcessToNetwork",
                "(Landroid/net/Network;)Z",
                network.object()
                );

            if (success) {
                qDebug() << "@@@ [C++] УСПЕХ! Весь C++ процесс успешно переключен на физический Wi-Fi в обход VPN.";
            } else {
                qWarning() << "!!! [C++] Попытка bindProcessToNetwork вернула false.";
            }
            break;
        }
    }
}
#endif
void saveConfig()
{
    QFile writeFile(configName());
    if (writeFile.open(QIODevice::WriteOnly)) {
        QJsonDocument doc(jsonConfig);
        writeFile.write(doc.toJson(QJsonDocument::Compact));
        writeFile.close();
    }

}
void saveConfig(const QString & parm,const QJsonObject& obj)
{
    jsonConfig[parm] = obj;
    saveConfig();
}

void debugConfig()
{
    QByteArray data = QJsonDocument(jsonConfig).toJson(QJsonDocument::Indented) + "\n";
    qDebug().noquote() << "@@@conf" << QString(data);
}

void openAppSystemSettings()
{
#ifdef Q_OS_ANDROID
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid())
        return;

    // 1. Получаем имя пакета ("org.qtproject.example.appTeleLoc")
    QJniObject packageName = context.callObjectMethod(
        "getPackageName", "()Ljava/lang/String;");

    // 2. Формируем URI "package:org.qtproject.example.appTeleLoc"
    QJniObject uri = QJniObject::callStaticObjectMethod(
        "android/net/Uri", "fromParts",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Landroid/net/Uri;",
        QJniObject::fromString("package").object(),
        packageName.object(),
        nullptr);

    // 3. Открываем экран системных настроек приложения (App Info)
    QJniObject actionStr = QJniObject::getStaticObjectField(
        "android/provider/Settings",
        "ACTION_APPLICATION_DETAILS_SETTINGS",
        "Ljava/lang/String;");

    QJniObject intent("android/content/Intent",
                      "(Ljava/lang/String;Landroid/net/Uri;)V",
                      actionStr.object(),
                      uri.object());

    jint flagNewTask = QJniObject::getStaticField<jint>(
        "android/content/Intent", "FLAG_ACTIVITY_NEW_TASK");
    intent.callObjectMethod("addFlags", "(I)Landroid/content/Intent;", flagNewTask);

    context.callMethod<void>("startActivity", "(Landroid/content/Intent;)V", intent.object());
#endif
}
