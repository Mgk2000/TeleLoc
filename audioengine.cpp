#include "audioengine.h"
#include "networkengine.h"
#include <unistd.h>
#include <QCoreApplication>
#include <QDir>
#include <QStandardPaths>
#include <QJsonObject>
#include <QDateTime>
#include <opus.h>
#include <QAudioFormat>
#include <QAudioSource>
#include <QAudioSink>
#include <QAudioDevice>
// ============================================================================
// РЕАЛИЗАЦИЯ CONTROLLER (РАБОТАЕТ В MAIN/GUI ПОТОКЕ)
// ============================================================================
//namespace polipann {
bool m_writeToFile = false;
int m_savedMicLevel, m_savedSpeakerLevel;
int remoteMicLevel, remoteSpeakerLevel;
int m_maxSpeakerLevel;
int m_micLevel = 30, m_speakerLevel = 30;
bool noiseSuppressFlag = true; // По умолчанию включено для борьбы со свистом
bool m_Notch = true;           // Флаг включения/выключения Notch-фильтра
bool m_preventWhistle = true;
qint64 m_sampleCounter = 0;
qint64 m_sumSample = 0;
int m_midSample = 0;
int m_whistleLimit =250000000;
int m_maxNoWhistleLevel;
bool m_whistle;
int m_whistleTicks;
qint64 lastUdpReceive;
#ifdef Q_OS_ANDROID
QJniObject audioManager;
jint maxSpeakVolume, maxMusicVolume;
jint VOICE_STREAM_TYPE, MUSIC_STREAM_TYPE, RING_STREAM_TYPE;
static void setAndroidSpeakerRoute(QJniObject &audioManager, bool useLoudspeaker);
bool filter1 = false;
#endif
// Переменные вашего энергетического детектора
long long m_yearlySampleSum = 0;    // Накопленная сумма модулей сэмплов за секунду

float m_autoVolumeAttenuator = 1.0f; // Текущий коэффициент приглушения
float m_maxAttenuatorLimit = 1.0f;   // Адаптивный верхний предел (то самое целевое значение)
int m_cooldownSeconds = 0;  //
int globalSpeakerLevel;
bool useSpeakerPhone;
//}
static void setAndroidCallForegroundService(bool start);
void saveAudio();
void restoreAudio();
//using namespace polipann;
AudioEngine::AudioEngine(QObject *parent)
    : QObject(parent)
    , m_worker(nullptr)
    , m_isEchoTestMode(false)
{
    initAudioManager();
    readLevels();

    // 1. Создаем воркер и поток для звука
    m_worker = new AudioWorker();
    m_worker->moveToThread(&m_workerThread);

    // 2. Связываем сигналы управления потоком
    connect(&m_workerThread, &QThread::finished, m_worker, &QObject::deleteLater);

    // Перенаправляем замеры громкости из потока звука в GUI/QML интерфейс
    connect(m_worker, &AudioWorker::micVolumeMeasured, this, &AudioEngine::micVolumeUpdated);
    connect(m_worker, &AudioWorker::speakerVolumeMeasured, this, &AudioEngine::netVolumeUpdated);
    connect(m_worker, SIGNAL(attSpeakerChanged(float)), this,  SLOT(saveAttenuatedSpeakerLevel(float)));;

    // 3. Запускаем поток обработки звука с наивысшим приоритетом
    m_workerThread.start(QThread::TimeCriticalPriority);

    speakerTimer.setInterval(1000);
    connect(&speakerTimer, SIGNAL(timeout()), this, SLOT(onSpeakerTick()));
    initConfigLevels();
    useSpeakerPhone = isTablet;
}

AudioEngine::~AudioEngine()
{
    m_workerThread.quit();
    m_workerThread.wait();
}

void AudioEngine::startRecording(const QString &targetIp)
{
    saveAudio();
    lastUdpReceive = QDateTime::currentMSecsSinceEpoch(); // <-- Сбрасываем таймер таймаута ДО запуска speakerTimer!
    setSpeakerPhone(isTablet);
    qWarning() << "@@@sound startRecording write=" << m_writeToFile << "speaker=" << m_speakerLevel << "targetIp=" << targetIp;

    setSpeakerVolumePercentage(true, m_speakerLevel, useSpeakerPhone);

    // Синхронизируем базовые флаги перед запуском
    m_worker->setWriteToFile(m_writeToFile);
    m_worker->setEchoTest(m_isEchoTestMode);
    m_worker->wasSound = false;
    noSoundCounter = 0;
    speakSecs = 0;
    speakerTimer.start();

    // Безопасно инициализируем и запускаем Oboe внутри контекста QThread
    QMetaObject::invokeMethod(m_worker, [this, targetIp]() {
            m_worker->initAudio(targetIp);
            m_worker->startAudio();
        }, Qt::QueuedConnection);
}
void AudioEngine::stop()
{
    qDebug() << "@@@sound [Controller] Requesting audio stop";
    QMetaObject::invokeMethod(m_worker, &AudioWorker::stopAudio, Qt::QueuedConnection);
    speakerTimer.stop();
    netEngine->closeCallDialog();
}
void AudioEngine::startWriteToFile()
{
    m_writeToFile = true;
    QMetaObject::invokeMethod(m_worker, [this]() {
            m_worker->setWriteToFile(true);
        }, Qt::QueuedConnection);
}

void AudioEngine::stopWriteToFile()
{
    m_writeToFile = false;
    emit stopWritingSound();
    QMetaObject::invokeMethod(m_worker, [this]() {
            m_worker->setWriteToFile(false);
        }, Qt::QueuedConnection);
}

void AudioEngine::muteMicrophone(bool mute)
{
    QMetaObject::invokeMethod(m_worker, [this, mute]() {
            m_worker->setMute(mute);
        }, Qt::QueuedConnection);
}

void AudioEngine::setMicLevel(int level, bool save, bool sign)
{
    qDebug() << "@@@sound setMicLevel" << level << "remote" << remoteControl << "save=" << save << "signal" << sign;
    if (remoteControl)
    {
        netEngine->setRemoteMicLevel(level);
        return;
    }
    QMetaObject::invokeMethod(m_worker, [this, level]() {
            m_worker->setMicLevel(level);
        }, Qt::QueuedConnection);

    if (save)
        saveConfigLevels(level, getSpeakerLevel());
    if (sign)
        emit showMicLevel(level);
}

void AudioEngine::toggleEchoTest()
{
    m_isEchoTestMode = !m_isEchoTestMode;
    qDebug() << "@@@ [Controller] Echo test toggled to:" << m_isEchoTestMode;
    QMetaObject::invokeMethod(m_worker, [this]() {
            m_worker->setEchoTest(m_isEchoTestMode);
        }, Qt::QueuedConnection);
}

void AudioEngine::setNoiseSuppress(bool sup)
{
    noiseSuppressFlag = sup;
    qDebug() << "@@@sound [Controller] Noise Suppress toggled to:" << sup;

    if (false && m_worker->isRunning()) {
        QMetaObject::invokeMethod(m_worker, [this]() {
                // Динамически перенастраиваем VoIP режим (AEC/NS) без полного перезапуска аудио-потоков
                m_worker->setAndroidVoipMode(true);
            }, Qt::QueuedConnection);
    }
}

void AudioEngine::setNotch(bool bn) {m_Notch = bn;}

void AudioEngine::setPreventWhistle(bool bn)
{
    m_preventWhistle = bn;
}

bool AudioEngine::isSpeakerPhone() {return useSpeakerPhone;}
bool Notch() {return m_Notch;}
void AudioEngine::readLevels() {
    // Ваша существующая логика чтения уровней
}

int AudioEngine::getRemoteSpeakerLevel() const { return remoteSpeakerLevel; }
void AudioEngine::setRemoteSpeakerLevel(int newRemoteSpeakerLevel) { remoteSpeakerLevel = newRemoteSpeakerLevel; }
int AudioEngine::getRemoteMicLevel() const { return remoteMicLevel; }
void AudioEngine::setRemoteMicLevel(int newRemoteMicLevel) { remoteMicLevel = newRemoteMicLevel; }

void AudioEngine::saveConfigLevels(int mic, int speek)
{
    jsonConfig["mic_level"] = mic;
    jsonConfig["speaker_level"] = speek;
    saveConfig();
    int mic1 = jsonConfig["mic_level"].toInt();
    qDebug() << "@@@sound SaveConfig mic=" << mic << "mic1=" << mic1 <<"speaker=" << speek;
    netEngine->synchronizeConfig();
    //QTimer::singleShot(500, qApp, [](){ debugConfig();});
}

void AudioEngine::requestRemoteLevels()
{
    QJsonObject obj;
    obj["type"] = "request_levels";
    netEngine->sendTCP(obj);
}
void AudioEngine::sendLevels()
{
    QJsonObject obj;
    obj["type"] = "send_levels";
    obj["mic_level"] = m_micLevel;
    obj["speaker_level"] = m_speakerLevel;
    netEngine->sendTCP(obj);
}

