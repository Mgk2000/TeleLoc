#include "networkengine.h"
#include <QStandardPaths>
#include <QNetworkInterface>
#include <QJsonArray>

QString configName()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/teleloc.conf";
}

void NetworkEngine::initPlatformNetwork()
{
    udpSocket = new QUdpSocket(this);
    if (udpSocket->bind(QHostAddress::AnyIPv4, 28001, QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        connect(udpSocket, &QUdpSocket::readyRead, this, &NetworkEngine::onReadyUdpRead);
    }
    connect(&ringServer, &QTcpServer::newConnection, this, &NetworkEngine::onRingConnection);
    ringServer.listen(QHostAddress::Any, 28501);

    QTimer *discoveryTimer = new QTimer(this);
    connect(discoveryTimer, &QTimer::timeout, this, &NetworkEngine::sendDiscovery);
    discoveryTimer->start(10000);
}

void NetworkEngine::onPlatformAppActive() {}
void NetworkEngine::onPlatformTimerTick() {}

void NetworkEngine::savePlatformName(const QString &name)
{
    Q_UNUSED(name);
    savePeersToConfig();
}

void NetworkEngine::onPlatformDiscovery(const QString &name, const QJsonObject &obj)
{
    processDiscovery(name, obj);
}

void NetworkEngine::onPlatformIncomingCallCleanup()
{
    jsonConfig.remove("lastCall");
    saveConfig();
}

bool NetworkEngine::defaultIsAndroidUser() const
{
    return false;
}

void NetworkEngine::updateInterfaces()
{
    if (m_users.isEmpty()) return;
    m_users[0].ip[0] = "";
    m_users[0].ip[1] = "";
    m_users[0].ip[2] = "";

    for (const QHostAddress &addr : QNetworkInterface::allAddresses()) {
        if (!addr.isLoopback() && addr.protocol() == QAbstractSocket::IPv4Protocol) {
            QString ip = addr.toString();
            if (ip.startsWith("192.168.49.")) m_users[0].ip[2] = ip;
            else if (ip.startsWith("192.168.43.") || ip.startsWith("192.168.137.") || ip.startsWith("10.")) m_users[0].ip[1] = ip;
            else if (ip.startsWith("192.168.")) m_users[0].ip[0] = ip;
        }
    }
    m_users[0].name = getSavedName();
}

void NetworkEngine::sendDiscovery()
{
    if (m_users.isEmpty() || !udpSocket) return;
    updateInterfaces();
    UserInfo me = m_users.at(0);

    QJsonObject obj;
    obj["type"] = "discovery";
    obj["name"] = me.name;
    obj["android"] = false;
    QJsonArray ipArr = { me.ip[0], me.ip[1], me.ip[2] };
    obj["ip"] = ipArr;

    QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    udpSocket->writeDatagram(data, QHostAddress("255.255.255.255"), 28001);
    udpSocket->writeDatagram(data, QHostAddress("192.168.43.255"), 28001);
    udpSocket->writeDatagram(data, QHostAddress("192.168.137.255"), 28001);
}

void NetworkEngine::processDiscovery(const QString &name, const QJsonObject &obj)
{
    if (m_users.isEmpty() || name == m_users[0].name) return;
    QJsonArray ipArr = obj["ip"].toArray();
    QString ip[3] = { ipArr.at(0).toString(), ipArr.at(1).toString(), ipArr.at(2).toString() };

    for (int i = 1; i < m_users.count(); i++) {
        if (name == m_users[i].name) {
            for (int j = 0; j < 3; j++) m_users[i].ip[j] = ip[j];
            m_users[i].lastPing = QDateTime::currentMSecsSinceEpoch();
            savePeersToConfig();
            return;
        }
    }

    UserInfo u;
    u.name = name;
    for (int j = 0; j < 3; j++) u.ip[j] = ip[j];
    u.lastPing = QDateTime::currentMSecsSinceEpoch();
    m_users.append(u);
    savePeersToConfig();
}

void NetworkEngine::onRingConnection()
{
    if (ringSocket) {
        ringSocket->disconnectFromHost();
        ringSocket->deleteLater();
    }
    ringSocket = ringServer.nextPendingConnection();
    connect(ringSocket, &QTcpSocket::readyRead, this, &NetworkEngine::onReadyTcpRead);
}

void NetworkEngine::onRingRead()
{
    QTcpSocket *senderSocket = qobject_cast<QTcpSocket *>(sender());
    if (!senderSocket) return;
    QByteArray data = senderSocket->readAll();
    QString ip = senderSocket->peerAddress().toString().toLower();
    if (ip.startsWith("::ffff:")) ip.remove("::ffff:");
    parseIncomingSyncData(data, ip);
}

// Заглушки Android-методов
void NetworkEngine::bindCppProcessToWiFi() {}
void NetworkEngine::stopService() {}
void NetworkEngine::startService() {}
void NetworkEngine::sendCommandToTeleLocService(int, const QJsonObject &) {}
