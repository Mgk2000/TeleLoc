#include "networkengine.h"
#include <QJniObject>
#include <QJniEnvironment>
#include <QtCore/qnativeinterface.h>

QString configName()
{
    return "/data/user_de/0/org.qtproject.example.appTeleLoc/files/teleloc.conf";
}

static QJniObject s_p2pMulticastLock;

static void acquireCppMulticastLock()
{
    if (s_p2pMulticastLock.isValid()) return;
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) return;

    QJniObject wifiManager = context.callObjectMethod(
        "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;",
        QJniObject::fromString("wifi").object());
    if (!wifiManager.isValid()) return;

    QJniObject lock = wifiManager.callObjectMethod(
        "createMulticastLock", "(Ljava/lang/String;)Landroid/net/wifi/WifiManager$MulticastLock;",
        QJniObject::fromString("TeleLocCppMulticastLock").object());
    if (lock.isValid()) {
        lock.callMethod<void>("setReferenceCounted", "(Z)V", false);
        lock.callMethod<void>("acquire", "()V");
        s_p2pMulticastLock = lock;
    }
}

void NetworkEngine::initPlatformNetwork()
{
    acquireCppMulticastLock();
    bindCppProcessToWiFi();
}

void NetworkEngine::onPlatformAppActive()
{
    bindCppProcessToWiFi();
}

void NetworkEngine::onPlatformTimerTick()
{
    bindCppProcessToWiFi();
}

void NetworkEngine::savePlatformName(const QString &name)
{
    m_users[0].name = name;
    QJsonObject obj;
    obj["type"] = "set_name";
    obj["name"] = name;
    saveConfig();
    sendCommandToTeleLocService(0, obj);
}

void NetworkEngine::onPlatformDiscovery(const QString &name, const QJsonObject &obj)
{
    Q_UNUSED(name);
    Q_UNUSED(obj);
    // На Android discovery обрабатывается Java-службой TeleLocService
}

void NetworkEngine::onPlatformIncomingCallCleanup()
{
    // На Android lastCall очищается через getConfig(true)
}

bool NetworkEngine::defaultIsAndroidUser() const
{
    return true;
}

void NetworkEngine::sendCommandToTeleLocService(int commandId, const QJsonObject &obj)
{
    if (commandId == 0) {
        QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        sendDataByTcp(data, "127.0.0.1", 28501, false, true);
    }
}

void NetworkEngine::stopService()
{
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) return;

    QJniObject classNameStr = QJniObject::fromString("org.qtproject.example.appTeleLoc.TeleLocService");
    QJniObject serviceClass = QJniObject::callStaticObjectMethod(
        "java/lang/Class", "forName", "(Ljava/lang/String;)Ljava/lang/Class;", classNameStr.object());
    QJniObject intent("android/content/Intent", "(Landroid/content/Context;Ljava/lang/Class;)V",
                      context.object(), serviceClass.object());
    context.callMethod<jboolean>("stopService", "(Landroid/content/Intent;)Z", intent.object());
}

void NetworkEngine::startService()
{
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) return;

    QJniObject classNameStr = QJniObject::fromString("org.qtproject.example.appTeleLoc.TeleLocService");
    QJniObject serviceClass = QJniObject::callStaticObjectMethod(
        "java/lang/Class", "forName", "(Ljava/lang/String;)Ljava/lang/Class;", classNameStr.object());
    QJniObject intent("android/content/Intent", "(Landroid/content/Context;Ljava/lang/Class;)V",
                      context.object(), serviceClass.object());
    context.callMethod<jboolean>("stopService", "(Landroid/content/Intent;)Z", intent.object());
    context.callObjectMethod("startForegroundService",
                             "(Landroid/content/Intent;)Landroid/content/ComponentName;",
                             intent.object());
}

void NetworkEngine::bindCppProcessToWiFi()
{
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) return;

    QJniObject connManager = context.callObjectMethod(
        "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;",
        QJniObject::fromString("connectivity").object());
    if (!connManager.isValid()) return;
    if (!m_users.isEmpty() && !m_users[0].ip[2].isEmpty()) {
        connManager.callMethod<jboolean>("bindProcessToNetwork", "(Landroid/net/Network;)Z", nullptr);
        return;
    }

    QJniObject networks = connManager.callObjectMethod("getAllNetworks", "()[Landroid/net/Network;");
    if (!networks.isValid()) return;

    QJniEnvironment env;
    jobjectArray netArray = static_cast<jobjectArray>(networks.object());
    jsize length = env->GetArrayLength(netArray);

    bool wifiFound = false;
    for (jsize i = 0; i < length; ++i) {
        jobject netObj = env->GetObjectArrayElement(netArray, i);
        QJniObject network(netObj);
        QJniObject caps = connManager.callObjectMethod(
            "getNetworkCapabilities", "(Landroid/net/Network;)Landroid/net/NetworkCapabilities;", network.object());

        if (caps.isValid() && caps.callMethod<jboolean>("hasTransport", "(I)Z", 1)) {
            connManager.callMethod<jboolean>("bindProcessToNetwork", "(Landroid/net/Network;)Z", network.object());
            wifiFound = true;
            env->DeleteLocalRef(netObj);
            break;
        }
        env->DeleteLocalRef(netObj);
    }

    if (!wifiFound) {
        connManager.callMethod<jboolean>("bindProcessToNetwork", "(Landroid/net/Network;)Z", nullptr);
    }
}

// Заглушки десктопных слотов, объявленных в Q_OBJECT
void NetworkEngine::onRingConnection() {}
void NetworkEngine::onRingRead() {}
void NetworkEngine::sendDiscovery() {}
void NetworkEngine::updateInterfaces() {}
void NetworkEngine::processDiscovery(const QString &, const QJsonObject &) {}