void AudioEngine::updateRemoteLevels(int m, int s)
{
    remoteMicLevel = m;
    remoteSpeakerLevel = s;
    emit showLevels(m, s);
}
void AudioEngine::updateLevels()
{
    int m, s;
    if (remoteControl) {
        m = remoteMicLevel;
        s = remoteSpeakerLevel;
    } else {
        m = m_micLevel;
        s =  m_speakerLevel;;
    }
    emit showLevels(m, s);

}

void AudioEngine::initConfigLevels()
{
    qWarning() << "@@@sound initConfigLevels()-----------------------------------------------------------------------";
    //debugConfig();
    int mic = 80;
    if (jsonConfig.contains("mic_level"))
        mic=jsonConfig["mic_level"].toInt(65);
    int speak = jsonConfig["speaker_level"].toInt(30);
    setMicLevel(mic, false, true);
    setSpeakerLevel(speak, false, true);
    qDebug() << "@@@sound init mic=" << mic << "speak=" << speak;
}

int AudioEngine::currMicLevel()
{
    return remoteControl ? remoteMicLevel : getMicLevel();
}

int AudioEngine::currSpeakerLevel()
{
    return remoteControl ? remoteSpeakerLevel : getSpeakerLevel();
}

void AudioEngine::onSpeakerTick()
{
    m_midSample = m_sumSample / 16000.0 / 327.67 * 50;
    m_whistle = m_sampleCounter > m_whistleLimit;
    if (m_whistle) {
        qCritical() << "@@@sound audio data=" << m_worker->speakerDataCount << m_sampleCounter << m_sumSample <<  m_midSample << (int)(m_autoVolumeAttenuator *100);
        /*if (m_speakerLevel>=30 && (m_whistleTicks == 0 || m_whistleTicks >= 5))
            m_maxNoWhistleLevel -= 5;
            m_speakerLevel -=20;
            setSpeakerLevel(m_speakerLevel, true, true);
            if (m_whistleTicks  >=5) m_whistleTicks = 0;
            else m_whistleTicks++;*/
        }
    else {
        /*if (m_speakerLevel < m_maxNoWhistleLevel) {
                m_speakerLevel += 5;
                setSpeakerLevel(m_speakerLevel, true, true);
                m_whistleTicks = 0;
        }*/
#ifdef Q_OS_ANDROID
        //qDebug() << "@@@sound audio data=" << m_worker->speakerDataCount << m_sampleCounter << m_sumSample  <<  m_midSample << (int)(m_autoVolumeAttenuator *100) << maxSpeakVolume << maxMusicVolume;
/*        if (m_sampleCounter)
            noSoundCounter = 0;
        else  {
            noSoundCounter ++;
            if (noSoundCounter >=10)
            {
                qWarning() << "@@@sound No audio data Recheck connection" ;
                noSoundCounter = 0;
                //netEngine->checkConnection();
                netEngine->stopAudioCall(true);
            }
        }*/
        qint64 tn = QDateTime::currentMSecsSinceEpoch();
        if  (tn - lastUdpReceive > 10000)
        {
            qCritical() << "@@@sound No audio data Recheck connection" ;
            netEngine->stopAudioCall(true);
        }
#endif
    }
    m_worker->speakerDataCount = 0;
    m_sampleCounter = 0;
    m_sumSample = 0;
    emit showAttenuator(m_autoVolumeAttenuator * 100);
    speakSecs ++;
    int hh = speakSecs / 3600;
    int mm = (speakSecs / 60) - hh * 60;
    int ss = speakSecs - hh *  3600 - mm * 60;
   // qDebug () << "@@@time" << "hh=" << hh << "mm" << mm << "ss=" << ss;
    QTime t(hh, mm, ss);
    QString stime  =  t.toString("hh:mm:ss");
    emit updateSpeakerTimer(stime);
}

void AudioEngine::saveAttenuatedSpeakerLevel(float l)
{
    int level = l;
    l = l /5 * 5;
    jsonConfig["speaker_level"] = level;
    saveConfig();
    //qDebug() << "@@@sound AttenuatedSpeaker" << level;
}

// ============================================================================
// РЕАЛИЗАЦИЯ WORKER (ВЫПОЛНЯЕТСЯ СТРОГО В КОНТЕКСТЕ QTHREAD)
// ============================================================================

AudioWorker::AudioWorker(QObject *parent)
    : QObject(parent)
{
    QString musicDir = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
    QDir().mkpath(musicDir);
    if (!musicDir.endsWith('/')) musicDir += '/';
    m_unixFileSenderIn.setFileName(musicDir + "senderIn.wav");
    m_unixFileSenderNet.setFileName(musicDir + "senderNet.wav");
    m_unixFileReceiverNet.setFileName(musicDir + "receiverNet.wav");
    m_unixFileReceiverOut.setFileName(musicDir + "receiverOut.wav");
}

AudioWorker::~AudioWorker()
{
    stopAudio();
}

bool AudioWorker::isRunning()
{
    return !!m_udpSender;
}

#ifdef Q_OS_ANDROID
static QJniObject s_aecObject;
static QJniObject s_nsObject;
// Потокобезопасное получение локального экземпляра AudioManager для текущего потока JNI
static QJniObject getAndroidAudioManager()
{
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) return QJniObject();

    QJniObject serviceName = QJniObject::getStaticObjectField(
        "android/content/Context", "AUDIO_SERVICE", "Ljava/lang/String;");
    if (!serviceName.isValid()) return QJniObject();

    return context.callObjectMethod(
        "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", serviceName.object());
}
#endif

void AudioWorker::setAndroidVoipMode(bool enable, int audioSessionId)
{
#ifdef Q_OS_ANDROID
    qWarning() << "@@@sound setAndroidVoipMode init. Enable:" << enable << "SessionID:" << audioSessionId;
    QJniEnvironment env;
    if (!env.isValid()) return;

    QJniObject localAudioManager = getAndroidAudioManager();
    if (!localAudioManager.isValid()) return;

    // 1. Переключаем режим связи и маршрут динамика только при первичном старте (sessionId == 0) или при выключении
    if (!enable || audioSessionId == 0) {
        int mode = enable ? 3 : 0; // 3 = MODE_IN_COMMUNICATION, 0 = MODE_NORMAL
        localAudioManager.callMethod<void>("setMode", "(I)V", mode);

        // Современная маршрутизация для Android 12+ (API 31+)
        if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
            if (enable) {
                QJniObject devicesList = localAudioManager.callObjectMethod(
                    "getAvailableCommunicationDevices", "()Ljava/util/List;");
                if (devicesList.isValid()) {
                    jint count = devicesList.callMethod<jint>("size", "()I");
                    for (jint i = 0; i < count; ++i) {
                        QJniObject deviceInfo = devicesList.callObjectMethod(
                            "get", "(I)Ljava/lang/Object;", i);
                        if (deviceInfo.isValid()) {
                            // 2 = AudioDeviceInfo.TYPE_BUILTIN_SPEAKER (основной громкий динамик)
                            jint type = deviceInfo.callMethod<jint>("getType", "()I");
                            if (type == 2) {
                                jboolean ok = localAudioManager.callMethod<jboolean>(
                                    "setCommunicationDevice",
                                    "(Landroid/media/AudioDeviceInfo;)Z",
                                    deviceInfo.object());
                                qDebug() << "@@@sound setCommunicationDevice(SPEAKER) result:" << ok;
                                break;
                            }
                        }
                    }
                }
            } else {
                localAudioManager.callMethod<void>("clearCommunicationDevice", "()V");
            }
        }

        // Дублируем для совместимости со старыми версиями Android
        localAudioManager.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(enable));
    }

    // 2. Привязка аппаратного эхоподавления (AEC) при наличии реального audioSessionId
    if (enable && audioSessionId > 0) {
        if (s_aecObject.isValid()) {
            s_aecObject.callMethod<void>("release", "()V");
            s_aecObject = QJniObject();
        }
        if (s_nsObject.isValid()) {
            s_nsObject.callMethod<void>("release", "()V");
            s_nsObject = QJniObject();
        }

        jboolean aecAvailable = QJniObject::callStaticMethod<jboolean>(
            "android/media/audiofx/AcousticEchoCanceler", "isAvailable", "()Z");
        qDebug() << "@@@sound Hardware AEC available:" << aecAvailable;

        if (aecAvailable) {
            s_aecObject = QJniObject::callStaticObjectMethod(
                "android/media/audiofx/AcousticEchoCanceler",
                "create",
                "(I)Landroid/media/audiofx/AcousticEchoCanceler;",
                static_cast<jint>(audioSessionId)
                );

            if (s_aecObject.isValid()) {
                jint result = s_aecObject.callMethod<jint>("setEnabled", "(Z)I", true);
                qDebug() << "@@@sound Hardware AEC binding result:" << (result == 0 ? "SUCCESS" : "ERROR");
            }
        }
    } else if (!enable) {
        if (s_aecObject.isValid()) {
            s_aecObject.callMethod<void>("release", "()V");
            s_aecObject = QJniObject();
        }
        if (s_nsObject.isValid()) {
            s_nsObject.callMethod<void>("release", "()V");
            s_nsObject = QJniObject();
        }
    }

    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }

    qDebug() << "@@@sound setAndroidVoipMode finished successfully";
