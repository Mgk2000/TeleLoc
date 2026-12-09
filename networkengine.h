#ifndef NETWORKENGINE_H
#define NETWORKENGINE_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QTcpSocket>
#include <QTcpServer>
#include <QUdpSocket>
#include <QSoundEffect>
#include <QUrl>
#include <QTimer>
#include <QAbstractListModel>
#include <QDateTime>
#include <QGuiApplication>
#include <QJsonDocument>
#include "audioengine.h"
class QLocalServer;
class QLocalSocket;
#define NEWUSER "НЕКТО"
struct UserInfo {
    QString name;
    QString ip[3] = {"","",""};
    qint64 lastPing = 0;
    qint64 longPing = 0;
    qint64 TcpPing = 0;
    qint64 udpPing = 0;
    bool android =
#ifdef Q_OS_ANDROID
        true;
#else
        false;
#endif
    bool isAlive () const;
    bool isSleeping() const;
};
struct CallInfo {
    enum State {idle, inCalling, outCalling, speaking};
    QString name, ip, type;
    int netType;
    qint64 time;
    State state = idle;
    bool useOpus = true;
    int micLevel, speakerLevel;
    void setState(State _state);
    bool busy() const {
        return state != idle;
    }
    int attempts;
};
void readJsonConfig();
QString configName();
class NetworkEngine;
extern bool developer;
extern bool isTablet;
extern NetworkEngine * netEngine;
extern bool remoteControl;
extern QJsonObject jsonConfig;
void saveConfig();
void saveConfig(const QJsonObject& obj);
inline QByteArray jsonData(const QJsonObject & obj) {return QJsonDocument(obj).toJson(QJsonDocument::Compact);}
void debugConfig();
class UsersModel;
class NetworkEngine : public QObject
{
    Q_OBJECT
public:
    explicit NetworkEngine(QGuiApplication * _app , QObject *parent = nullptr);
    ~NetworkEngine();

    Q_INVOKABLE bool isNetTypeAvailable(int netType);
    Q_INVOKABLE void startAudioCall(const QString &targetPeerName, int netType);
    Q_INVOKABLE void acceptAudioCall(const QString &targetPeerName, int netType);
    Q_INVOKABLE void stopAudioCall(bool seend = true);
    Q_INVOKABLE void sendMessage(const QString &targetPeer, const QString &text);
    Q_INVOKABLE QString getSavedName();
    Q_INVOKABLE void saveName(const QString &name, bool _developer);
    Q_INVOKABLE QStringList getUsers(int netType);
    Q_INVOKABLE void debugUsers();
    Q_INVOKABLE void setDeveloper (bool d);
    Q_INVOKABLE bool getDeveloper () {return developer;}
    Q_INVOKABLE void setRemoteControl (bool b);
    Q_INVOKABLE void stopRemoteService ();
    void handleVoipWakeup(const QString &callerName);
    void parseIncomingSyncData(const QByteArray &data, const QString &senderIpStr);
    //QList<UserInfo> loadPeersFromConfig();
    void debugMsg(const QString& s);
    void unpressCallButtons();
    void pressCallButon(int _netType);
    Q_INVOKABLE bool activeNetType();
    Q_INVOKABLE bool isCallIdle () const {return callInfo.state == CallInfo::idle;}
    Q_INVOKABLE void saveSettings();
    Q_INVOKABLE bool isCallCalling () const
        {return callInfo.state == CallInfo::inCalling ||
                 callInfo.state == CallInfo::outCalling;}
    Q_INVOKABLE bool isCallSpeaking () const {return callInfo.state == CallInfo::speaking;}
    Q_INVOKABLE bool isDeveloper() {return developer;}
    Q_INVOKABLE bool devIsTablet() {return isTablet;}
    CallInfo callInfo;
    AudioEngine *audioEngine;
    UsersModel* usersModel;

    QByteArray getCallData(int netType, int port, bool tcp);
    Q_INVOKABLE void masterStartRecording();
    Q_INVOKABLE void masterStopRecording();
    Q_INVOKABLE QString getMyIp();

