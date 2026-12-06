  #ifdef WIN32
#include <windows.h>
#endif
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QCoreApplication>
#include <QTimer>
#include "networkengine.h"
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#ifdef Q_OS_ANDROID
#include <QJniObject>
#include <QtCore/qnativeinterface.h>
#include <QtCore/private/qandroidextras_p.h>
#include <QLoggingCategory>
#include <android/log.h>
#include <unistd.h> // Подключаем системные вызовы POSIX для работы _exit()
#endif
#include <QGuiApplication>
#include <QQmlApplicationEngine>

void applyOrientationBasedOnDeviceType() {
#ifdef Q_OS_ANDROID
    // 1. Получаем объект текущей Activity
    QJniObject activity = QJniObject::callStaticObjectMethod(
        "org/qtproject/qt/android/QtNative",
        "activity",
        "()Landroid/app/Activity;"
        );

    if (!activity.isValid()) return;

    // 2. Получаем конфигурацию устройства
    QJniObject resources = activity.callObjectMethod("getResources", "()Landroid/content/res/Resources;");
    QJniObject configuration = resources.callObjectMethod("getConfiguration", "()Landroid/content/res/Configuration;");

    // Получаем поле smallestScreenWidthDp (минимальная ширина экрана в dp)
    jint smallestScreenWidthDp = configuration.getField<jint>("smallestScreenWidthDp");

    // Google Standard: sw600dp и выше — это планшеты (7 дюймов и более)
    isTablet = (smallestScreenWidthDp >= 600);

    // 3. Задаем ориентацию:
    // 0 = SCREEN_ORIENTATION_LANDSCAPE (альбомная)
    // 1 = SCREEN_ORIENTATION_PORTRAIT (книжная)
    //jint requestedOrientation = isTablet ? 0 : 1;

    // Принудительно устанавливаем ориентацию
    if (!isTablet)
        activity.callMethod<void>("setRequestedOrientation", "(I)V", 1);
#endif
}
#include <QGuiApplication>
#include <QtGlobal>

// 1. Создаем кастомный обработчик логов
void myMessageHandler(QtMsgType type, const QMessageLogContext &context, const QString &msg)
{
    // Если в сообщении есть этот раздражающий текст — просто игнорируем его
    if (msg.contains(QLatin1String("attributionTag")) || msg.contains(QLatin1String("AudioRepeatStartStopCheck"))) {
        return;
    }

    // Все остальные логи пропускаем дальше по стандартному пути
    QByteArray localMsg = msg.toLocal8Bit();
    switch (type) {
    case QtDebugMsg:
        fprintf(stderr, "Debug: %s (%s:%u, %s)\n", localMsg.constData(), context.file, context.line, context.function);
        break;
    //case QtInfoMsg:
   //     fprintf(stderr, "Info: %s (%s:%u, %s)\n", localMsg.constData(), context.file, context.line, context.function);
    //    break;
    case QtWarningMsg:
        fprintf(stderr, "Warning: %s (%s:%u, %s)\n", localMsg.constData(), context.file, context.line, context.function);
        break;
    case QtCriticalMsg:
        fprintf(stderr, "Critical: %s (%s:%u, %s)\n", localMsg.constData(), context.file, context.line, context.function);
        break;
    case QtFatalMsg:
        fprintf(stderr, "Fatal: %s (%s:%u, %s)\n", localMsg.constData(), context.file, context.line, context.function);
        abort();
    default:;
    }
}
#include <QCoreApplication>
#include <QDebug>
#include <QQuickWindow>

void requestIgnoreBatteryOptimizations()
{
#ifdef Q_OS_ANDROID
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid())
        return;

    // 1. Получаем имя пакета ("org.qtproject.example.appTeleLoc")
    QJniObject packageName = context.callObjectMethod(
        "getPackageName", "()Ljava/lang/String;");

    // 2. Проверяем через PowerManager, уже в белом списке или нет
    QJniObject powerServiceStr = QJniObject::getStaticObjectField(
        "android/content/Context", "POWER_SERVICE", "Ljava/lang/String;");

    QJniObject powerManager = context.callObjectMethod(
        "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;",
        powerServiceStr.object());

    if (powerManager.isValid()) {
        jboolean isIgnoring = powerManager.callMethod<jboolean>(
            "isIgnoringBatteryOptimizations",
            "(Ljava/lang/String;)Z",
            packageName.object());

        if (isIgnoring) {
            qDebug() << "Оптимизация батареи уже отключена для TeleLoc";
            return;
        }
    }

    // 3. Формируем URI "package:org.qtproject.example.appTeleLoc"
    QJniObject uriStr = QJniObject::fromString("package:" + packageName.toString());
    QJniObject uri = QJniObject::callStaticObjectMethod(
        "android/net/Uri", "parse",
        "(Ljava/lang/String;)Landroid/net/Uri;",
        uriStr.object());

    // 4. Открываем системный диалог подтверждения
    QJniObject actionStr = QJniObject::getStaticObjectField(
        "android/provider/Settings",
        "ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS",
        "Ljava/lang/String;");

    QJniObject intent("android/content/Intent",
                      "(Ljava/lang/String;Landroid/net/Uri;)V",
                      actionStr.object(),
                      uri.object());

    // Добавляем FLAG_ACTIVITY_NEW_TASK на случай, если context — не Activity
    jint flagNewTask = QJniObject::getStaticField<jint>(
        "android/content/Intent", "FLAG_ACTIVITY_NEW_TASK");
    intent.callObjectMethod("addFlags", "(I)Landroid/content/Intent;", flagNewTask);

    context.callMethod<void>("startActivity", "(Landroid/content/Intent;)V", intent.object());