#else
    Q_UNUSED(enable);
    Q_UNUSED(audioSessionId);
#endif
}

void AudioWorker::setSpeakerLevel(int l)
{
    m_speakerLevel = l;
    setSpeakerVolumePercentage(true, l, true);
    netEngine->synchronizeConfig();
}
void AudioWorker::onReadyReadUdp()
{
    if (!m_udpReceiver) return;

    while (m_udpReceiver->hasPendingDatagrams()) {
        QByteArray compressedChunk;
        QHostAddress senderAddress;
        quint16 senderPort;
        lastUdpReceive = QDateTime::currentMSecsSinceEpoch();

        compressedChunk.resize(static_cast<int>(m_udpReceiver->pendingDatagramSize()));
        m_udpReceiver->readDatagram(compressedChunk.data(), compressedChunk.size(), &senderAddress, &senderPort);
        if (compressedChunk.isEmpty()) continue;

        speakerDataCount++;
        wasSound = true;

        if (m_isEchoTestMode && m_udpSender) {
            m_udpSender->writeDatagram(compressedChunk, senderAddress, 28002);
            continue;
        }

        int16_t pcmBuf[960];
        int decodedSamples = 0;

        if (m_opusDecoder) {
            decodedSamples = opus_decode(
                reinterpret_cast<OpusDecoder*>(m_opusDecoder),
                reinterpret_cast<const unsigned char*>(compressedChunk.constData()),
                compressedChunk.size(),
                pcmBuf,
                960,
                0
                );
        }

        if (decodedSamples <= 0) continue;

        int bytesDecoded = decodedSamples * static_cast<int>(sizeof(int16_t));
        if (m_writeToFile) {
            openFiles();
            m_unixFileReceiverNet.write(reinterpret_cast<const char*>(pcmBuf), bytesDecoded);
            m_unixSizeReceiverNet += bytesDecoded;
        }

        m_sampleCounter += decodedSamples;

        int maxAmp = 0;
        for (int i = 0; i < decodedSamples; ++i) {
            int sample = pcmBuf[i];
            if (sample < 0) sample = -sample;
            if (sample > maxAmp) maxAmp = sample;
            m_sumSample += sample;
            if (m_preventWhistle) {
                m_yearlySampleSum += sample;
            }
        }

        int currentVolume = (maxAmp * 100) / 32767;
        emit speakerVolumeMeasured(currentVolume);

        if (m_preventWhistle && m_sampleCounter >= 16000) {
            if (m_cooldownSeconds > 0) {
                m_cooldownSeconds--;
                if (m_yearlySampleSum <= m_whistleLimit) {
                    m_cooldownSeconds = 0;
                }
            } else {
                if (m_yearlySampleSum > m_whistleLimit) {
                    qWarning() << "@@@sound [DSP] Перегрузка! Сумма:" << m_yearlySampleSum << "Снижаем громкость.";
                    if (m_autoVolumeAttenuator * 0.9f < m_maxAttenuatorLimit) {
                        m_maxAttenuatorLimit = m_autoVolumeAttenuator * 0.9f;
                    }
                    m_autoVolumeAttenuator *= 0.5f;
                    if (m_autoVolumeAttenuator < 0.05f) m_autoVolumeAttenuator = 0.05f;
                    m_cooldownSeconds = 5;
                } else {
                    emit attSpeakerChanged(m_speakerLevel * m_autoVolumeAttenuator);
                    if (m_autoVolumeAttenuator < m_maxAttenuatorLimit) {
                        m_autoVolumeAttenuator *= 1.1f;
                        if (m_autoVolumeAttenuator > m_maxAttenuatorLimit) {
                            m_autoVolumeAttenuator = m_maxAttenuatorLimit;
                        }
                    }
                }
            }
            m_yearlySampleSum = 0;
        }
        if (filter1)
            applyFilters(pcmBuf, decodedSamples);
        else
            applyFilters1(pcmBuf, decodedSamples);

        float finalFactor = 1.0f;
        if (m_preventWhistle) {
            finalFactor = m_autoVolumeAttenuator;
        }
        if (m_micLevel == 0) {
            finalFactor *= 0.4f;
        }

        if (finalFactor < 0.999f) {
            for (int i = 0; i < decodedSamples; ++i) {
                int adjusted = static_cast<int>(pcmBuf[i] * finalFactor);
                pcmBuf[i] = static_cast<int16_t>(std::clamp(adjusted, -32768, 32767));
            }
        }

        if (m_writeToFile) {
            openFiles();
            m_unixFileReceiverOut.write(reinterpret_cast<const char*>(pcmBuf), bytesDecoded);
            m_unixSizeReceiverOut += bytesDecoded;
        }

#ifdef Q_OS_ANDROID
        // Увеличиваем порог сброса до 400 мс (6400 сэмплов) и сглаживаем стык нового пакета
        if (m_playbackRing.availableToRead() > 6400) {
            int16_t dump[1600];
            m_playbackRing.read(dump, 1600);
            int fadeLen = std::min(decodedSamples, 32);
            for (int i = 0; i < fadeLen; ++i) {
                float gain = static_cast<float>(i) / static_cast<float>(fadeLen);
                pcmBuf[i] = static_cast<int16_t>(pcmBuf[i] * gain);
            }
        }
        m_playbackRing.write(pcmBuf, static_cast<size_t>(decodedSamples));
#else
        QMutexLocker locker(&m_bufferMutex);
        m_jitterBuffer.enqueue(QByteArray(reinterpret_cast<const char*>(pcmBuf), bytesDecoded));
        if (m_jitterBuffer.size() > 15) {
            m_jitterBuffer.dequeue();
        }
#endif
    }
}

static void setAndroidCallForegroundService(bool start)
{
#ifdef Q_OS_ANDROID
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) return;

    QJniObject appContext = context.callObjectMethod(
        "getApplicationContext", "()Landroid/content/Context;");
    if (!appContext.isValid()) return;

    QJniObject intent("android/content/Intent", "()V");
    if (!intent.isValid()) return;

    QJniObject pkgName = QJniObject::fromString("org.qtproject.example.appTeleLoc");
    QJniObject clsName = QJniObject::fromString("org.qtproject.example.appTeleLoc.TeleLocCallService");

    intent.callObjectMethod(
        "setClassName",
        "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;",
        pkgName.object<jstring>(),
        clsName.object<jstring>()
        );

    if (start) {
        appContext.callObjectMethod(
            "startForegroundService",
            "(Landroid/content/Intent;)Landroid/content/ComponentName;",
            intent.object()
            );
    } else {
        appContext.callMethod<jboolean>(
            "stopService",
            "(Landroid/content/Intent;)Z",
            intent.object()
            );
    }

    QJniEnvironment env;
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
    }
#else
    Q_UNUSED(start);