    void sendTCP(const QJsonObject &obj);
    void setUsersModel(UsersModel* _model)
        {usersModel = _model;}
    void incomingCall();
    bool isUserAndroid(const QString &name) const;
    void autoAcceptCall();
    void closeCallDialog();
    void sendDataByTcp( QByteArray data, const QString &targetIp, int port, bool audioCall = false, bool warn = true);
    void setRemoteMicLevel (int level);
    void setRemoteSpeakerLevel(int level);
    void synchronizeConfig();
    void checkConnection();
    int startIdleTime;

    void sendDataByUdp(const QByteArray &data, const QString &targetIp);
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
//    void autoAcceptCall();
    void lastPing(const QString&);
    void serviceAlive(bool);
    void showTcpErr(const QString &s);
    void showLocalTcpPing(const QString&);
private slots:
    void onNewConnection();
    void onReadyTcpRead();
    void onReadyUdpRead();
#ifndef Q_OS_ANDROID
    void onRingConnection();
    void onRingRead();

    void sendDiscovery();
    void updateInterfaces();
#else
    void m_unixOnNewConnection();
    void m_unixSendAlivePing();

#endif
private:
    void getConfig(bool readAll);
    void savePeersToConfig();
    QTcpServer *tcpServer;
    //QTcpSocket *tcpSocket;
    QTcpSocket *tcpClientSocket;
    QUdpSocket *udpSocket;

    QList<UserInfo> m_users;
    const int PORT = 28000;

    bool pendingCall = false;
    void reject(const QString & ip);
    void rejectBusy(const QString &targetPeerName, int netType);
    qint64 lastReadConfigTime = 0, lastPingTime = 0;
    void setCallingState(CallInfo::State);
    void discoveryPing();

    void sendPings();
    QTimer timer20;
    int maxCallAttempts  = 2;
    void bindCppProcessToWiFi();

#ifdef Q_OS_ANDROID
    QLocalServer* m_unixServer = 0;
    QLocalSocket* m_unixClientSocket;
    void m_unixStartServer();
    void unixSendAlivePing();
    bool firstAlive = true;
    void sendCommandToTeleLocService(int commandId, const QJsonObject & obj);
#else
    QTcpServer ringServer;
    QTcpSocket *ringSocket = 0;
    void processDiscovery(const QString & name, const QJsonObject & obj);
#endif
    QTimer* m_unixAliveTimer;

    void sendCall(const QString&, int);
    QString myIp(int netType) const {
        if (m_users.isEmpty() || m_users[0].name.isEmpty())
            return "";
        else
            return m_users[0].ip[netType];
    }
    QString getIpByName(const QString & mame, int netType, int * port = 0);

    void sendCallByTcp(const QString &ip, int netType, int port);
    void setNetType(int _netType);
    void updateUsersList();
    void deleteLastCall();
    bool bindSocketToWiFi1(QTcpSocket *socket, int netType);
    bool bindSocketToWiFi(QAbstractSocket *socket, int netType);
    void stopService();
    void startService();
    QGuiApplication *app;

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
        netEngine = (NetworkEngine*) parent;
    }

    // Метод для заполнения модели вашими данными
    void setUsers(const QList<UserInfo> &users) {
    //    for (int i =0; i< users.count(); i++)
    //        qDebug() << "@@@setUsers " << i << users[i].name;
        beginResetModel();
        m_users = users.mid(1, 1000);
        endResetModel();
    }
    QString lastPingTime(qint64 t) const {
        QDateTime dt;
        dt.setMSecsSinceEpoch(t);
        return dt.toString("hh:mm:ss dd.MM");
    }
    // Обязательные методы для переопределения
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
    void updateAllUsers(const QList<UserInfo>& newUsers) {
        // 1. Сообщаем QML, что модель начинает полную перезагрузку
        beginResetModel();

        // 2. Меняем данные внутри вашей модели
        m_users = newUsers;

        // 3. Сообщаем QML, что обновление завершено.
        // В этот же миг ListView в QML полностью и мгновенно перерисуется!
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
        roles[LastPingRole]  = "lastPing";
        return roles;
    }

private:
    QList<UserInfo> m_users;
    NetworkEngine * netEngine;

};
#endif // NETWORKENGINE_H
