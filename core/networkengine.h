#ifndef NETWORKENGINE_H
#define NETWORKENGINE_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QTcpSocket>
#include <QTcpServer>
#include <QUdpSocket>
#include <QTimer>
#include <QAbstractListModel>
#include <QDateTime>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include "audioengine.h"

#define NEWUSER "НЕКТО"

struct UserInfo {
    QString name;
    QString ip[3] = {"", "", ""};
    qint64 lastPing = 0;
    qint64 longPing = 0;
    qint64 TcpPing = 0;
    qint64 udpPing = 0;
    bool android = false;

    bool isAlive() const;
    bool isSleeping() const;
};

struct CallInfo {
    enum State { idle, inCalling, outCalling, speaking };
    QString name, ip, type;
    int netType = -1;
    qint64 time = 0;
    State state = idle;
    bool useOpus = true;
    int micLevel = 50;
    int speakerLevel = 50;
    int attempts = 0;

    void setState(State _state);
    bool busy() const { return state != idle; }
};

void readJsonConfig();
QString configName();
void saveConfig();
void saveConfig(const QString &parm, const QJsonObject &obj);
inline QByteArray jsonData(const QJsonObject &obj) { return QJsonDocument(obj).toJson(QJsonDocument::Compact); }
void debugConfig();

class NetworkEngine;
class UsersModel;

extern bool developer;
extern bool isTablet;
extern NetworkEngine *netEngine;
extern bool remoteControl;
extern QJsonObject jsonConfig;

class NetworkEngine : public QObject
{
    Q_OBJECT
public:
    explicit NetworkEngine(QGuiApplication *_app, QObject *parent = nullptr);
    ~NetworkEngine();

    Q_INVOKABLE bool isNetTypeAvailable(int netType);
    Q_INVOKABLE void startAudioCall(const QString &targetPeerName, int netType);
    Q_INVOKABLE void acceptAudioCall(const QString &targetPeerName, int netType);
    Q_INVOKABLE void stopAudioCall(bool send = true);
    Q_INVOKABLE void sendMessage(const QString &targetPeer, const QString &text);
    Q_INVOKABLE QString getSavedName();
    Q_INVOKABLE void saveName(const QString &name, bool _developer);
    Q_INVOKABLE QStringList getUsers(int netType);
    Q_INVOKABLE void debugUsers();
    Q_INVOKABLE void setDeveloper(bool d);
    Q_INVOKABLE bool getDeveloper() { return developer; }
    Q_INVOKABLE void setRemoteControl(bool b);
    Q_INVOKABLE void stopRemoteService();
    Q_INVOKABLE bool activeNetType();
    Q_INVOKABLE bool isCallIdle() const { return callInfo.state == CallInfo::idle; }
    Q_INVOKABLE void saveSettings();
    Q_INVOKABLE bool isCallCalling() const {
        return callInfo.state == CallInfo::inCalling || callInfo.state == CallInfo::outCalling;
    }
    Q_INVOKABLE bool isCallSpeaking() const { return callInfo.state == CallInfo::speaking; }
    Q_INVOKABLE bool isDeveloper() { return developer; }
    Q_INVOKABLE bool devIsTablet() { return isTablet; }
    Q_INVOKABLE void masterStartRecording();
    Q_INVOKABLE void masterStopRecording();
    Q_INVOKABLE QString getMyIp(int);
    Q_INVOKABLE void setRemoteMicLevel(int level);
    Q_INVOKABLE void connectWifiDirect();
    void setRemoteSpeakerLevel(int level);
    void sendCtrlUdp(const QJsonObject &obj, const QString &targetIp = QString(), int repeat = 1);

    void handleVoipWakeup(const QString &callerName);
    void parseIncomingSyncData(const QByteArray &data, const QString &senderIpStr);
    void debugMsg(const QString &s);
    void unpressCallButtons();
    QByteArray getCallData(int netType, int port, bool tcp);
    void sendTCP(const QJsonObject &obj);
    void setUsersModel(UsersModel *_model) { usersModel = _model; }
    void incomingCall();
    bool isUserAndroid(const QString &name) const;
    void autoAcceptCall();
    void closeCallDialog();
    void sendDataByTcp(QByteArray data, const QString &targetIp, int port, bool audioCall = false, bool warn = true);
    void sendDataByUdp(const QByteArray &data, const QString &targetIp);
    void synchronizeConfig();
    void checkConnection();