#endif
}
void AudioWorker::initAudio(const QString &targetIp)
{
    if (m_recordingStream || m_playbackStream) {
        stopAudio();
    }

    m_targetIp = targetIp;
    lastUdpReceive = QDateTime::currentMSecsSinceEpoch();

    m_autoVolumeAttenuator = 1.0f;
    m_maxAttenuatorLimit = 1.0f;
    m_cooldownSeconds = 0;
    m_yearlySampleSum = 0;
    m_sampleCounter = 0;
    m_x1 = m_x2 = m_y1 = m_y2 = 0.0f;

    if (m_udpReceiver) {
        m_udpReceiver->close();
        delete m_udpReceiver;
        m_udpReceiver = nullptr;
    }
    m_udpReceiver = new QUdpSocket(this);
    bool bound = m_udpReceiver->bind(
        QHostAddress::AnyIPv4, 28002,
        QAbstractSocket::ShareAddress | QAbstractSocket::ReuseAddressHint);
    if (!bound) {
        qCritical() << "@@@ [UDP] Ошибка привязки порта 28002:" << m_udpReceiver->errorString();
    }
    connect(m_udpReceiver, &QUdpSocket::readyRead, this, &AudioWorker::onReadyReadUdp);

    if (m_udpSender) {
        m_udpSender->close();
        delete m_udpSender;
        m_udpSender = nullptr;
    }
    m_udpSender = new QUdpSocket(this);

    freeOpus();
    initOpus();

#if defined(Q_OS_ANDROID)
    qDebug() << "@@@ [Oboe] Начало инициализации аудиопотоков для IP:" << m_targetIp;

    setAndroidCallForegroundService(true);
    setAndroidVoipMode(true, 0);

    m_captureRing.clear();
    m_playbackRing.clear();
    m_jitterBuffering.store(true, std::memory_order_release);

    // ------------------------------------------------------------------------
    // ШАГ 1: МИКРОФОН (16 кГц)
    // ------------------------------------------------------------------------
    oboe::AudioStreamBuilder recorderBuilder;
    recorderBuilder.setDirection(oboe::Direction::Input);
    recorderBuilder.setPerformanceMode(oboe::PerformanceMode::None);
    recorderBuilder.setSharingMode(oboe::SharingMode::Shared);
    recorderBuilder.setSampleRate(16000);
    recorderBuilder.setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium);
    recorderBuilder.setChannelCount(1);
    recorderBuilder.setFormat(oboe::AudioFormat::I16);
    recorderBuilder.setInputPreset(oboe::InputPreset::VoiceCommunication);
    //recorderBuilder.setInputPreset(oboe::InputPreset::VoiceRecognition);
    recorderBuilder.setSessionId(oboe::SessionId::Allocate);
    recorderBuilder.setDataCallback(this);
    recorderBuilder.setErrorCallback(this);

    oboe::Result recResult = recorderBuilder.openManagedStream(m_recordingStream);
    if (recResult != oboe::Result::OK || !m_recordingStream) {
        qCritical() << "@@@ [Oboe] КРИТИЧЕСКАЯ ОШИБКА: Микрофон не открылся:" << oboe::convertToText(recResult);
        return;
    }

    int32_t recBurstSize = m_recordingStream->getFramesPerBurst();
    m_recordingStream->setBufferSizeInFrames(recBurstSize * 8);

    m_androidSessionId = m_recordingStream->getSessionId();
    qDebug() << "@@@ [Oboe] Recording sessionId =" << m_androidSessionId;
    if (m_androidSessionId > 0) {
        setAndroidVoipMode(true, m_androidSessionId);
    }

    // ------------------------------------------------------------------------
    // ШАГ 2: ДИНАМИК (16 кГц)
    // ------------------------------------------------------------------------
    oboe::AudioStreamBuilder playbackBuilder;
    playbackBuilder.setDirection(oboe::Direction::Output);
    playbackBuilder.setPerformanceMode(oboe::PerformanceMode::None);
    playbackBuilder.setSharingMode(oboe::SharingMode::Shared);
    playbackBuilder.setSampleRate(16000);
    playbackBuilder.setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium);
    playbackBuilder.setChannelCount(1);
    playbackBuilder.setFormat(oboe::AudioFormat::I16);
    playbackBuilder.setUsage(oboe::Usage::VoiceCommunication);
    playbackBuilder.setContentType(oboe::ContentType::Speech);
    playbackBuilder.setSessionId(oboe::SessionId::Allocate);
    playbackBuilder.setDataCallback(this);
    playbackBuilder.setErrorCallback(this);

    oboe::Result playResult = playbackBuilder.openManagedStream(m_playbackStream);
    if (playResult != oboe::Result::OK || !m_playbackStream) {
        qCritical() << "@@@ [Oboe] КРИТИЧЕСКАЯ ОШИБКА: Динамик не открылся:" << oboe::convertToText(playResult);
        return;
    }

    int32_t playBurstSize = m_playbackStream->getFramesPerBurst();
    m_playbackStream->setBufferSizeInFrames(playBurstSize * 6);

    if (!m_androidTxTimer) {
        m_androidTxTimer = new QTimer(this);
        connect(m_androidTxTimer, &QTimer::timeout, this, &AudioWorker::processAndroidCapture);
    }
    m_androidTxTimer->start(10);

    qDebug() << "@@@ [Oboe] Инициализация потоков завершена успешно!";
#else
    QAudioFormat format;
    format.setSampleRate(16000);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);

    m_audioSink = new QAudioSink(QMediaDevices::defaultAudioOutput(), format, this);
    m_audioSink->setVolume(static_cast<float>(m_speakerLevel) / 100.0f);
    m_audioSink->setBufferSize(35280);

    QAudioDevice voiceInputDevice = QMediaDevices::defaultAudioInput();
    m_audioSource = new QAudioSource(voiceInputDevice, format, this);

    if (!m_playbackTimer) {
        m_playbackTimer = new QTimer(this);
        connect(m_playbackTimer, &QTimer::timeout, this, &AudioWorker::processPlayback);
    }
#endif
}

void AudioWorker::startAudio()
{

    qDebug() << "@@@ [Worker] Запуск воспроизведения звука Oboe...";
    lastUdpReceive = QDateTime::currentMSecsSinceEpoch();
    m_autoVolumeAttenuator = 1.0;
    m_maxNoWhistleLevel = m_speakerLevel;
    // Включаем нативный Voip-режим Android
    //setAndroidVoipMode(true, 0);

#if defined(Q_OS_ANDROID)
    if (m_playbackStream) {
        oboe::Result result = m_playbackStream->requestStart();
        if (result != oboe::Result::OK) {
            qCritical() << "@@@ [Oboe] ОшибкаrequestStart динамика:" << oboe::convertToText(result);
        } else {
            qDebug() << "@@@ [Oboe] Динамик успешно переведен в режим Started!";
        }
    }

    if (m_recordingStream) {
        oboe::Result result = m_recordingStream->requestStart();
        if (result != oboe::Result::OK) {
            qCritical() << "@@@ [Oboe] Ошибка requestStart микрофона:" << oboe::convertToText(result);
        } else {
            qDebug() << "@@@ [Oboe] Микрофон успешно переведен в режим Started!";
        }
    }
#else
    m_audioOutputDevice = m_audioSink->start();
    m_audioInputDevice = m_audioSource->start();

    if (m_playbackTimer) {
        m_playbackTimer->start(20);
    }
    connect(m_audioInputDevice, &QIODevice::readyRead, this, &AudioWorker::onMicDataReady);
#endif
}
void AudioWorker::stopAudio()
{
    qDebug() << "@@@ [Worker] Stopping audio engine and closing structures";

#if defined(Q_OS_ANDROID)
    m_targetIp.clear();
    if (m_androidTxTimer) {
        m_androidTxTimer->stop();
        delete m_androidTxTimer;
        m_androidTxTimer = nullptr;
    }
    if (m_recordingStream) {
        m_recordingStream->requestStop();
        m_recordingStream->close();
        m_recordingStream.reset();
    }
    if (m_playbackStream) {
        m_playbackStream->requestStop();
        m_playbackStream->close();
        m_playbackStream.reset();
    }
    m_captureRing.clear();
    m_playbackRing.clear();

    // Обязательно освобождаем аппаратные эффекты AEC/NS, чтобы они не блокировали микрофон при следующем вызове!
    if (s_aecObject.isValid()) {
        s_aecObject.callMethod<void>("release", "()V");
        s_aecObject = QJniObject();
    }
    if (s_nsObject.isValid()) {
        s_nsObject.callMethod<void>("release", "()V");
        s_nsObject = QJniObject();
    }
    m_androidSessionId = 0;
#else
    if (m_playbackTimer) {
        m_playbackTimer->stop();
        delete m_playbackTimer;
        m_playbackTimer = nullptr;
    }
    if (m_audioInputDevice) {
        m_audioInputDevice->disconnect(this);
        m_audioInputDevice = nullptr;
    }
    if (m_audioSource) {
        m_audioSource->stop();
        delete m_audioSource;
        m_audioSource = nullptr;
    }
    if (m_audioSink) {
        m_audioSink->stop();
        delete m_audioSink;
        m_audioSink = nullptr;
    }
    m_audioOutputDevice = nullptr;
#endif

    setWriteToFile(false);
    freeOpus();

    if (m_udpReceiver) {
        m_udpReceiver->close();
        delete m_udpReceiver;
        m_udpReceiver = nullptr;
    }
    if (m_udpSender) {
        m_udpSender->close();
        delete m_udpSender;
        m_udpSender = nullptr;
    }

    {
        QMutexLocker locker(&m_bufferMutex);
        m_jitterBuffer.clear();
    }

    setAndroidCallForegroundService(false);
    restoreAudio();
    qDebug() << "@@@sound System audio restored";
}
#if defined(Q_OS_ANDROID)
// ============================================================================
// ВЫСОКОПРИОРИТЕТНЫЕ КОЛЛБЭКИ GOOGLE OBOE (РАБОТАЮТ В ПОТОКЕ ANDROID AUDIO)
// ============================================================================
#include <algorithm>
#include <cmath>

