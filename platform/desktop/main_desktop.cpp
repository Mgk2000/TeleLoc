#ifdef WIN32
#include <windows.h>
#endif
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QCoreApplication>
#include <QQuickStyle>
#include <QLocale>
#include "networkengine.h"

int main(int argc, char *argv[])
{
#ifdef WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    QLocale::setDefault(QLocale::c());
#endif
    qputenv("QT_LOGGING_RULES", "qt.accessibility*=false");

    QGuiApplication app(argc, argv);
    readJsonConfig();
    QQuickStyle::setStyle("Basic");

    QQmlApplicationEngine engine;
    NetworkEngine netEngine(&app);

    engine.rootContext()->setContextProperty("netEngine", &netEngine);
    engine.rootContext()->setContextProperty("audioEngine", netEngine.audioEngine);
    engine.rootContext()->setContextProperty("myUsersModel", netEngine.usersModel);

    const QUrl url(QStringLiteral("qrc:/qt/qml/TeleLoc/Main.qml"));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated, &app,
        [url](QObject *obj, const QUrl &objUrl) {
            if (!obj && url == objUrl) QCoreApplication::exit(-1);
        }, Qt::QueuedConnection);
    engine.load(url);

    return app.exec();
}
