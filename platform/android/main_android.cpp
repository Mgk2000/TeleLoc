#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QCoreApplication>
#include <QTimer>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QJniObject>
#include <QtCore/qnativeinterface.h>
#include <QtCore/private/qandroidextras_p.h>
#include <unistd.h>
#include "networkengine.h"

static void applyOrientationBasedOnDeviceType()
{
    QJniObject activity = QJniObject::callStaticObjectMethod(
        "org/qtproject/qt/android/QtNative", "activity", "()Landroid/app/Activity;");
    if (!activity.isValid()) return;

    QJniObject resources = activity.callObjectMethod("getResources", "()Landroid/content/res/Resources;");
    QJniObject configuration = resources.callObjectMethod("getConfiguration", "()Landroid/content/res/Configuration;");
    jint smallestScreenWidthDp = configuration.getField<jint>("smallestScreenWidthDp");

    isTablet = (smallestScreenWidthDp >= 600);
    if (!isTablet) {
        activity.callMethod<void>("setRequestedOrientation", "(I)V", 1);
    }
}

static void requestIgnoreBatteryOptimizations()
{
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) return;

    QJniObject packageName = context.callObjectMethod("getPackageName", "()Ljava/lang/String;");
    QJniObject powerServiceStr = QJniObject::getStaticObjectField(
        "android/content/Context", "POWER_SERVICE", "Ljava/lang/String;");
    QJniObject powerManager = context.callObjectMethod(
        "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", powerServiceStr.object());

    if (powerManager.isValid()) {
        jboolean isIgnoring = powerManager.callMethod<jboolean>(
            "isIgnoringBatteryOptimizations", "(Ljava/lang/String;)Z", packageName.object());
        if (isIgnoring) return;
    }

    QJniObject uriStr = QJniObject::fromString("package:" + packageName.toString());
    QJniObject uri = QJniObject::callStaticObjectMethod(
        "android/net/Uri", "parse", "(Ljava/lang/String;)Landroid/net/Uri;", uriStr.object());
    QJniObject actionStr = QJniObject::getStaticObjectField(
        "android/provider/Settings", "ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS", "Ljava/lang/String;");

    QJniObject intent("android/content/Intent", "(Ljava/lang/String;Landroid/net/Uri;)V",
                      actionStr.object(), uri.object());
    jint flagNewTask = QJniObject::getStaticField<jint>("android/content/Intent", "FLAG_ACTIVITY_NEW_TASK");
    intent.callObjectMethod("addFlags", "(I)Landroid/content/Intent;", flagNewTask);
    context.callMethod<void>("startActivity", "(Landroid/content/Intent;)V", intent.object());
}
class IdleShutdownFilter : public QObject
{
public:
    IdleShutdownFilter(NetworkEngine *net, QObject *parent = nullptr)
        : QObject(parent), m_net(net)
    {
        m_lastActivitySec = QDateTime::currentSecsSinceEpoch();

        QTimer *checkTimer = new QTimer(this);
        checkTimer->setInterval(60 * 1000); // Проверяем раз в минуту
        connect(checkTimer, &QTimer::timeout, this, [this]() {
            if (!m_net) return;

            // Если идёт звонок или вызов — сбрасываем таймер бездействия
            if (!m_net->isCallIdle()) {
                m_lastActivitySec = QDateTime::currentSecsSinceEpoch();
                return;
            }

            qint64 idleSec = QDateTime::currentSecsSinceEpoch() - m_lastActivitySec;
            if (idleSec >= 3600) { // 3600 секунд = 1 час бездействия
                qWarning() << "@@@ [IdleShutdown] 1 час бездействия — штатно гасим UI-процесс (служба остаётся работать)";
                std::_Exit(0);
            }
        });
        checkTimer->start();
    }

protected:
    bool eventFilter(QObject *obj, QEvent *event) override
    {
        switch (event->type()) {
        case QEvent::TouchBegin:
        case QEvent::TouchUpdate:
        case QEvent::MouseButtonPress:
        case QEvent::KeyPress:
        case QEvent::ApplicationActivate:
            m_lastActivitySec = QDateTime::currentSecsSinceEpoch();
            break;
        default:
            break;
        }
        return QObject::eventFilter(obj, event);
    }

private:
    NetworkEngine *m_net = nullptr;
    qint64 m_lastActivitySec = 0;
};