// ============================================================================
// REAL-TIME КОЛЛБЭК OBOE: 0 АЛЛОКАЦИЙ, 0 МЬЮТЕКСОВ, 0 ВЫЗОВОВ QT
// ============================================================================
oboe::DataCallbackResult AudioWorker::onAudioReady(oboe::AudioStream *audioStream, void *audioData, int32_t numFrames)
{
    if (!audioData || numFrames <= 0) {
        return oboe::DataCallbackResult::Continue;
    }

    int16_t *samples = reinterpret_cast<int16_t*>(audioData);

    // 1. ВВОД (Микрофон)
    if (audioStream->getDirection() == oboe::Direction::Input) {
        if (!m_isMuted) {
            m_captureRing.write(samples, static_cast<size_t>(numFrames));
        }
        return oboe::DataCallbackResult::Continue;
    }

    // 2. ВЫВОД (Динамик) с анти-щелчковым сглаживанием (Fade-in / Fade-out)
    if (audioStream->getDirection() == oboe::Direction::Output) {
        const size_t needed = static_cast<size_t>(numFrames);
        const size_t minStartSamples = 320 * 2; // 40 мс буфер старта (2 пакета Opus)
        static bool s_needFadeIn = true;

        if (m_jitterBuffering.load(std::memory_order_acquire)) {
            if (m_playbackRing.availableToRead() < minStartSamples) {
                std::memset(samples, 0, needed * sizeof(int16_t));
                s_needFadeIn = true;
                return oboe::DataCallbackResult::Continue;
            }
            m_jitterBuffering.store(false, std::memory_order_release);
        }

        size_t readCount = m_playbackRing.read(samples, needed);

        // Плавный вход (Fade-in) после тишины, чтобы убрать ступеньку 0 -> сигнал
        if (s_needFadeIn && readCount > 0) {
            size_t fadeLen = std::min<size_t>(readCount, 32); // 2 мс
            for (size_t i = 0; i < fadeLen; ++i) {
                float gain = static_cast<float>(i) / static_cast<float>(fadeLen);
                samples[i] = static_cast<int16_t>(samples[i] * gain);
            }
            s_needFadeIn = false;
        }

        // Если данных не хватило (underrun) — плавно уводим хвост в ноль (Fade-out)
        if (readCount < needed) {
            if (readCount > 0) {
                size_t fadeLen = std::min<size_t>(readCount, 32);
                size_t startFade = readCount - fadeLen;
                for (size_t i = 0; i < fadeLen; ++i) {
                    float gain = 1.0f - (static_cast<float>(i + 1) / static_cast<float>(fadeLen));
                    samples[startFade + i] = static_cast<int16_t>(samples[startFade + i] * gain);
                }
            }
            std::memset(samples + readCount, 0, (needed - readCount) * sizeof(int16_t));
            m_jitterBuffering.store(true, std::memory_order_release);
            s_needFadeIn = true;
        }
    }

    return oboe::DataCallbackResult::Continue;
}

void AudioWorker::onErrorAfterClose(oboe::AudioStream *audioStream, oboe::Result error)
{
    Q_UNUSED(audioStream);
    qWarning() << "@@@ [Oboe] Stream closed with error:" << oboe::convertToText(error);

    if (error == oboe::Result::ErrorDisconnected && !m_targetIp.isEmpty()) {
        QString savedIp = m_targetIp;
        QMetaObject::invokeMethod(this, [this, savedIp]() {
                if (m_targetIp.isEmpty()) return; // Звонок уже завершен пользователем
                qWarning() << "@@@ [Oboe] Перезапуск аудиопотоков после ErrorDisconnected...";
                initAudio(savedIp);
                startAudio();
            }, Qt::QueuedConnection);
    }
}
#endif
// ============================================================================
// ОСТАВШАЯСЯ ЛОГИКА WORKER (ВЫПОЛНЯЕТСЯ СТРОГО В КОНТЕКСТЕ QTHREAD)
// ============================================================================

#if !defined(Q_OS_ANDROID)
// Реализация для Десктопа (сохраняем оригинальную логику из вашего исходника)
void AudioWorker::onMicDataReady()
{
    if (!m_audioInputDevice || m_isMuted) return;

    QByteArray data = m_audioInputDevice->readAll();
    if (data.isEmpty()) return;

    if (m_writeToFile) {
        openFiles();
        m_unixFileSenderIn.write(data);
        m_unixSizeSenderIn += data.size();
    }

    static QByteArray micAccumulator;
    micAccumulator.append(data);

    while (micAccumulator.size() >= 640) {
        QByteArray chunk = micAccumulator.left(640);
        micAccumulator.remove(0, 640);

        int len = chunk.size();
        int currentVolume = 0;
        short *pcmPtr = reinterpret_cast<short*>(chunk.data());
        for (int i = 0; i < len / 2; ++i) {
            int sample = pcmPtr[i];
            if (sample < 0) sample = -sample;
            if (sample > currentVolume) currentVolume = sample;
        }
        currentVolume = (currentVolume * 100) / 32767;
        emit micVolumeMeasured(currentVolume);

        if (m_micLevel == 0) {
            bool isPartnerSpeaking = false;
            {
                QMutexLocker locker(&m_bufferMutex);
                isPartnerSpeaking = !m_jitterBuffer.isEmpty();
            }
            if (isPartnerSpeaking) {
                for (int i = 0; i < len / 2; ++i) {
                    pcmPtr[i] = static_cast<short>(pcmPtr[i] * 0.2f);
                }
            }
        }
        else {
            float factor = static_cast<float>(m_micLevel) / 100.0f;
            for (int i = 0; i < len / 2; ++i) {
                int calculatedSample = static_cast<int>(pcmPtr[i] * factor);
                if (calculatedSample > 32767) calculatedSample = 32767;
                if (calculatedSample < -32768) calculatedSample = -32768;
                pcmPtr[i] = static_cast<short>(calculatedSample);
            }
        }

        if (m_writeToFile) {
            openFiles();
            m_unixFileSenderNet.write(chunk);
            m_unixSizeSenderNet += chunk.size();
        }

        if (m_udpSender && m_opusEncoder) {
            unsigned char compressedData[256];
            int compressedBytes = opus_encode(
                reinterpret_cast<OpusEncoder*>(m_opusEncoder),
                reinterpret_cast<const opus_int16*>(chunk.constData()),
                320,
                compressedData,
                sizeof(compressedData)
                );

            if (compressedBytes > 0) {
                m_udpSender->writeDatagram(
                    reinterpret_cast<const char*>(compressedData),
                    compressedBytes,
                    QHostAddress(m_targetIp),
                    28002
                    );
            }
        }
    }
}

void AudioWorker::processPlayback()
{
    if (!m_audioOutputDevice || !m_audioSink) return;

    QByteArray pcmFrame;
    static bool isPlaybackStarted = false;

    {
        QMutexLocker locker(&m_bufferMutex);

        if (!isPlaybackStarted) {
            if (m_jitterBuffer.size() < m_minJitterPackets) {
                return;
            }
            isPlaybackStarted = true;
        }

        if (m_jitterBuffer.isEmpty()) {
            isPlaybackStarted = false;
            return;
        }

        pcmFrame = m_jitterBuffer.dequeue();
    }

    if (!pcmFrame.isEmpty()) {
        m_audioOutputDevice->write(pcmFrame);
    }
}
#endif

void AudioWorker::openFiles()
{
    if (m_unixFileSenderIn.isOpen())
        return;
    m_unixFileSenderIn.open(QIODevice::WriteOnly);
    m_unixFileSenderNet.open(QIODevice::WriteOnly);
    m_unixFileReceiverNet.open(QIODevice::WriteOnly);
    m_unixFileReceiverOut.open(QIODevice::WriteOnly);
}

void AudioWorker::setWriteToFile(bool enable)
{
    m_writeToFile = enable;

    if (m_writeToFile) {
        m_unixSizeSenderIn = 0; m_unixSizeSenderNet = 0;
        m_unixSizeReceiverNet = 0; m_unixSizeReceiverOut = 0;
        openFiles();
        QByteArray dummyHeader(44, 0);
        m_unixFileSenderIn.write(dummyHeader);
        m_unixFileSenderNet.write(dummyHeader);
        m_unixFileReceiverNet.write(dummyHeader);
        m_unixFileReceiverOut.write(dummyHeader);
    } else {
        if (m_unixFileSenderIn.isOpen()) { writeWavHeader(m_unixFileSenderIn, m_unixSizeSenderIn); m_unixFileSenderIn.close(); }
        if (m_unixFileSenderNet.isOpen()) { writeWavHeader(m_unixFileSenderNet, m_unixSizeSenderNet); m_unixFileSenderNet.close(); }
        if (m_unixFileReceiverNet.isOpen()) { writeWavHeader(m_unixFileReceiverNet, m_unixSizeReceiverNet); m_unixFileReceiverNet.close(); }
        if (m_unixFileReceiverOut.isOpen()) { writeWavHeader(m_unixFileReceiverOut, m_unixSizeReceiverOut); m_unixFileReceiverOut.close(); }
        qDebug() << "@@@ [Worker] Отладочные WAV файлы успешно закрыты.mic=" << m_micLevel;;
    }
}

void AudioWorker::writeWavHeader(QFile &file, int dataSize)
{
    file.seek(0);
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);

    out.writeRawData("RIFF", 4);
    out << static_cast<quint32>(36 + dataSize);
    out.writeRawData("WAVE", 4);
    out.writeRawData("fmt ", 4);
    out << static_cast<quint32>(16);
    out << static_cast<quint16>(1);
    out << static_cast<quint16>(1);
    out << static_cast<quint32>(16000);
    out << static_cast<quint32>(32000);
    out << static_cast<quint16>(2);
    out << static_cast<quint16>(16);
    out.writeRawData("data", 4);
    out << static_cast<quint32>(dataSize);
}