#endif
}

int main(int argc, char *argv[])
{
    qDebug() << "@@@ main.cpp TeleLoc Started";
#ifdef WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    QLocale::setDefault(QLocale::c());
#endif
    qputenv("QT_LOGGING_RULES", "qt.accessibility*=false");
    qputenv("QT_ANDROID_DISABLE_ACCESSIBILITY", "1");
    // 1. Обязательно для Samsung/Xiaomi: Vulkan теряет контекст после долгого сна
    qputenv("QSG_RHI_BACKEND", "opengl");

    QGuiApplication app(argc, argv);
    readJsonConfig();
    QQuickStyle::setStyle("Basic");
#ifdef Q_OS_ANDROID
    qDebug() << "@@@ TeleLoc started";
    applyOrientationBasedOnDeviceType();

    // ФОРСИРОВАННЫЙ ЗАПРОС ПРАВ ДЛЯ QT 6.8.3 (Официальная сигнатура из одной строки)
    QStringList permissions = {
        "android.permission.RECORD_AUDIO",
        "android.permission.POST_NOTIFICATIONS",
        "android.permission.FOREGROUND_SERVICE"
    };

    for (const QString &permission : permissions) {
        // Вызываем строго с одним параметром, как требует заголовочный файл Qt
        QtAndroidPrivate::requestPermission(permission);
    }
#endif

    QString incomingCallerName = "";

#ifdef Q_OS_ANDROID
    QJniObject context = QJniObject::callStaticObjectMethod(
        "org/qtproject/qt/android/QtNative", "activity", "()Landroid/app/Activity;");

    if (context.isValid()) {
        // БЛОК 1: Настройка WakeLock (Процессор не засыпает)
        QJniObject serviceName = QJniObject::getStaticObjectField(
            "android/content/Context", "POWER_SERVICE", "Ljava/lang/String;");
        QJniObject powerManager = context.callObjectMethod(
            "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", serviceName.object());
        if (powerManager.isValid()) {
            QJniObject wakeLock = powerManager.callObjectMethod(
                "newWakeLock", "(ILjava/lang/String;)Landroid/os/PowerManager$WakeLock;",
                0x00000001, QJniObject::fromString("TeleLoc::WakeLock").object());
            if (wakeLock.isValid()) {
                wakeLock.callMethod<void>("acquire");
            }
        }

        // БЛОК 2: Активация флагов вывода окна поверх экрана блокировки на UI-потоке Android
        QNativeInterface::QAndroidApplication::runOnAndroidMainThread([context]() {
            QJniObject windowObj = context.callObjectMethod("getWindow", "()Landroid/view/Window;");
            if (windowObj.isValid()) {
                int flags = 0x00080000 | 0x00200000 | 0x00400000;
                windowObj.callMethod<void>("addFlags", "(I)V", flags);
            }
        });

        // БЛОК 3: Достаем интент и вытаскиваем имя звонящего (Холодный старт)
        QJniObject intentObj = context.callObjectMethod("getIntent", "()Landroid/content/Intent;");
        if (intentObj.isValid()) {
            jboolean hasName = intentObj.callMethod<jboolean>("hasExtra", "(Ljava/lang/String;)Z",
                                                              QJniObject::fromString("caller_name").object());
            if (hasName) {
                QJniObject jCallerName = intentObj.callObjectMethod("getStringExtra",
                                                                    "(Ljava/lang/String;)Ljava/lang/String;",
                                                                    QJniObject::fromString("caller_name").object());
                if (jCallerName.isValid()) {
                    incomingCallerName = jCallerName.toString();
                }
            }
        }
    }
#endif

    QQmlApplicationEngine engine;
    NetworkEngine netEngine(&app);
#ifdef Q_OS_ANDROID
    // БЛОК 4: ИСПРАВЛЕННЫЙ ПОТОКОБЕЗОПАСНЫЙ ЗАПУСК ФОНОВОЙ СЛУЖБЫ В ОТДЕЛЬНОМ ПРОЦЕССЕ
    QTimer::singleShot(1000, []() {
        QJniObject activity = QJniObject::callStaticObjectMethod(
            "org/qtproject/qt/android/QtNative", "activity", "()Landroid/app/Activity;");

        if (activity.isValid()) {
            // КЛЮЧЕВОЕ ИСПРАВЛЕНИЕ: Берем ApplicationContext вместо контекста самой Activity
            QJniObject appContext = activity.callObjectMethod("getApplicationContext", "()Landroid/content/Context;");

            if (!appContext.isValid()) {
                qDebug() << "@@@@@@@@@@ C++ ПРОВЕРКА: Не удалось получить ApplicationContext!";
                return;
            }

            qDebug() << "@@@@@@@@@@ C++ ПРОВЕРКА: Ищу класс службы для изолированного запуска...";
            QJniObject classNameStr = QJniObject::fromString("org.qtproject.example.appTeleLoc.TeleLocService");
            QJniObject serviceClass = QJniObject::callStaticObjectMethod(
                "java/lang/Class", "forName", "(Ljava/lang/String;)Ljava/lang/Class;", classNameStr.object());

            if (serviceClass.isValid()) {
                qDebug() << "@@@@@@@@@@ C++ ПРОВЕРКА: КЛАСС СЛУЖБЫ НАЙДЕН! Связываю с ApplicationContext...";

                // Собираем интент, привязывая его строго к контексту приложения
                QJniObject intent("android/content/Intent", "(Landroid/content/Context;Ljava/lang/Class;)V",
                                  appContext.object(), serviceClass.object());

                if (intent.isValid()) {
                    // Стреляем запуском foreground службы
                    QJniObject componentName = appContext.callObjectMethod(
                        "startForegroundService",
                        "(Landroid/content/Intent;)Landroid/content/ComponentName;",
                        intent.object()
                        );
                    qDebug() << "@@@@@@@@@@ C++ ПРОВЕРКА: Результат запуска независимой службы ="
                             << (componentName.isValid() ? "УСПЕХ (Процесс изолирован)" : "NULL");
                }
            } else {
                qDebug() << "@@@@@@@@@@ C++ ПРОВЕРКА: КАТАСТРОФА! Класс Java не обнаружен в DEX.";
            }
        } else {
            qDebug() << "@@@@@@@@@@ C++ ПРОВЕРКА: Контекст Activity невалиден!";
        }
    });
    // ИСПРАВЛЕНО ДЛЯ БАГА №1: Проверяем и запрашиваем разрешение на показ окон из фона
    QJniObject activity = QJniObject::callStaticObjectMethod(
        "org/qtproject/qt/android/QtNative", "activity", "()Landroid/app/Activity;");
    if (activity.isValid()) {
        QJniObject context = activity.callObjectMethod("getApplicationContext", "()Landroid/content/Context;");
        jboolean canDraw = QJniObject::callStaticMethod<jboolean>(
            "android/provider/Settings", "canDrawOverlays", "(Landroid/content/Context;)Z", context.object());

        if (!canDraw) {
            qDebug() << "@@@@@@@@@@ C++ ПРОВЕРКА: Нет прав рисовать поверх окон! Отправляю пользователя в настройки...";
            QJniObject intent("android/content/Intent", "()V");
            QJniObject action = QJniObject::getStaticObjectField("android/provider/Settings", "ACTION_MANAGE_OVERLAY_PERMISSION", "Ljava/lang/String;");

            QString pkgName = context.callObjectMethod<jstring>("getPackageName").toString();
            QJniObject uri = QJniObject::callStaticObjectMethod("android/net/Uri", "parse", "(Ljava/lang/String;)Landroid/net/Uri;",
                                                                QJniObject::fromString("package:" + pkgName).object());

            intent.callObjectMethod("setAction", "(Ljava/lang/String;)Landroid/content/Intent;", action.object());
            intent.callObjectMethod("setData", "(Landroid/net/Uri;)Landroid/content/Intent;", uri.object());
            intent.callMethod<void>("addFlags", "(I)V", 0x10000000);

            activity.callMethod<void>("startActivity", "(Landroid/content/Intent;)V", intent.object());
        }
    }

    // БЛОК 5: Обработка только холодного старта рации
    if (!incomingCallerName.isEmpty()) {
        QTimer::singleShot(500, &netEngine, [&netEngine, incomingCallerName]() {
            netEngine.handleVoipWakeup(incomingCallerName);
        });
    }
    QTimer::singleShot(2000, &netEngine, []() {
    requestIgnoreBatteryOptimizations();
    });
#endif

    engine.rootContext()->setContextProperty("netEngine", &netEngine);
    engine.rootContext()->setContextProperty("audioEngine", netEngine.audioEngine);
    engine.rootContext()->setContextProperty("myUsersModel", netEngine.usersModel);

    const QUrl url(QStringLiteral("qrc:/qt/qml/TeleLoc/Main.qml"));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated,
        &app, [url](QObject *obj, const QUrl &objUrl) {
            if (!obj && url == objUrl)
                QCoreApplication::exit(-1);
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

#ifdef Q_OS_ANDROID
    qDebug() << "@@@ [C++ Main] Интерфейс закрыт. Экстренно гасим процесс, спасая Java-службу...";

    // std::_Exit мгновенно останавливает C++ процесс на уровне ядра Linux.
    // Потоки hwuiTask1 не успеют вызвать краш мьютексов, SIGABRT не произойдет,
    // и Android позволит вашей Java-службе спокойно продолжить работу в фоне!
    std::_Exit(result);
#else
    return result;
#endif
}