int main(int argc, char *argv[])
{
    qputenv("QT_LOGGING_RULES", "qt.accessibility*=false");
    qputenv("QT_ANDROID_DISABLE_ACCESSIBILITY", "1");
    qputenv("QSG_RHI_BACKEND", "opengl");

    QGuiApplication app(argc, argv);
    readJsonConfig();
    QQuickStyle::setStyle("Basic");

    applyOrientationBasedOnDeviceType();

    QStringList permissions = {
        "android.permission.RECORD_AUDIO",
        "android.permission.POST_NOTIFICATIONS",
        "android.permission.FOREGROUND_SERVICE",
        "android.permission.ACCESS_FINE_LOCATION",
        "android.permission.NEARBY_WIFI_DEVICES"
    };
    for (const QString &permission : permissions) {
        QtAndroidPrivate::requestPermission(permission);
    }

    QString incomingCallerName;
    QJniObject activity = QJniObject::callStaticObjectMethod(
        "org/qtproject/qt/android/QtNative", "activity", "()Landroid/app/Activity;");

    if (activity.isValid()) {
        QNativeInterface::QAndroidApplication::runOnAndroidMainThread([activity]() {
            QJniObject windowObj = activity.callObjectMethod("getWindow", "()Landroid/view/Window;");
            if (windowObj.isValid()) {
                int flags = 0x00080000 | 0x00200000 | 0x00400000;
                windowObj.callMethod<void>("addFlags", "(I)V", flags);
            }
        });

        QJniObject intentObj = activity.callObjectMethod("getIntent", "()Landroid/content/Intent;");
        if (intentObj.isValid()) {
            jboolean hasName = intentObj.callMethod<jboolean>(
                "hasExtra", "(Ljava/lang/String;)Z", QJniObject::fromString("caller_name").object());
            if (hasName) {
                QJniObject jCallerName = intentObj.callObjectMethod(
                    "getStringExtra", "(Ljava/lang/String;)Ljava/lang/String;",
                    QJniObject::fromString("caller_name").object());
                if (jCallerName.isValid()) {
                    incomingCallerName = jCallerName.toString();
                }
            }
        }

        QJniObject appContext = activity.callObjectMethod("getApplicationContext", "()Landroid/content/Context;");
        jboolean canDraw = QJniObject::callStaticMethod<jboolean>(
            "android/provider/Settings", "canDrawOverlays", "(Landroid/content/Context;)Z", appContext.object());
        if (!canDraw) {
            QJniObject intent("android/content/Intent", "()V");
            QJniObject action = QJniObject::getStaticObjectField(
                "android/provider/Settings", "ACTION_MANAGE_OVERLAY_PERMISSION", "Ljava/lang/String;");
            QString pkgName = appContext.callObjectMethod<jstring>("getPackageName").toString();
            QJniObject uri = QJniObject::callStaticObjectMethod(
                "android/net/Uri", "parse", "(Ljava/lang/String;)Landroid/net/Uri;",
                QJniObject::fromString("package:" + pkgName).object());
            intent.callObjectMethod("setAction", "(Ljava/lang/String;)Landroid/content/Intent;", action.object());
            intent.callObjectMethod("setData", "(Landroid/net/Uri;)Landroid/content/Intent;", uri.object());
            intent.callMethod<void>("addFlags", "(I)V", 0x10000000);
            activity.callMethod<void>("startActivity", "(Landroid/content/Intent;)V", intent.object());
        }
    }

    QQmlApplicationEngine engine;
    NetworkEngine netEngine(&app);
    app.installEventFilter(new IdleShutdownFilter(&netEngine, &app));

    QTimer::singleShot(1000, []() {
        QJniObject act = QJniObject::callStaticObjectMethod(
            "org/qtproject/qt/android/QtNative", "activity", "()Landroid/app/Activity;");
        if (!act.isValid()) return;
        QJniObject appContext = act.callObjectMethod("getApplicationContext", "()Landroid/content/Context;");
        QJniObject classNameStr = QJniObject::fromString("org.qtproject.example.appTeleLoc.TeleLocService");
        QJniObject serviceClass = QJniObject::callStaticObjectMethod(
            "java/lang/Class", "forName", "(Ljava/lang/String;)Ljava/lang/Class;", classNameStr.object());
        if (serviceClass.isValid() && appContext.isValid()) {
            QJniObject intent("android/content/Intent", "(Landroid/content/Context;Ljava/lang/Class;)V",
                              appContext.object(), serviceClass.object());
            appContext.callObjectMethod("startForegroundService",
                                        "(Landroid/content/Intent;)Landroid/content/ComponentName;",
                                        intent.object());
        }
    });

    if (!incomingCallerName.isEmpty()) {
        QTimer::singleShot(500, &netEngine, [&netEngine, incomingCallerName]() {
            netEngine.handleVoipWakeup(incomingCallerName);
        });
    }
    QTimer::singleShot(2000, &netEngine, []() {
        requestIgnoreBatteryOptimizations();
    });

    engine.rootContext()->setContextProperty("netEngine", &netEngine);
    engine.rootContext()->setContextProperty("audioEngine", netEngine.audioEngine);
    engine.rootContext()->setContextProperty("myUsersModel", netEngine.usersModel);

    const QUrl url(QStringLiteral("qrc:/qt/qml/TeleLoc/Main.qml"));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated, &app,
        [url](QObject *obj, const QUrl &objUrl) {
            if (!obj && url == objUrl) QCoreApplication::exit(-1);
        }, Qt::QueuedConnection);
    engine.load(url);

    QObject::connect(&app, &QGuiApplication::applicationStateChanged, [&](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive) {
            for (QWindow *window : app.allWindows()) {
                if (auto *quickWin = qobject_cast<QQuickWindow *>(window)) {
                    quickWin->update();
                }
            }
        }
    });

    int result = app.exec();
    std::_Exit(result);
}