void AudioWorker::applyFilters(short *samples, int count)
{
    // Коэффициенты фильтра Баттерворта 2-го порядка (16000 Гц, срез 4500 Гц)
    const float b0 = 0.4034f;
    const float b1 = 0.8068f;
    const float b2 = 0.4034f;
    const float a1 = -0.1349f;
    const float a2 = 0.4785f;

    // Оставляем запас по уровню (-3 дБ = 0.707f), чтобы системный буст Android
    // в режиме VoiceCommunication не загонял динамик в перегрузку и дребезг
    const float headroomGain = 0.70f;
    const float softThreshold = 22000.0f;
    const float maxCeiling = 30000.0f;

    for (int i = 0; i < count; ++i) {
        float x0 = static_cast<float>(samples[i]) * headroomGain;
        float y0 = (b0 * x0) + (b1 * m_x1) + (b2 * m_x2) - (a1 * m_y1) - (a2 * m_y2);

        m_x2 = m_x1;
        m_x1 = x0;
        m_y2 = m_y1;
        m_y1 = y0;

        // Мягкий лимитер (Soft-Knee) вместо жесткого обрезания пиков:
        // плавно сжимает пики выше 22000 до 30000 без образования «ступенек»
        float absY = std::abs(y0);
        if (absY > softThreshold) {
            float excess = absY - softThreshold;
            float range = maxCeiling - softThreshold;
            float compressed = softThreshold + range * (excess / (excess + range));
            y0 = (y0 >= 0.0f) ? compressed : -compressed;
        }

        samples[i] = static_cast<short>(std::clamp(y0, -32767.0f, 32767.0f));
    }
}
void AudioWorker::applyFilters1(short *samples, int count)
{
    // Коэффициенты фильтра Баттерворта 2-го порядка
    // Частота дискретизации = 16000 Гц, частота среза = 4500 Гц
    const float b0 = 0.4034f;
    const float b1 = 0.8068f;
    const float b2 = 0.4034f;
    const float a1 = -0.1349f;
    const float a2 = 0.4785f;

    for (int i = 0; i < count; ++i) {
        float x0 = static_cast<float>(samples[i]);
        float y0 = (b0 * x0) + (b1 * m_x1) + (b2 * m_x2) - (a1 * m_y1) - (a2 * m_y2);

        m_x2 = m_x1;
        m_x1 = x0;
        m_y2 = m_y1;
        m_y1 = y0;

        // Защита от выхода за границы
        if (y0 > 32767.0f) y0 = 32767.0f;
        if (y0 < -32768.0f) y0 = -32768.0f;

        samples[i] = static_cast<short>(y0);
    }
}
void AudioWorker::initOpus()
{
    int error = 0;
    m_opusEncoder = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &error);
    if (error == OPUS_OK) {
        opus_encoder_ctl(reinterpret_cast<OpusEncoder*>(m_opusEncoder), OPUS_SET_BITRATE(24000));
        opus_encoder_ctl(reinterpret_cast<OpusEncoder*>(m_opusEncoder), OPUS_SET_INBAND_FEC(1));
        opus_encoder_ctl(reinterpret_cast<OpusEncoder*>(m_opusEncoder), OPUS_SET_PACKET_LOSS_PERC(10));
    }
    m_opusDecoder = opus_decoder_create(16000, 1, &error);
}

void AudioWorker::freeOpus()
{
    if (m_opusEncoder) {
        opus_encoder_destroy(reinterpret_cast<OpusEncoder*>(m_opusEncoder));
        m_opusEncoder = nullptr;
    }
    if (m_opusDecoder) {
        opus_decoder_destroy(reinterpret_cast<OpusDecoder*>(m_opusDecoder));
        m_opusDecoder = nullptr;
    }
}
void AudioWorker::setMute(bool mute) { m_isMuted = mute; }
void AudioWorker::setEchoTest(bool enable) { m_isEchoTestMode = enable; }
// ============================================================================
// ОБРАБОТКА ЗАХВАТА МИКРОФОНА В КОНТЕКСТЕ m_workerThread (ПО ТАЙМЕРУ 10 МС)
// ============================================================================
#ifdef Q_OS_ANDROID
void AudioWorker::processAndroidCapture()
{
    int16_t frame[320]; // 20 мс при 16000 Гц
    while (m_captureRing.availableToRead() >= 320) {
        m_captureRing.read(frame, 320);

        if (m_writeToFile) {
            openFiles();
            m_unixFileSenderIn.write(reinterpret_cast<const char*>(frame), sizeof(frame));
            m_unixSizeSenderIn += sizeof(frame);
        }

        // Умеренное усиление без клиппинга (убрали 4.5x!)
        float micGain = (static_cast<float>(m_micLevel) / 100.0f) ;
        int maxAmp = 0;
        for (int i = 0; i < 320; ++i) {
            int s = static_cast<int>(frame[i] * micGain);
            s = std::clamp(s, -32768, 32767);
            frame[i] = static_cast<int16_t>(s);
            int absS = s < 0 ? -s : s;
            if (absS > maxAmp) maxAmp = absS;
        }
        emit micVolumeMeasured((maxAmp * 100) / 32767);

        if (m_writeToFile) {
            m_unixFileSenderNet.write(reinterpret_cast<const char*>(frame), sizeof(frame));
            m_unixSizeSenderNet += sizeof(frame);
        }

        if (m_opusEncoder && m_udpSender && !m_targetIp.isEmpty()) {
            unsigned char compressed[256];
            int bytes = opus_encode(
                reinterpret_cast<OpusEncoder*>(m_opusEncoder),
                frame, 320, compressed, sizeof(compressed));
            if (bytes > 0) {
                m_udpSender->writeDatagram(
                    reinterpret_cast<const char*>(compressed), bytes,
                    QHostAddress(m_targetIp), 28002);
            }
        }
    }
}
#endif
void AudioEngine::setSpeakerLevel(int level, bool save, bool automatic) {
    if (level == 0)
        qCritical() << "@@@sound speak=00000000000000000000";
    if (remoteControl)
    {
        netEngine->setRemoteSpeakerLevel(level);
        return;
    }

    m_worker->setSpeakerLevel(level);

    // Рассчитываем абсолютную громкость на основе лимитов потока звонка
    //setAndroidAbsoluteSpeakerVolume(level * m_maxSpeakerLevel / 100.0f);
    setSpeakerVolumePercentage(m_worker->isRunning(), level, true);
    if (save)
        saveConfigLevels(getMicLevel(), level);

    qDebug() << "@@@sound setSpeakerLevel" << level << m_maxSpeakerLevel << save << automatic;
    if (automatic)
        emit showSpeakerLevel(level);
    else m_maxNoWhistleLevel = level;
}

void AudioEngine::setWriteToFile(bool w)
{
    m_writeToFile = w;
    qDebug() << "@@@sound setWriteToFile=" << w;
}
void setAndroidSystemMicMute(bool mute) {
#ifdef Q_OS_ANDROID
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    QJniObject audioServiceString = QJniObject::getStaticObjectField("android/content/Context", "AUDIO_SERVICE", "Ljava/lang/String;");
    QJniObject audioManager = context.callObjectMethod("getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", audioServiceString.object());

    if (audioManager.isValid()) {
        audioManager.callMethod<void>("setMicrophoneMute", "(Z)V", (jboolean)mute);
    }
#endif
}
/*#include <QCoreApplication>
#include <QJniObject>
#include <QJniEnvironment>
#include <QDebug>
#include <algorithm>*/
void initAudioManager()
{
#ifdef Q_OS_ANDROID
    // 1. Получаем текущую активность Android (контекст)
    QJniObject activity = QJniObject::callStaticObjectMethod(
        "org/qtproject/qt/android/QtNative",
        "activity",
        "()Landroid/app/Activity;"
        );

    if (!activity.isValid()) {
        qWarning() << "Ошибка: Не удалось получить Android Activity context.";
        return;
    }

    // 2. Получаем константу названия аудио-сервиса (Context.AUDIO_SERVICE)
    QJniObject audioServiceName = QJniObject::getStaticObjectField(
        "android/content/Context",
        "AUDIO_SERVICE",
        "Ljava/lang/String;"
        );

    // 3. Запрашиваем системный сервис AudioManager
    audioManager = activity.callObjectMethod(
        "getSystemService",
        "(Ljava/lang/String;)Ljava/lang/Object;",
        audioServiceName.object<jstring>()
        );

    // Кэшируем только неизменяемые ID потоков
    VOICE_STREAM_TYPE = QJniObject::getStaticField<jint>(
        "android/media/AudioManager",
        "STREAM_VOICE_CALL"
        );
    MUSIC_STREAM_TYPE = QJniObject::getStaticField<jint>(
        "android/media/AudioManager",
        "STREAM_MUSIC"
        );
    RING_STREAM_TYPE = QJniObject::getStaticField<jint>(
        "android/media/AudioManager", "STREAM_RING");
#endif
}

int getSpeakerVolumePercentage(bool voice) {
#ifdef Q_OS_ANDROID
    if (!audioManager.isValid()) {
        qWarning() << "AudioManager не инициализирован! Вызовите initAudioManager сначала.";
        return -1;
    }

    // 1. Определяем тип потока
    jint streamType = voice ? VOICE_STREAM_TYPE : MUSIC_STREAM_TYPE;

    // 2. Получаем АКТУАЛЬНЫЕ значения текущего шага и максимума шкалы
    jint currentVol = audioManager.callMethod<jint>(
        "getStreamVolume",
        "(I)I",
        streamType
        );

    jint maxVol = audioManager.callMethod<jint>(
        "getStreamMaxVolume",
        "(I)I",
        streamType
        );

    // Проверяем JNI на исключения
    QJniEnvironment env;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        qWarning() << "Ошибка: Исключение Android при чтении громкости.";
        return -1;
    }

    // 3. Защита от деления на ноль
    if (maxVol <= 0) {
        return 0;
    }

    // 4. Переводим в проценты и ограничиваем диапазон [0, 100]
    int percentage = (currentVol * 100) / maxVol;
    return std::clamp(percentage, 0, 100);
