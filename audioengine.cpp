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
#ifdef Q_OS_ANDROID
QJniObject audioManager;
jint maxSpeakVolume, maxMusicVolume;
jint VOICE_STREAM_TYPE, MUSIC_STREAM_TYPE, RING_STREAM_TYPE;
static void setAndroidSpeakerRoute(QJniObject &audioManager, bool useLoudspeaker);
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
    //initConfigLevels();
    qWarning() << "@@@sound startRecording write=" << m_writeToFile << "speaker=" << m_speakerLevel;
    //saveAudio();
    qDebug() << "@@@sound Syatem audio saved";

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
            saveAudio();
            m_worker->startAudio();
        }, Qt::QueuedConnection);
    speakSecs = 0;
}

void AudioEngine::stop()
{
    qDebug() << "@@@sound [Controller] Requesting audio stop";
    QMetaObject::invokeMethod(m_worker, &AudioWorker::stopAudio, Qt::QueuedConnection);
    speakerTimer.stop();
    netEngine->closeCallDialog();
    restoreAudio();
    qDebug() << "@@@sound Syatem audio restored";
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
        emit remoteSetMicLevel(level);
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
        if (m_sampleCounter)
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
#endif

void AudioWorker::setAndroidVoipMode(bool enable, int audioSessionId)
{
#ifdef Q_OS_ANDROID
    qWarning() << "@@@sound setAndroidVoipMode init. Enable:" << enable << "SessionID:" << audioSessionId;
    QJniEnvironment env;
    if (!env.isValid()) return;

    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) return;

    QJniObject audioServiceString = QJniObject::getStaticObjectField(
        "android/content/Context", "AUDIO_SERVICE", "Ljava/lang/String;");
    if (!audioServiceString.isValid()) return;

    QJniObject audioManager = context.callObjectMethod(
        "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", audioServiceString.object());
    if (!audioManager.isValid()) return;

    // 1. Переключаем режим связи и маршрут динамика только при первичном старте (sessionId == 0) или при выключении
    if (!enable || audioSessionId == 0) {
        int mode = enable ? 3 : 0; // 3 = MODE_IN_COMMUNICATION, 0 = MODE_NORMAL
        audioManager.callMethod<void>("setMode", "(I)V", mode);

        // Современная маршрутизация для Android 12+ (API 31+)
        if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
            if (enable) {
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
                                qDebug() << "@@@sound setCommunicationDevice(SPEAKER) result:" << ok;
                                break;
                            }
                        }
                    }
                }
            } else {
                audioManager.callMethod<void>("clearCommunicationDevice", "()V");
            }
        }

        // Дублируем для совместимости со старыми версиями Android
        audioManager.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(enable));

        // При включении выводим системную громкость потока звонка (0 = STREAM_VOICE_CALL) на максимум
        if (enable) {
            jint maxVoiceVol = audioManager.callMethod<jint>("getStreamMaxVolume", "(I)I", 0);
            if (maxVoiceVol > 0) {
                audioManager.callMethod<void>("setStreamVolume", "(III)V", 0, maxVoiceVol, 0);
            }
        }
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

        compressedChunk.resize(static_cast<int>(m_udpReceiver->pendingDatagramSize()));
        m_udpReceiver->readDatagram(compressedChunk.data(), compressedChunk.size(), &senderAddress, &senderPort);
        if (compressedChunk.isEmpty()) continue;

        speakerDataCount++;
        wasSound = true;

        if (m_isEchoTestMode && m_udpSender) {
            m_udpSender->writeDatagram(compressedChunk, senderAddress, 28002);
            continue;
        }

        QByteArray pcmChunk;
        int maxFrameSize = 960;
        pcmChunk.resize(maxFrameSize * sizeof(short));

        if (m_opusDecoder) {
            int decodedSamples = opus_decode(
                reinterpret_cast<OpusDecoder*>(m_opusDecoder),
                reinterpret_cast<const unsigned char*>(compressedChunk.constData()),
                compressedChunk.size(),
                reinterpret_cast<short*>(pcmChunk.data()),
                maxFrameSize,
                0
                );

            if (decodedSamples > 0) {
                pcmChunk.resize(decodedSamples * sizeof(short));
                if (m_writeToFile) {
                    openFiles();
                    m_unixFileReceiverNet.write(pcmChunk);
                    m_unixSizeReceiverNet += pcmChunk.size();
                }
            } else {
                continue;
            }
        } else {
            continue;
        }

        int samplesCount = pcmChunk.size() / sizeof(short);
        m_sampleCounter += samplesCount;
        short *pcmPtr = reinterpret_cast<short*>(pcmChunk.data());

        // Замер пиковой громкости для шкалы интерфейса и накопление энергии сигнала
        int maxAmp = 0;
        for (int i = 0; i < samplesCount; ++i) {
            int sample = pcmPtr[i];
            if (sample < 0) sample = -sample;
            if (sample > maxAmp) maxAmp = sample;
            m_sumSample += sample;
            if (m_preventWhistle) {
                m_yearlySampleSum += sample;
            }
        }

        int currentVolume = (maxAmp * 100) / 32767;
        emit speakerVolumeMeasured(currentVolume);

        // Проверка энергетического лимита за секунду с 5-секундной паузой на затухание
        if (m_preventWhistle && m_sampleCounter >= 16000) {
            if (m_cooldownSeconds > 0) {
                m_cooldownSeconds--;
                qDebug() << "@@@sound [DSP] Ждем затухания шума. Осталось секунд:" << m_cooldownSeconds
                         << "Текущая сумма:" << m_yearlySampleSum;

                if (m_yearlySampleSum <= m_whistleLimit) {
                    m_cooldownSeconds = 0;
                }
            } else {
                if (m_yearlySampleSum > m_whistleLimit) {
                    qWarning() << "@@@sound [DSP] Перегрузка! Сумма:" << m_yearlySampleSum << "Снижаем громкость вдвое.";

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
         //   m_sampleCounter = 0;
        }

        // КИХ-фильтр сглаживания (мягкий срез высоких частот)
        if (samplesCount > 2) {
            QByteArray filterCopy = pcmChunk;
            const short *srcPtr = reinterpret_cast<const short*>(filterCopy.constData());
            for (int i = 1; i < samplesCount - 1; ++i) {
                int smoothed = (static_cast<int>(srcPtr[i - 1]) +
                                static_cast<int>(srcPtr[i]) +
                                static_cast<int>(srcPtr[i + 1])) / 3;
                pcmPtr[i] = static_cast<short>(smoothed);
            }
        }

        // Применение коэффициента авто-глушителя и дуплексного демпинга
        float finalFactor = 1.0f;
        if (m_preventWhistle) {
            finalFactor = m_autoVolumeAttenuator;
        }
        if (m_micLevel == 0) {
            finalFactor *= 0.4f;
        }

        if (finalFactor < 1.0f) {
            for (int i = 0; i < samplesCount; ++i) {
                int adjusted = static_cast<int>(pcmPtr[i] * finalFactor);
                pcmPtr[i] = static_cast<short>(std::clamp(adjusted, -32768, 32767));
            }
        }

        if (m_writeToFile) {
            openFiles();
            m_unixFileReceiverOut.write(pcmChunk);
            m_unixSizeReceiverOut += pcmChunk.size();
        }

        // Отправляем кадр в джиттер-очередь для асинхронного чтения через onAudioReady
        {
            QMutexLocker locker(&m_bufferMutex);
            m_jitterBuffer.enqueue(pcmChunk);
            if (m_jitterBuffer.size() > 15) {
                m_jitterBuffer.dequeue();
            }
        }
    }
}

    void AudioWorker::initAudio(const QString &targetIp)
    {
        m_targetIp = targetIp;

        // Сбрасываем переменные энергетического детектора перед новым разговором
        m_autoVolumeAttenuator = 1.0f;
        m_maxAttenuatorLimit = 1.0f;
        m_cooldownSeconds = 0;
        m_yearlySampleSum = 0;
        m_sampleCounter = 0;

        if (!m_udpReceiver) {
            m_udpReceiver = new QUdpSocket(this);
            m_udpReceiver->bind(QHostAddress::AnyIPv4, 28002);
            connect(m_udpReceiver, &QUdpSocket::readyRead, this, &AudioWorker::onReadyReadUdp);
        }
        if (!m_udpSender) {
            m_udpSender = new QUdpSocket(this);
        }

        initOpus();

#if defined(Q_OS_ANDROID)
        qDebug() << "@@@ [Oboe] Начало инициализации аудиопотоков...";

        // 1. Запускаем Foreground-сервис для защиты звука при погашенном экране
        setAndroidCallForegroundService(true);

        // 2. Переводим систему в режим связи ДО открытия потоков Oboe
        setAndroidVoipMode(true, 0);

        // Освобождаем старые потоки, если они остались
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

        // ------------------------------------------------------------------------
        // ШАГ 1: МИКРОФОН (Стабильный конфиг без SessionId::Allocate)
        // ------------------------------------------------------------------------
        oboe::AudioStreamBuilder recorderBuilder;
        recorderBuilder.setDirection(oboe::Direction::Input);
        recorderBuilder.setPerformanceMode(oboe::PerformanceMode::None);
        recorderBuilder.setSharingMode(oboe::SharingMode::Shared);
//        recorderBuilder.setSampleRate(44100);
        recorderBuilder.setSampleRate(isTablet ? 44100 : 16000);
        recorderBuilder.setInputPreset(/*isTablet ? oboe::InputPreset::Unprocessed :*/ oboe::InputPreset::VoiceCommunication);

        recorderBuilder.setChannelCount(1);
        recorderBuilder.setFormat(oboe::AudioFormat::I16);
//        recorderBuilder.setInputPreset(oboe::InputPreset::Unprocessed);
        recorderBuilder.setDataCallback(this);
        recorderBuilder.setErrorCallback(this);

        oboe::Result recResult = recorderBuilder.openManagedStream(m_recordingStream);
        if (recResult != oboe::Result::OK || !m_recordingStream) {
            qCritical() << "@@@ [Oboe] КРИТИЧЕСКАЯ ОШИБКА: Микрофон не открылся:" << oboe::convertToText(recResult);
            return;
        }

        int32_t recBurstSize = m_recordingStream->getFramesPerBurst();
        m_recordingStream->setBufferSizeInFrames(recBurstSize * 8);

        // ------------------------------------------------------------------------
        // ШАГ 2: ДИНАМИК (Shared + None для синхронного write() без FilterAudioStream)
        // ------------------------------------------------------------------------
        oboe::AudioStreamBuilder playbackBuilder;
        playbackBuilder.setDirection(oboe::Direction::Output);
        playbackBuilder.setPerformanceMode(oboe::PerformanceMode::None);
        playbackBuilder.setSharingMode(oboe::SharingMode::Shared);
        playbackBuilder.setSampleRate(16000);
        playbackBuilder.setChannelCount(1);
        playbackBuilder.setFormat(oboe::AudioFormat::I16);
        playbackBuilder.setUsage(oboe::Usage::VoiceCommunication);
        playbackBuilder.setContentType(oboe::ContentType::Speech);
        playbackBuilder.setErrorCallback(this);
playbackBuilder.setDataCallback(this);
        oboe::Result playResult = playbackBuilder.openManagedStream(m_playbackStream);
        if (playResult != oboe::Result::OK || !m_playbackStream) {
            qCritical() << "@@@ [Oboe] КРИТИЧЕСКАЯ ОШИБКА: Динамик не открылся:" << oboe::convertToText(playResult);
            return;
        }

        int32_t playBurstSize = m_playbackStream->getFramesPerBurst();
        m_playbackStream->setBufferSizeInFrames(playBurstSize * 6);

        qDebug() << "@@@ [Oboe] Инициализация потоков завершена успешно!";

#else
        // НАСТРОЙКА QT MULTIMEDIA ДЛЯ ДЕСКТОПА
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

void AudioWorker::startAudio()
{

    qDebug() << "@@@ [Worker] Запуск воспроизведения звука Oboe...";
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
    // 1. Остановка Oboe потоков воспроизведения и записи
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
#else
    // 1. Останавливаем таймер обработки буферов на Десктопе
    if (m_playbackTimer) {
        m_playbackTimer->stop();
        m_playbackTimer->deleteLater();
        m_playbackTimer = nullptr;
    }

    // 2. Отключаем и уничтожаем микрофон на Десктопе
    if (m_audioInputDevice) {
        m_audioInputDevice->disconnect(this);
        m_audioInputDevice = nullptr;
    }
    if (m_audioSource) {
        m_audioSource->stop();
        m_audioSource->deleteLater();
        m_audioSource = nullptr;
    }

    // 3. Останавливаем динамик на Десктопе
    if (m_audioSink) {
        m_audioSink->stop();
        m_audioSink->deleteLater();
        m_audioSink = nullptr;
    }
    m_audioOutputDevice = nullptr;
#endif

    // 4. Закрываем и сохраняем отладочные файлы (.wav)
    setWriteToFile(false);

    // 5. Разрушаем кодеки Opus
    freeOpus();

    // 6. Освобождаем сетевые сокеты
    if (m_udpReceiver) {
        m_udpReceiver->close();
        m_udpReceiver->deleteLater();
        m_udpReceiver = nullptr;
    }
    if (m_udpSender) {
        m_udpSender->close();
        m_udpSender->deleteLater();
        m_udpSender = nullptr;
    }

    // Очищаем внутренние буферы
    {
        QMutexLocker locker(&m_bufferMutex);
        m_jitterBuffer.clear();
    }

    // Переводим аудиосистему Android обратно в штатный режим (Normal)
    setAndroidVoipMode(false, 0);
    setAndroidCallForegroundService(false);
}

#if defined(Q_OS_ANDROID)
// ============================================================================
// ВЫСОКОПРИОРИТЕТНЫЕ КОЛЛБЭКИ GOOGLE OBOE (РАБОТАЮТ В ПОТОКЕ ANDROID AUDIO)
// ============================================================================
#include <algorithm>
#include <cmath>

oboe::DataCallbackResult AudioWorker::onAudioReady(oboe::AudioStream *audioStream, void *audioData, int32_t numFrames)
{
    if (!audioData || numFrames <= 0) {
        return oboe::DataCallbackResult::Continue;
    }

    int bytesNeeded = numFrames * sizeof(short);

    // ------------------------------------------------------------------------
    // ОБРАБОТКА ВВОДА: Микрофон (Ресемплинг + Усиление до Opus)
    // ------------------------------------------------------------------------
    if (audioStream->getDirection() == oboe::Direction::Input) {
        if (m_isMuted) return oboe::DataCallbackResult::Continue;

        QByteArray data16k;
        float micGain = (static_cast<float>(m_micLevel) / 100.0f) * (isTablet ? 4.5f : 1.5f);

        if (isTablet) {
            const short *inputBuffer44k = reinterpret_cast<const short*>(audioData);
            int samples16kCount = static_cast<int>(numFrames * 16000.0f / 44100.0f);
            data16k.resize(samples16kCount * sizeof(short));
            short *data16kPtr = reinterpret_cast<short*>(data16k.data());

            for (int i = 0; i < samples16kCount; ++i) {
                int srcIndex = static_cast<int>(i * 44100.0f / 16000.0f);
                int rawSample = (srcIndex < numFrames) ? inputBuffer44k[srcIndex] : 0;
                data16kPtr[i] = static_cast<short>(std::clamp(static_cast<int>(rawSample * micGain), -32768, 32767));
            }
        } else {
            const short *inputBuffer16k = reinterpret_cast<const short*>(audioData);
            data16k.resize(numFrames * sizeof(short));
            short *data16kPtr = reinterpret_cast<short*>(data16k.data());

            for (int i = 0; i < numFrames; ++i) {
                data16kPtr[i] = static_cast<short>(std::clamp(static_cast<int>(inputBuffer16k[i] * micGain), -32768, 32767));
            }
        }
        // ... далее запись в файл и отправка в Opus без изменений ...
//--------------------------------------------
        if (m_writeToFile) {
            openFiles();
            m_unixFileSenderIn.write(data16k);
            m_unixSizeSenderIn += data16k.size();
            m_unixFileSenderNet.write(data16k);
            m_unixSizeSenderNet += data16k.size();
        }

        static QByteArray micAccumulator;
        micAccumulator.append(data16k);

        while (micAccumulator.size() >= 640) {
            QByteArray chunk = micAccumulator.left(640);
            micAccumulator.remove(0, 640);

            if (m_opusEncoder && m_udpSender && !m_targetIp.isEmpty()) {
                QByteArray compressed;
                compressed.resize(4000);

                int compressedBytes = opus_encode(
                    reinterpret_cast<OpusEncoder*>(m_opusEncoder),
                    reinterpret_cast<const opus_int16*>(chunk.constData()),
                    320,
                    reinterpret_cast<unsigned char*>(compressed.data()),
                    compressed.size()
                    );

                if (compressedBytes > 0) {
                    compressed.resize(compressedBytes);
                    m_udpSender->writeDatagram(compressed, QHostAddress(m_targetIp), 28002);
                }
            }
        }
    }

    // ------------------------------------------------------------------------
    // ПОТОК ДИНАМИКА: Чтение из джиттер-буфера (для работы нужен setDataCallback)
    // ------------------------------------------------------------------------
    if (audioStream->getDirection() == oboe::Direction::Output) {
        short *outputBuffer = reinterpret_cast<short*>(audioData);
        int samplesNeeded = numFrames;

        static QByteArray staticPlaybackBuffer;
        static bool isJitterBuffering = true;

        {
            QMutexLocker locker(&m_bufferMutex);
            while (!m_jitterBuffer.isEmpty()) {
                staticPlaybackBuffer.append(m_jitterBuffer.dequeue());
            }
        }

        int bytesAvailable = staticPlaybackBuffer.size();
        int samplesAvailable = bytesAvailable / sizeof(short);

        if (isTablet) {
            if (isJitterBuffering) {
                if (samplesAvailable < samplesNeeded * 6) {
                    memset(outputBuffer, 0, bytesNeeded);
                    return oboe::DataCallbackResult::Continue;
                }
                isJitterBuffering = false;
            }
        }

        if (samplesAvailable >= samplesNeeded) {
            const short *framePtr = reinterpret_cast<const short*>(staticPlaybackBuffer.constData());
            // Даём лёгкий буст 1.5x на выходе для уверенной громкости
            float speakerFactor = (static_cast<float>(m_speakerLevel) / 100.0f) * 1.5f;

            for (int i = 0; i < samplesNeeded; ++i) {
                int outSample = static_cast<int>(framePtr[i] * speakerFactor);
                outputBuffer[i] = static_cast<short>(std::clamp(outSample, -32768, 32767));
            }

            staticPlaybackBuffer.remove(0, bytesNeeded);
        } else {
            memset(outputBuffer, 0, bytesNeeded);
            if (isTablet) {
                isJitterBuffering = true;
            }
        }
    }

    return oboe::DataCallbackResult::Continue;
}
void AudioWorker::onErrorAfterClose(oboe::AudioStream *audioStream, oboe::Result error)
{
    Q_UNUSED(audioStream);
    qWarning() << "@@@ [Oboe] Stream closed with error:" << oboe::convertToText(error);

    // Ни в коем случае не вызываем здесь initAudio() или reset() напрямую,
    // так как внутренний поток Oboe еще завершает работу с этим объектом.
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
        opus_encoder_ctl(reinterpret_cast<OpusEncoder*>(m_opusEncoder), OPUS_SET_BITRATE(16000));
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
        emit remoteSetSpeakerLevel(level);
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
void setSpeakerVolumePercentage(bool inCall, int percentage, bool speakerphone)
{
    //speakerphone = true;
    qDebug() << "@@@sound setSpeakerVolumePercentage" << inCall << percentage << speakerphone;
#ifdef Q_OS_ANDROID
    if (!audioManager.isValid()) {
        initAudioManager();
        if (!audioManager.isValid()) return;
    }

    jint MODE_IN_COMMUNICATION = 3; // AudioManager.MODE_IN_COMMUNICATION
    jint MODE_NORMAL = 0;           // AudioManager.MODE_NORMAL
    jint STREAM_VOICE = 0;          // AudioManager.STREAM_VOICE_CALL
    jint STREAM_RING = 2;           // AudioManager.STREAM_RING
    jint STREAM_MUSIC = 3;          // AudioManager.STREAM_MUSIC

    int clampedPercent = std::clamp(percentage, 0, 100);

    if (inCall) {
        audioManager.callMethod<void>("setMode", "(I)V", MODE_IN_COMMUNICATION);

        // Современная маршрутизация на основной динамик (Android 12+)
        if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
            if (speakerphone) {
                QJniObject devicesList = audioManager.callObjectMethod(
                    "getAvailableCommunicationDevices", "()Ljava/util/List;");
                if (devicesList.isValid()) {
                    jint count = devicesList.callMethod<jint>("size", "()I");
                    for (jint i = 0; i < count; ++i) {
                        QJniObject dev = devicesList.callObjectMethod("get", "(I)Ljava/lang/Object;", i);
                        if (dev.isValid() && dev.callMethod<jint>("getType", "()I") == 2) {
                            audioManager.callMethod<jboolean>(
                                "setCommunicationDevice", "(Landroid/media/AudioDeviceInfo;)Z", dev.object());
                            break;
                        }
                    }
                }
            } else {
                audioManager.callMethod<void>("clearCommunicationDevice", "()V");
            }
        }
        audioManager.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(speakerphone));

        // Привязываем таймер к qApp (главный поток), чтобы избежать ошибок QThread
        QTimer::singleShot(150, qApp, [clampedPercent, STREAM_VOICE]() {
            if (!audioManager.isValid()) return;
            jint maxVol = audioManager.callMethod<jint>("getStreamMaxVolume", "(I)I", STREAM_VOICE);
            if (maxVol > 0) {
                jint target = std::clamp((clampedPercent * maxVol + 50) / 100, 0, maxVol);
                audioManager.callMethod<void>("setStreamVolume", "(III)V", STREAM_VOICE, target, 0);
            }
            QJniEnvironment env;
            if (env->ExceptionCheck()) env->ExceptionClear();
        });
    } else {
        // Режим ожидания / рингтона
        if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
            audioManager.callMethod<void>("clearCommunicationDevice", "()V");
        }
        audioManager.callMethod<void>("setSpeakerphoneOn", "(Z)V", false);
        audioManager.callMethod<void>("setMode", "(I)V", MODE_NORMAL);

        jint streams[] = { STREAM_MUSIC, STREAM_RING };
        for (jint stream : streams) {
            jint maxVol = audioManager.callMethod<jint>("getStreamMaxVolume", "(I)I", stream);
            if (maxVol > 0) {
                jint target = std::clamp((clampedPercent * maxVol + 50) / 100, 0, maxVol);
                audioManager.callMethod<void>("setStreamVolume", "(III)V", stream, target, 0);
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
    setSpeakerVolumePercentage(false, 100, false); // Переводим в MODE_NORMAL и поднимаем STREAM_RING
    playAndroidResSound("ringtone.ogg", true, false); // isEarpiece = false -> основной динамик

}

void playRingBack()
{
    setSpeakerVolumePercentage(true, 80, false); // Режим связи, ушной динамик
    playAndroidResSound("ringback.ogg", true, true); // isEarpiece = true -> ушной динамик

}

void playBusy()
{
    setSpeakerVolumePercentage(true, 80, false); // Режим связи, ушной динамик
    playAndroidResSound("busy.ogg", false, true); // Однократно (loop = false)
    QTimer::singleShot(5000, netEngine, []() {playStop();});

}

void playStop()
{
    stopAndroidResSound();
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
struct AudioStateSnapshot {
    jint mode = 0;
    jint voiceVol = 0;
    jint musicVol = 0;
    jint ringVol = 0;
    bool speakerphoneOn = false;
    jint commDeviceId = -1; // Для Android 12+
};
AudioStateSnapshot savedAudio;

AudioStateSnapshot saveAudioState()
{
    AudioStateSnapshot state;
    if (!audioManager.isValid()) initAudioManager();
    if (!audioManager.isValid()) return state;

    state.mode = audioManager.callMethod<jint>("getMode", "()I");
    state.voiceVol = audioManager.callMethod<jint>("getStreamVolume", "(I)I", 0); // STREAM_VOICE_CALL
    state.ringVol  = audioManager.callMethod<jint>("getStreamVolume", "(I)I", 2); // STREAM_RING
    state.musicVol = audioManager.callMethod<jint>("getStreamVolume", "(I)I", 3); // STREAM_MUSIC
    state.speakerphoneOn = audioManager.callMethod<jboolean>("isSpeakerphoneOn", "()Z");

    if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
        QJniObject dev = audioManager.callObjectMethod(
            "getCommunicationDevice", "()Landroid/media/AudioDeviceInfo;");
        if (dev.isValid()) {
            state.commDeviceId = dev.callMethod<jint>("getId", "()I");
        }
    }
    return state;
}

void restoreAudioState(const AudioStateSnapshot& state)
{
    if (!audioManager.isValid()) return;

    // 1. Восстанавливаем режим
    audioManager.callMethod<void>("setMode", "(I)V", state.mode);

    // 2. Восстанавливаем устройство вывода (включая Bluetooth/гарнитуру)
    if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
        if (state.commDeviceId != -1) {
            QJniObject devicesList = audioManager.callObjectMethod(
                "getAvailableCommunicationDevices", "()Ljava/util/List;");
            if (devicesList.isValid()) {
                jint count = devicesList.callMethod<jint>("size", "()I");
                for (jint i = 0; i < count; ++i) {
                    QJniObject dev = devicesList.callObjectMethod("get", "(I)Ljava/lang/Object;", i);
                    if (dev.isValid() && dev.callMethod<jint>("getId", "()I") == state.commDeviceId) {
                        audioManager.callMethod<jboolean>(
                            "setCommunicationDevice", "(Landroid/media/AudioDeviceInfo;)Z", dev.object());
                        break;
                    }
                }
            }
        } else {
            audioManager.callMethod<void>("clearCommunicationDevice", "()V");
        }
    }
    audioManager.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(state.speakerphoneOn));

    // 3. Возвращаем точную громкость всех трех потоков без потерь на округлении
    audioManager.callMethod<void>("setStreamVolume", "(III)V", 0, state.voiceVol, 0);
    audioManager.callMethod<void>("setStreamVolume", "(III)V", 2, state.ringVol, 0);
    audioManager.callMethod<void>("setStreamVolume", "(III)V", 3, state.musicVol, 0);

    QJniEnvironment env;
    if (env->ExceptionCheck()) env->ExceptionClear();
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
void saveAudio(){
#ifdef Q_OS_ANDROID

    savedAudio  = saveAudioState();
    //getSpeakerVolumePercentage(&savedInCall, &savedPercentage, &savedSpeakerPhone);
#endif
}
void restoreAudio(){
#ifdef Q_OS_ANDROID
    restoreAudioState(savedAudio);
    //setSpeakerVolumePercentage(savedInCall, savedPercentage, savedSpeakerPhone);
#endif
}
Q_INVOKABLE void AudioEngine::setSpeakerPhone(bool b) {
 //   useSpeakerPhone = b;
 //   setSpeakerVolumePercentage(true, m_speakerLevel, useSpeakerPhone);
    int level =  b ? 200: 30;
 setSpeakerLevel(level, true, true);
    //emit initSpeakerLevel(level);
}