    CallInfo callInfo;
    AudioEngine *audioEngine = nullptr;
    UsersModel *usersModel = nullptr;
    int startIdleTime = 0;

signals:
    void peerListChanged();
    void messageReceived(const QString &fromIp, const QString &message);
    void incomingCall(const QString &peerName, int netType);
    void callAccepted();
    void callStopped();
    void callPressed(int _netType);
    void micVolumeUpdated(int volume);
    void netVolumeUpdated(int volume);
    void usersModelChanged();
    void setActiveNetType(int _netType);
    void setCallState(int st);
    void lastPing(const QString &);
    void serviceAlive(bool);
    void showTcpErr(const QString &s);
    void showLocalTcpPing(const QString &);
    void myIpsChanged();
private slots:
    void onNewConnection();
    void onReadyTcpRead();
    void onReadyUdpRead();
    void onRingConnection();
    void onRingRead();
    void sendDiscovery();
    void onReadyCtrlUdpRead();
    void onReadyP2pUdpRead();
private:
    // --- Платформенные методы (реализуются в networkengine_android.cpp / networkengine_desktop.cpp) ---
    void initPlatformNetwork();
    void onPlatformAppActive();
    void onPlatformTimerTick();
    void savePlatformName(const QString &name);
    void onPlatformDiscovery(const QString &name, const QJsonObject &obj);
    void onPlatformIncomingCallCleanup();
    bool defaultIsAndroidUser() const;
    void bindCppProcessToWiFi();
    void stopService();
    void startService();
    void sendCommandToTeleLocService(int commandId, const QJsonObject &obj);
    void updateInterfaces();
    void processDiscovery(const QString &name, const QJsonObject &obj);

    // --- Общая логика ---
    void getConfig(bool readAll);
    void savePeersToConfig();
    void rejectBusy(const QString &targetPeerName, int netType);
    void setCallingState(CallInfo::State);
    void discoveryPing();
    void sendPings();
    QString getIpByName(const QString &name, int netType, int *port = nullptr);
    void sendCallByTcp(const QString &ip, int netType, int port);
    void setNetType(int _netType);
    void updateUsersList();
    bool bindSocketToWiFi(QAbstractSocket *socket, int netType);
    void tickWifiDirectP2p();
    QTcpServer *tcpServer = nullptr;
    QTcpSocket *tcpClientSocket = nullptr;
    QUdpSocket *udpSocket = nullptr;
    QTcpServer ringServer;
    QTcpSocket *ringSocket = nullptr;

    QList<UserInfo> m_users;
    const int PORT = 28000;
    bool pendingCall = false;
    qint64 lastReadConfigTime = 0;
    qint64 lastPingTime = 0;
    QTimer timer20;
    int maxCallAttempts = 2;
    QGuiApplication *app = nullptr;
    QUdpSocket *ctrlUdpSocket = nullptr;
    const quint16 CTRL_UDP_PORT = 28003;
    quint32 m_ctrlMsgSeq = 0;
    QString m_lastCtrlSender;
    quint32 m_lastCtrlMsgId = 0;
    QString m_lastP2pIp;
    QUdpSocket *p2pUdpSocket = nullptr;
    const quint16 P2P_UDP_PORT = 45454;
};

class UsersModel : public QAbstractListModel
{
    Q_OBJECT
public:
    enum UserRoles {
        NameRole = Qt::UserRole + 1,
        IpLocalRole,
        IpSpotRole,
        IpDirectRole,
        IsAliveRole,
        LastPingRole
    };

    explicit UsersModel(QObject *parent) : QAbstractListModel(parent)
    {
        netEngine = qobject_cast<NetworkEngine *>(parent);
    }

    void setUsers(const QList<UserInfo> &users) {
        beginResetModel();
        m_users = users.mid(1, 1000);
        endResetModel();
    }

    QString lastPingTime(qint64 t) const {
        QDateTime dt;
        dt.setMSecsSinceEpoch(t);
        return dt.toString("hh:mm:ss dd.MM");
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        if (parent.isValid()) return 0;
        return m_users.size();
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() >= m_users.size()) return QVariant();
        const auto &user = m_users[index.row()];
        switch (role) {
        case NameRole:     return user.name;
        case IpLocalRole:  return user.ip[0];
        case IpSpotRole:   return user.ip[1];
        case IpDirectRole: return user.ip[2];
        case IsAliveRole:  return user.isAlive();
        case LastPingRole: return lastPingTime(user.lastPing);
        default:           return QVariant();
        }
    }

    void updateAllUsers(const QList<UserInfo> &newUsers) {
        beginResetModel();
        m_users = newUsers;
        endResetModel();
    }

protected:
    QHash<int, QByteArray> roleNames() const override {
        QHash<int, QByteArray> roles;
        roles[NameRole]     = "userName";
        roles[IpLocalRole]  = "ipLocal";
        roles[IpSpotRole]   = "ipSpot";
        roles[IpDirectRole] = "ipDirect";
        roles[IsAliveRole]  = "isAlive";
        roles[LastPingRole] = "lastPing";
        return roles;
    }

private:
    QList<UserInfo> m_users;
    NetworkEngine *netEngine = nullptr;
};

#endif // NETWORKENGINE_H