#else
    Q_UNUSED(voice);
    return 100; // Дефолтное значение для других ОС
#endif
}
#ifdef Q_OS_ANDROID
#include <atomic>

static std::atomic<uint32_t> s_audioStateGen{0};
static bool s_isAudioStateSaved = false;

struct AudioStateSnapshot {
    jint mode = 0;
    jint voiceVol = 0;
    jint musicVol = 0;
    jint ringVol = 0;
    bool speakerphoneOn = false;
    jint commDeviceId = -1;
};

static AudioStateSnapshot s_savedAudio;


void saveAudio()
{
    // Сбрасываем все висящие отложенные таймеры изменения громкости
    s_audioStateGen.fetch_add(1, std::memory_order_acq_rel);

    // Если состояние уже было сохранено при старте текущего звонка — не перезаписываем его
    if (s_isAudioStateSaved) return;

    QJniObject am = getAndroidAudioManager();
    if (!am.isValid()) return;

    s_savedAudio.mode = am.callMethod<jint>("getMode", "()I");
    s_savedAudio.voiceVol = am.callMethod<jint>("getStreamVolume", "(I)I", 0); // STREAM_VOICE_CALL
    s_savedAudio.ringVol  = am.callMethod<jint>("getStreamVolume", "(I)I", 2); // STREAM_RING
    s_savedAudio.musicVol = am.callMethod<jint>("getStreamVolume", "(I)I", 3); // STREAM_MUSIC
    s_savedAudio.speakerphoneOn = am.callMethod<jboolean>("isSpeakerphoneOn", "()Z");
    s_savedAudio.commDeviceId = -1;

    if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
        QJniObject dev = am.callObjectMethod(
            "getCommunicationDevice", "()Landroid/media/AudioDeviceInfo;");
        if (dev.isValid()) {
            s_savedAudio.commDeviceId = dev.callMethod<jint>("getId", "()I");
        }
    }

    QJniEnvironment env;
    if (env->ExceptionCheck()) env->ExceptionClear();

    s_isAudioStateSaved = true;
    qDebug() << "@@@sound [AudioState] Saved: mode=" << s_savedAudio.mode
             << "voice=" << s_savedAudio.voiceVol
             << "music=" << s_savedAudio.musicVol
             << "ring=" << s_savedAudio.ringVol
             << "speaker=" << s_savedAudio.speakerphoneOn
             << "devId=" << s_savedAudio.commDeviceId;
}

void restoreAudio()
{
    // Инвалидируем все отложенные таймеры изменения громкости
    s_audioStateGen.fetch_add(1, std::memory_order_acq_rel);

    if (!s_isAudioStateSaved) return;
    s_isAudioStateSaved = false;

    QJniObject am = getAndroidAudioManager();
    if (!am.isValid()) return;

    // 1. Возвращаем исходную громкость всех потоков
    am.callMethod<void>("setStreamVolume", "(III)V", 0, s_savedAudio.voiceVol, 0);
    am.callMethod<void>("setStreamVolume", "(III)V", 2, s_savedAudio.ringVol, 0);
    am.callMethod<void>("setStreamVolume", "(III)V", 3, s_savedAudio.musicVol, 0);

    // 2. Восстанавливаем маршрутизацию аудиоустройства (Android 12+)
    if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
        if (s_savedAudio.commDeviceId != -1) {
            QJniObject devicesList = am.callObjectMethod(
                "getAvailableCommunicationDevices", "()Ljava/util/List;");
            if (devicesList.isValid()) {
                jint count = devicesList.callMethod<jint>("size", "()I");
                for (jint i = 0; i < count; ++i) {
                    QJniObject dev = devicesList.callObjectMethod("get", "(I)Ljava/lang/Object;", i);
                    if (dev.isValid() && dev.callMethod<jint>("getId", "()I") == s_savedAudio.commDeviceId) {
                        am.callMethod<jboolean>(
                            "setCommunicationDevice", "(Landroid/media/AudioDeviceInfo;)Z", dev.object());
                        break;
                    }
                }
            }
        } else {
            am.callMethod<void>("clearCommunicationDevice", "()V");
        }
    }

    am.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(s_savedAudio.speakerphoneOn));

    // 3. Возвращаем исходный AudioManager Mode
    am.callMethod<void>("setMode", "(I)V", s_savedAudio.mode);

    QJniEnvironment env;
    if (env->ExceptionCheck()) env->ExceptionClear();

    qDebug() << "@@@sound [AudioState] Restored: mode=" << s_savedAudio.mode
             << "voice=" << s_savedAudio.voiceVol
             << "music=" << s_savedAudio.musicVol
             << "ring=" << s_savedAudio.ringVol;
}
#else
void saveAudio() {}
void restoreAudio() {}
#endif

void setSpeakerVolumePercentage(bool inCall, int percentage, bool speakerphone)
{
    qDebug() << "@@@sound setSpeakerVolumePercentage" << inCall << percentage << speakerphone;
#ifdef Q_OS_ANDROID
    QJniObject am = getAndroidAudioManager();
    if (!am.isValid()) return;

    jint STREAM_VOICE = 0; // AudioManager.STREAM_VOICE_CALL
    jint STREAM_RING = 2;  // AudioManager.STREAM_RING
    jint STREAM_MUSIC = 3; // AudioManager.STREAM_MUSIC

    int clampedPercent = std::clamp(percentage, 0, 100);

    if (inCall) {
        // Меняем ТОЛЬКО громкость потока звонка без повторного вызова setCommunicationDevice,
        // иначе AAudio/Oboe рвет активный поток с ErrorDisconnected!
        uint32_t currentGen = s_audioStateGen.load(std::memory_order_acquire);
        QTimer::singleShot(150, qApp, [clampedPercent, STREAM_VOICE, currentGen]() {
            if (s_audioStateGen.load(std::memory_order_acquire) != currentGen) return;

            QJniObject localAm = getAndroidAudioManager();
            if (!localAm.isValid()) return;

            jint maxVol = localAm.callMethod<jint>("getStreamMaxVolume", "(I)I", STREAM_VOICE);
            if (maxVol > 0) {
                jint target = std::clamp((clampedPercent * maxVol + 50) / 100, 0, maxVol);
                localAm.callMethod<void>("setStreamVolume", "(III)V", STREAM_VOICE, target, 0);
            }
            QJniEnvironment env;
            if (env->ExceptionCheck()) env->ExceptionClear();
        });
    } else {
        jint streams[] = { STREAM_MUSIC, STREAM_RING };
        for (jint stream : streams) {
            jint maxVol = am.callMethod<jint>("getStreamMaxVolume", "(I)I", stream);
            if (maxVol > 0) {
                jint target = std::clamp((clampedPercent * maxVol + 50) / 100, 0, maxVol);
                am.callMethod<void>("setStreamVolume", "(III)V", stream, target, 0);
            }
        }
    }

    QJniEnvironment env;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
#else
    Q_UNUSED(inCall);
    Q_UNUSED(percentage);
    Q_UNUSED(speakerphone);
#endif
}

#ifdef Q_OS_ANDROID
static QJniObject s_androidMediaPlayer;
#endif
void playAndroidResSound(const QString &fileName, bool loop, bool isEarpiece)
{
#ifdef Q_OS_ANDROID
    qWarning() << "@@@sound====================================================================================" << fileName;
    if (s_androidMediaPlayer.isValid()) {
        s_androidMediaPlayer.callMethod<void>("stop", "()V");
        s_androidMediaPlayer.callMethod<void>("release", "()V");
        s_androidMediaPlayer = QJniObject();
    }

    if (fileName.isEmpty()) return;

    QString cleanName = QFileInfo(fileName).fileName();
    QStringList possiblePaths = {
        ":/" + cleanName,
        ":/TeleLoc/" + cleanName,
        ":/qt/qml/TeleLoc/" + cleanName
    };

    QString validQrcPath;
    for (const QString &path : possiblePaths) {
        if (QFile::exists(path)) {
            validQrcPath = path;
            break;
        }
    }

    if (validQrcPath.isEmpty()) {
        qWarning() << "@@@ [MediaPlayer] Файл не найден в ресурсах:" << cleanName;
        return;
    }

    QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QDir().mkpath(cacheDir);
    QString localPath = cacheDir + "/" + cleanName;

    // Перезаписываем файл в кэш, чтобы исключить битый пустой файл от прошлых тестов
    QFile::remove(localPath);
    QFile resFile(validQrcPath);
    if (resFile.open(QIODevice::ReadOnly)) {
        QFile outFile(localPath);
        if (outFile.open(QIODevice::WriteOnly)) {
            outFile.write(resFile.readAll());
            outFile.close();
        }
        resFile.close();
    }

    // Открываем файл через QFile, чтобы получить системный дескриптор (fd)
    QFile audioFile(localPath);
    if (!audioFile.open(QIODevice::ReadOnly)) {
        qWarning() << "@@@ [MediaPlayer] Не удалось открыть файл из кэша:" << localPath;
        return;
    }

    int fd = audioFile.handle();
    if (fd < 0) {
        qWarning() << "@@@ [MediaPlayer] Некорректный файловый дескриптор";
        return;
    }

    // Оборачиваем дескриптор в Java ParcelFileDescriptor.fromFd(int)
    QJniObject pfd = QJniObject::callStaticObjectMethod(
        "android/os/ParcelFileDescriptor",
        "fromFd",
        "(I)Landroid/os/ParcelFileDescriptor;",
        static_cast<jint>(fd)
        );

    if (!pfd.isValid()) {
        qWarning() << "@@@ [MediaPlayer] Не удалось создать ParcelFileDescriptor";
        return;
    }

    QJniObject fileDescriptor = pfd.callObjectMethod(
        "getFileDescriptor",
        "()Ljava/io/FileDescriptor;"
        );

    QJniObject player("android/media/MediaPlayer", "()V");
    if (!player.isValid() || !fileDescriptor.isValid()) return;

    QJniObject attrBuilder("android/media/AudioAttributes$Builder", "()V");
    if (attrBuilder.isValid()) {
        // 1 = USAGE_MEDIA (всегда играет через основной динамик громко)
        jint usage = isEarpiece ? 2 : 1;
        jint contentType = isEarpiece ? 1 : 2;

        attrBuilder = attrBuilder.callObjectMethod("setUsage", "(I)Landroid/media/AudioAttributes$Builder;", usage);
        attrBuilder = attrBuilder.callObjectMethod("setContentType", "(I)Landroid/media/AudioAttributes$Builder;", contentType);
        QJniObject audioAttrs = attrBuilder.callObjectMethod("build", "()Landroid/media/AudioAttributes;");

        if (audioAttrs.isValid()) {
            player.callMethod<void>("setAudioAttributes", "(Landroid/media/AudioAttributes;)V", audioAttrs.object());
        }
    }

    // Передаём FileDescriptor вместо строкового пути
    player.callMethod<void>("setDataSource", "(Ljava/io/FileDescriptor;)V", fileDescriptor.object());
    player.callMethod<void>("setLooping", "(Z)V", static_cast<jboolean>(loop));
    player.callMethod<void>("prepare", "()V");
    player.callMethod<void>("setVolume", "(FF)V", 1.0f, 1.0f);
    player.callMethod<void>("start", "()V");

    // Закрываем Java-обёртку PFD (MediaPlayer уже продублировал дескриптор внутри себя)
    pfd.callMethod<void>("close", "()V");

    QJniEnvironment env;
    if (env->ExceptionCheck()) {
        env->ExceptionDescribe();
        env->ExceptionClear();
        qWarning() << "@@@ [MediaPlayer] Ошибка Java при запуске через FileDescriptor!";
        return;
    }

    jboolean isPlaying = player.callMethod<jboolean>("isPlaying", "()Z");
    qDebug() << "@@@ [MediaPlayer] Статус воспроизведения (isPlaying):" << isPlaying;

    s_androidMediaPlayer = player;
#else
    Q_UNUSED(fileName);
    Q_UNUSED(loop);
    Q_UNUSED(isEarpiece);
#endif
}
void stopAndroidResSound()
{
#ifdef Q_OS_ANDROID
    playAndroidResSound(QString(), false, false);
#endif
}

void playRing()
{
    saveAudio(); // Сохраняем громкость медиа/рингтона до того, как поднимем их до 100%
    setSpeakerVolumePercentage(false, 100, false);
    playAndroidResSound("ringtone.ogg", true, false);
}

void playRingBack()
{
    saveAudio(); // Сохраняем громкость до включения гудков в ушной динамик
    setSpeakerVolumePercentage(true, 80, false);
    playAndroidResSound("ringback.ogg", true, true);
}

void playBusy()
{
    setSpeakerVolumePercentage(true, 80, false);
    playAndroidResSound("busy.ogg", false, true);
    QTimer::singleShot(5000, netEngine, []() { playStop(); });
}

void playStop()
{
    stopAndroidResSound();
    // Если звонок так и не начался (отбой на этапе гудков), восстанавливаем аудио сразу
    restoreAudio();
}
#ifdef Q_OS_ANDROID
static void setAndroidSpeakerRoute(QJniObject &audioManager, bool useLoudspeaker)
{
    if (!audioManager.isValid()) return;

    // Для Android 12+ (API 31+) используем современный API маршрутизации
    if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
        if (useLoudspeaker) {
            QJniObject devicesList = audioManager.callObjectMethod(
                "getAvailableCommunicationDevices", "()Ljava/util/List;");
            if (devicesList.isValid()) {
                jint count = devicesList.callMethod<jint>("size", "()I");
                for (jint i = 0; i < count; ++i) {
                    QJniObject deviceInfo = devicesList.callObjectMethod(
                        "get", "(I)Ljava/lang/Object;", i);
                    if (deviceInfo.isValid()) {
                        // 2 = AudioDeviceInfo.TYPE_BUILTIN_SPEAKER (основной громкий динамик)
                        jint type = deviceInfo.callMethod<jint>("getType", "()I");
                        if (type == 2) {
                            jboolean ok = audioManager.callMethod<jboolean>(
                                "setCommunicationDevice",
                                "(Landroid/media/AudioDeviceInfo;)Z",
                                deviceInfo.object());
                            qDebug() << "@@@ [Audio] setCommunicationDevice(SPEAKER) result:" << ok;
                            break;
                        }
                    }
                }
            }
        } else {
            audioManager.callMethod<void>("clearCommunicationDevice", "()V");
        }
    }

    // Дублируем старым методом для совместимости
    audioManager.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(useLoudspeaker));

    QJniEnvironment env;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
}

#endif
void getSpeakerVolumePercentage(bool* inCall, int* percentage, bool* speakerphone)
{
    // Значения по умолчанию (в том числе для Windows / десктопа)
    if (inCall) *inCall = false;
    if (percentage) *percentage = 0;
    if (speakerphone) *speakerphone = false;

#ifdef Q_OS_ANDROID
    if (!audioManager.isValid()) {
        initAudioManager();
        if (!audioManager.isValid()) return;
    }

    jint MODE_IN_COMMUNICATION = 3; // AudioManager.MODE_IN_COMMUNICATION
    jint MODE_IN_CALL = 2;          // AudioManager.MODE_IN_CALL
    jint STREAM_VOICE = 0;          // AudioManager.STREAM_VOICE_CALL
    jint STREAM_MUSIC = 3;          // AudioManager.STREAM_MUSIC

    // 1. Определяем режим (в звонке или нет)
    jint currentMode = audioManager.callMethod<jint>("getMode", "()I");
    bool isInCall = (currentMode == MODE_IN_COMMUNICATION || currentMode == MODE_IN_CALL);
    if (inCall) {
        *inCall = isInCall;
    }

    // 2. Определяем громкость в процентах в зависимости от активного режима
    jint targetStream = isInCall ? STREAM_VOICE : STREAM_MUSIC;
    jint currentVol = audioManager.callMethod<jint>("getStreamVolume", "(I)I", targetStream);
    jint maxVol = audioManager.callMethod<jint>("getStreamMaxVolume", "(I)I", targetStream);

    if (percentage && maxVol > 0) {
        // Округляем до ближайшего целого процента (обратная формула к (percent * maxVol + 50) / 100)
        *percentage = std::clamp((currentVol * 100 + maxVol / 2) / maxVol, 0, 100);
    }

    // 3. Определяем, включена ли громкая связь (основной динамик)
    bool isSpeakerOn = false;
    if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
        QJniObject commDevice = audioManager.callObjectMethod(
            "getCommunicationDevice", "()Landroid/media/AudioDeviceInfo;");
        if (commDevice.isValid()) {
            // AudioDeviceInfo.TYPE_BUILTIN_SPEAKER == 2
            isSpeakerOn = (commDevice.callMethod<jint>("getType", "()I") == 2);
        } else {
            // Фолбэк, если устройство через setCommunicationDevice явно не задано
            isSpeakerOn = audioManager.callMethod<jboolean>("isSpeakerphoneOn", "()Z");
        }
    } else {
        isSpeakerOn = audioManager.callMethod<jboolean>("isSpeakerphoneOn", "()Z");
    }

    if (speakerphone) {
        *speakerphone = isSpeakerOn;
    }

    QJniEnvironment env;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
#endif
}
bool savedInCall;
int savedPercentage;
bool savedSpeakerPhone;
Q_INVOKABLE void AudioEngine::setSpeakerPhone(bool b) {
 //   useSpeakerPhone = b;
 //   setSpeakerVolumePercentage(true, m_speakerLevel, useSpeakerPhone);
    int level =  b ? 80:25;
    setSpeakerLevel(level, false, true);
    level= b? 90 : 50;
    setMicLevel(level , false, true);
    //emit initSpeakerLevel(level);
}

void AudioEngine::setFilter1(bool b)
{
    filter1 = b;
}
