#include "audioengine.h"
#include "networkengine.h"
#include <QJniObject>
#include <QJniEnvironment>
#include <QtCore/qnativeinterface.h>
#include <QFileInfo>
#include <QDir>
#include <QStandardPaths>
#include <algorithm>
#include <atomic>
#include <oboe/Oboe.h>

static QJniObject s_audioManager;
static jint s_voiceStreamType = 0;
static jint s_musicStreamType = 3;
static jint s_ringStreamType = 2;

static QJniObject s_aecObject;
static QJniObject s_nsObject;
static QJniObject s_androidMediaPlayer;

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

class OboeCallbacks : public oboe::AudioStreamDataCallback, public oboe::AudioStreamErrorCallback {
public:
    explicit OboeCallbacks(AudioWorker *w) : worker(w) {}

    oboe::DataCallbackResult onAudioReady(oboe::AudioStream *audioStream, void *audioData, int32_t numFrames) override
    {
        if (!audioData || numFrames <= 0 || !worker) {
            return oboe::DataCallbackResult::Continue;
        }

        int16_t *samples = reinterpret_cast<int16_t *>(audioData);

        if (audioStream->getDirection() == oboe::Direction::Input) {
            if (!worker->m_isMuted) {
                worker->m_captureRing.write(samples, static_cast<size_t>(numFrames));
            }
            return oboe::DataCallbackResult::Continue;
        }

        if (audioStream->getDirection() == oboe::Direction::Output) {
            const size_t needed = static_cast<size_t>(numFrames);
            const size_t minStartSamples = 960 * 5;
            static bool s_needFadeIn = true;

            if (worker->m_jitterBuffering.load(std::memory_order_acquire)) {
                if (worker->m_playbackRing.availableToRead() < minStartSamples) {
                    std::memset(samples, 0, needed * sizeof(int16_t));
                    s_needFadeIn = true;
                    return oboe::DataCallbackResult::Continue;
                }
                worker->m_jitterBuffering.store(false, std::memory_order_release);
            }

            size_t readCount = worker->m_playbackRing.read(samples, needed);

            if (s_needFadeIn && readCount > 0) {
                size_t fadeLen = std::min<size_t>(readCount, 96);
                for (size_t i = 0; i < fadeLen; ++i) {
                    float gain = static_cast<float>(i) / static_cast<float>(fadeLen);
                    samples[i] = static_cast<int16_t>(samples[i] * gain);
                }
                s_needFadeIn = false;
            }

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
                worker->m_jitterBuffering.store(true, std::memory_order_release);
                s_needFadeIn = true;
            }
        }
        return oboe::DataCallbackResult::Continue;
    }

    void onErrorAfterClose(oboe::AudioStream *audioStream, oboe::Result error) override
    {
        Q_UNUSED(audioStream);
        qWarning() << "@@@ [Oboe] Stream closed with error:" << oboe::convertToText(error);

        if (error == oboe::Result::ErrorDisconnected && worker) {
            QMetaObject::invokeMethod(worker, &AudioWorker::restartAudioOnError, Qt::QueuedConnection);
        }
    }

private:
    AudioWorker *worker = nullptr;
};

struct AudioPlatformData {
    oboe::ManagedStream recordingStream;
    oboe::ManagedStream playbackStream;
    OboeCallbacks *callbacks = nullptr;
    QTimer *txTimer = nullptr;
    int32_t sessionId = 0;
};

void AudioEngine::checkPlatformAudioTimeout()
{
    qint64 tn = QDateTime::currentMSecsSinceEpoch();
    if (tn - lastUdpReceive > 10000 && netEngine) {
        qCritical() << "@@@sound No audio data Recheck connection";
        netEngine->stopAudioCall(true);
    }
}
void AudioWorker::initPlatformAudio()
{
    if (!m_platform) {
        m_platform = new AudioPlatformData();
        m_platform->callbacks = new OboeCallbacks(this);
    }

    setAndroidCallForegroundService(true);
    setAndroidVoipMode(true, 0);

    m_captureRing.clear();
    m_playbackRing.clear();
    m_jitterBuffering.store(true, std::memory_order_release);

    oboe::AudioStreamBuilder recorderBuilder;
    recorderBuilder.setDirection(oboe::Direction::Input);
    recorderBuilder.setPerformanceMode(oboe::PerformanceMode::None);
    recorderBuilder.setSharingMode(oboe::SharingMode::Shared);
    recorderBuilder.setSampleRate(48000);
    recorderBuilder.setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium);
    recorderBuilder.setChannelCount(1);
    recorderBuilder.setFormat(oboe::AudioFormat::I16);
    recorderBuilder.setInputPreset(oboe::InputPreset::VoiceCommunication);
    recorderBuilder.setSessionId(oboe::SessionId::Allocate);
    recorderBuilder.setDataCallback(m_platform->callbacks);
    recorderBuilder.setErrorCallback(m_platform->callbacks);

    oboe::Result recResult = recorderBuilder.openManagedStream(m_platform->recordingStream);
    if (recResult != oboe::Result::OK || !m_platform->recordingStream) {
        qCritical() << "@@@ [Oboe] Микрофон не открылся:" << oboe::convertToText(recResult);
        return;
    }

    int32_t recBurstSize = m_platform->recordingStream->getFramesPerBurst();
    m_platform->recordingStream->setBufferSizeInFrames(recBurstSize * 8);

    m_platform->sessionId = m_platform->recordingStream->getSessionId();
    if (m_platform->sessionId > 0) {
        setAndroidVoipMode(true, m_platform->sessionId);
    }

    oboe::AudioStreamBuilder playbackBuilder;
    playbackBuilder.setDirection(oboe::Direction::Output);
    playbackBuilder.setPerformanceMode(oboe::PerformanceMode::None);
    playbackBuilder.setSharingMode(oboe::SharingMode::Shared);
    playbackBuilder.setSampleRate(48000);
    playbackBuilder.setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Medium);
    playbackBuilder.setChannelCount(1);
    playbackBuilder.setFormat(oboe::AudioFormat::I16);
    playbackBuilder.setUsage(oboe::Usage::VoiceCommunication);
    playbackBuilder.setContentType(oboe::ContentType::Speech);
    playbackBuilder.setSessionId(oboe::SessionId::Allocate);
    playbackBuilder.setDataCallback(m_platform->callbacks);
    playbackBuilder.setErrorCallback(m_platform->callbacks);

    oboe::Result playResult = playbackBuilder.openManagedStream(m_platform->playbackStream);
    if (playResult != oboe::Result::OK || !m_platform->playbackStream) {
        qCritical() << "@@@ [Oboe] Динамик не открылся:" << oboe::convertToText(playResult);
        return;
    }

    int32_t playBurstSize = m_platform->playbackStream->getFramesPerBurst();
    m_platform->playbackStream->setBufferSizeInFrames(playBurstSize * 6);

    if (!m_platform->txTimer) {
        m_platform->txTimer = new QTimer(this);
        m_platform->txTimer->setTimerType(Qt::PreciseTimer);
        connect(m_platform->txTimer, &QTimer::timeout, this, &AudioWorker::onPlatformTick);
    }
    m_platform->txTimer->start(20);
}

void AudioWorker::startPlatformAudio()
{
    if (!m_platform) return;
    if (m_platform->playbackStream) {
        oboe::Result res = m_platform->playbackStream->requestStart();
        qWarning() << "@@@ [Oboe] playback requestStart:" << oboe::convertToText(res);
    }
    if (m_platform->recordingStream) {
        oboe::Result res = m_platform->recordingStream->requestStart();
        qWarning() << "@@@ [Oboe] recording requestStart:" << oboe::convertToText(res);

        // Страховка для Android: если AudioFlinger ещё не отпустил рингтон, дожимаем старт микрофона через 250 мс
        QTimer::singleShot(250, this, [this]() {
            if (m_platform && m_platform->recordingStream &&
                m_platform->recordingStream->getState() != oboe::StreamState::Started) {
                oboe::Result retryRes = m_platform->recordingStream->requestStart();
                qWarning() << "@@@ [Oboe] recording retry requestStart:" << oboe::convertToText(retryRes);
            }
        });
    }
}

void AudioWorker::stopPlatformAudio()
{
    if (!m_platform) return;
    if (m_platform->txTimer) {
        m_platform->txTimer->stop();
        delete m_platform->txTimer;
        m_platform->txTimer = nullptr;
    }
    if (m_platform->recordingStream) {
        m_platform->recordingStream->requestStop();
        m_platform->recordingStream->close();
        m_platform->recordingStream.reset();
    }
    if (m_platform->playbackStream) {
        m_platform->playbackStream->requestStop();
        m_platform->playbackStream->close();
        m_platform->playbackStream.reset();
    }
    m_captureRing.clear();
    m_playbackRing.clear();

    if (s_aecObject.isValid()) {
        s_aecObject.callMethod<void>("release", "()V");
        s_aecObject = QJniObject();
    }
    if (s_nsObject.isValid()) {
        s_nsObject.callMethod<void>("release", "()V");
        s_nsObject = QJniObject();
    }
    m_platform->sessionId = 0;
}

void AudioWorker::pushDecodedAudioToOutput(int16_t *pcmBuf, int decodedSamples, int)
{
    if (m_playbackRing.availableToRead() > 28800) {
        int16_t dump[9600];
        m_playbackRing.read(dump, 9600);
        int fadeLen = std::min(decodedSamples, 192);
        for (int i = 0; i < fadeLen; ++i) {
            float gain = static_cast<float>(i) / static_cast<float>(fadeLen);
            pcmBuf[i] = static_cast<int16_t>(pcmBuf[i] * gain);
        }
    }
    m_playbackRing.write(pcmBuf, static_cast<size_t>(decodedSamples));
}

void AudioWorker::onPlatformTick()
{
    int16_t frame[960];
    while (m_captureRing.availableToRead() >= 960) {
        m_captureRing.read(frame, 960);
        encodeAndSendFrame(frame, 960);
    }
}

void AudioWorker::setAndroidVoipMode(bool enable, int audioSessionId)
{
    QJniEnvironment env;
    if (!env.isValid()) return;

    QJniObject localAudioManager = getAndroidAudioManager();
    if (!localAudioManager.isValid()) return;

    if (!enable || audioSessionId == 0) {
        localAudioManager.callMethod<void>("setMode", "(I)V", enable ? 3 : 0);

        if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
            if (enable) {
                QJniObject devicesList = localAudioManager.callObjectMethod(
                    "getAvailableCommunicationDevices", "()Ljava/util/List;");
                if (devicesList.isValid()) {
                    jint count = devicesList.callMethod<jint>("size", "()I");
                    QJniObject speakerDev;
                    QJniObject headsetDev;

                    for (jint i = 0; i < count; ++i) {
                        QJniObject deviceInfo = devicesList.callObjectMethod("get", "(I)Ljava/lang/Object;", i);
                        if (!deviceInfo.isValid()) continue;

                        jint type = deviceInfo.callMethod<jint>("getType", "()I");
                        // 3 = WIRED_HEADSET, 4 = WIRED_HEADPHONES, 7 = BLUETOOTH_SCO, 22 = USB_HEADSET, 26 = BLE_HEADSET
                        if (type == 3 || type == 4 || type == 7 || type == 22 || type == 26) {
                            headsetDev = deviceInfo;
                            break; // Наушники/гарнитура в приоритете!
                        }
                        // 2 = TYPE_BUILTIN_SPEAKER (основной громкий динамик)
                        if (type == 2) {
                            speakerDev = deviceInfo;
                        }
                    }

                    if (headsetDev.isValid()) {
                        localAudioManager.callMethod<jboolean>(
                            "setCommunicationDevice", "(Landroid/media/AudioDeviceInfo;)Z", headsetDev.object());
                        localAudioManager.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(false));
                    } else if (speakerDev.isValid()) {
                        localAudioManager.callMethod<jboolean>(
                            "setCommunicationDevice", "(Landroid/media/AudioDeviceInfo;)Z", speakerDev.object());
                        localAudioManager.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(true));
                    }
                }
            } else {
                localAudioManager.callMethod<void>("clearCommunicationDevice", "()V");
                localAudioManager.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(false));
            }
        } else {
            // Для Android < 12 проверяем isWiredHeadsetOn() / isBluetoothScoOn()
            jboolean wired = localAudioManager.callMethod<jboolean>("isWiredHeadsetOn", "()Z");
            jboolean bt = localAudioManager.callMethod<jboolean>("isBluetoothScoOn", "()Z");
            bool useSpeaker = enable && !wired && !bt;
            localAudioManager.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(useSpeaker));
        }
    }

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
        if (aecAvailable) {
            s_aecObject = QJniObject::callStaticObjectMethod(
                "android/media/audiofx/AcousticEchoCanceler", "create",
                "(I)Landroid/media/audiofx/AcousticEchoCanceler;", static_cast<jint>(audioSessionId));
            if (s_aecObject.isValid()) {
                s_aecObject.callMethod<jint>("setEnabled", "(Z)I", true);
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
    if (env->ExceptionCheck()) env->ExceptionClear();
}
void setAndroidCallForegroundService(bool start)
{
    QJniObject context = QNativeInterface::QAndroidApplication::context();
    if (!context.isValid()) return;

    QJniObject appContext = context.callObjectMethod("getApplicationContext", "()Landroid/content/Context;");
    if (!appContext.isValid()) return;

    QJniObject intent("android/content/Intent", "()V");
    if (!intent.isValid()) return;

    QJniObject pkgName = QJniObject::fromString("org.qtproject.example.appTeleLoc");
    QJniObject clsName = QJniObject::fromString("org.qtproject.example.appTeleLoc.TeleLocCallService");
    intent.callObjectMethod("setClassName", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;",
                            pkgName.object<jstring>(), clsName.object<jstring>());

    if (start) {
        appContext.callObjectMethod("startForegroundService", "(Landroid/content/Intent;)Landroid/content/ComponentName;", intent.object());
    } else {
        appContext.callMethod<jboolean>("stopService", "(Landroid/content/Intent;)Z", intent.object());
    }
    QJniEnvironment env;
    if (env->ExceptionCheck()) env->ExceptionClear();
}

void setAndroidSystemMicMute(bool mute)
{
    QJniObject am = getAndroidAudioManager();
    if (am.isValid()) am.callMethod<void>("setMicrophoneMute", "(Z)V", static_cast<jboolean>(mute));
}

void initAudioManager()
{
    s_audioManager = getAndroidAudioManager();
    s_voiceStreamType = QJniObject::getStaticField<jint>("android/media/AudioManager", "STREAM_VOICE_CALL");
    s_musicStreamType = QJniObject::getStaticField<jint>("android/media/AudioManager", "STREAM_MUSIC");
    s_ringStreamType = QJniObject::getStaticField<jint>("android/media/AudioManager", "STREAM_RING");
}

int getSpeakerVolumePercentage(bool voice)
{
    if (!s_audioManager.isValid()) initAudioManager();
    if (!s_audioManager.isValid()) return -1;

    jint streamType = voice ? s_voiceStreamType : s_musicStreamType;
    jint currentVol = s_audioManager.callMethod<jint>("getStreamVolume", "(I)I", streamType);
    jint maxVol = s_audioManager.callMethod<jint>("getStreamMaxVolume", "(I)I", streamType);

    QJniEnvironment env;
    if (env->ExceptionCheck()) { env->ExceptionClear(); return -1; }
    if (maxVol <= 0) return 0;
    return std::clamp((currentVol * 100) / maxVol, 0, 100);
}

static std::atomic<uint32_t> s_audioStateGen{0};
static bool s_isAudioStateSaved = false;

struct AudioStateSnapshot {
    jint mode = 0, voiceVol = 0, musicVol = 0, ringVol = 0, commDeviceId = -1;
    bool speakerphoneOn = false;
};
static AudioStateSnapshot s_savedAudio;
static void safeSetStreamVolume(QJniObject &am, jint stream, jint vol)
{
    if (!am.isValid()) return;
    jint minVol = 0;
    if (QNativeInterface::QAndroidApplication::sdkVersion() >= 28) {
        minVol = am.callMethod<jint>("getStreamMinVolume", "(I)I", stream);
    }
    jint maxVol = am.callMethod<jint>("getStreamMaxVolume", "(I)I", stream);
    jint clamped = std::clamp(vol, minVol, maxVol);

    am.callMethod<void>("setStreamVolume", "(III)V", stream, clamped, 0);

    QJniEnvironment env;
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
    }
}

void saveAudio()
{
    s_audioStateGen.fetch_add(1, std::memory_order_acq_rel);
    if (s_isAudioStateSaved) return;

    QJniObject am = getAndroidAudioManager();
    if (!am.isValid()) return;

    s_savedAudio.mode = am.callMethod<jint>("getMode", "()I");
    s_savedAudio.voiceVol = am.callMethod<jint>("getStreamVolume", "(I)I", 0);
    s_savedAudio.ringVol  = am.callMethod<jint>("getStreamVolume", "(I)I", 2);
    s_savedAudio.musicVol = am.callMethod<jint>("getStreamVolume", "(I)I", 3);
    s_savedAudio.speakerphoneOn = am.callMethod<jboolean>("isSpeakerphoneOn", "()Z");
    s_savedAudio.commDeviceId = -1;

    if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
        QJniObject dev = am.callObjectMethod("getCommunicationDevice", "()Landroid/media/AudioDeviceInfo;");
        if (dev.isValid()) s_savedAudio.commDeviceId = dev.callMethod<jint>("getId", "()I");
    }
    QJniEnvironment env;
    if (env->ExceptionCheck()) env->ExceptionClear();
    s_isAudioStateSaved = true;
}

void restoreAudio()
{
    // Гарантируем выполнение строго в главном потоке GUI (где работает QTimer и UI)
    if (QThread::currentThread() != qApp->thread()) {
        QMetaObject::invokeMethod(qApp, []() { restoreAudio(); }, Qt::QueuedConnection);
        return;
    }

    s_audioStateGen.fetch_add(1, std::memory_order_acq_rel);
    if (!s_isAudioStateSaved) return;
    s_isAudioStateSaved = false;

    AudioStateSnapshot snap = s_savedAudio;

    QJniObject am = getAndroidAudioManager();
    if (!am.isValid()) return;

    // 1. Сначала возвращаем маршрутизацию и обычный режим AudioManager (MODE_NORMAL)
    if (QNativeInterface::QAndroidApplication::sdkVersion() >= 31) {
        if (snap.commDeviceId != -1) {
            QJniObject devicesList = am.callObjectMethod("getAvailableCommunicationDevices", "()Ljava/util/List;");
            if (devicesList.isValid()) {
                jint count = devicesList.callMethod<jint>("size", "()I");
                for (jint i = 0; i < count; ++i) {
                    QJniObject dev = devicesList.callObjectMethod("get", "(I)Ljava/lang/Object;", i);
                    if (dev.isValid() && dev.callMethod<jint>("getId", "()I") == snap.commDeviceId) {
                        am.callMethod<jboolean>("setCommunicationDevice", "(Landroid/media/AudioDeviceInfo;)Z", dev.object());
                        break;
                    }
                }
            }
        } else {
            am.callMethod<void>("clearCommunicationDevice", "()V");
        }
    }
    am.callMethod<void>("setSpeakerphoneOn", "(Z)V", static_cast<jboolean>(snap.speakerphoneOn));
    am.callMethod<void>("setMode", "(I)V", snap.mode);

    // 2. Восстанавливаем громкость сразу, через 250 мс и через 600 мс (когда HAL/Oboe полностью отпустят потоки)
    auto applyVolumes = [snap]() {
        QJniObject localAm = getAndroidAudioManager();
        if (!localAm.isValid()) return;
        localAm.callMethod<void>("setMode", "(I)V", snap.mode);
        safeSetStreamVolume(localAm, 0, snap.voiceVol); // STREAM_VOICE_CALL
        safeSetStreamVolume(localAm, 2, snap.ringVol);  // STREAM_RING
        safeSetStreamVolume(localAm, 3, snap.musicVol); // STREAM_MUSIC
        qWarning() << "@@@sound [Restore] mode=" << snap.mode
                   << "voice=" << snap.voiceVol
                   << "ring=" << snap.ringVol
                   << "music=" << snap.musicVol;
    };

    applyVolumes();
    QTimer::singleShot(250, qApp, applyVolumes);
    QTimer::singleShot(600, qApp, applyVolumes);
}


void setSpeakerVolumePercentage(bool inCall, int percentage, bool)
{
    QJniObject am = getAndroidAudioManager();
    if (!am.isValid()) return;
    int clampedPercent = std::clamp(percentage, 0, 100);

    if (inCall) {
        uint32_t currentGen = s_audioStateGen.load(std::memory_order_acquire);
        QTimer::singleShot(150, qApp, [clampedPercent, currentGen]() {
            if (s_audioStateGen.load(std::memory_order_acquire) != currentGen) return;
            QJniObject localAm = getAndroidAudioManager();
            if (!localAm.isValid()) return;
            jint maxVol = localAm.callMethod<jint>("getStreamMaxVolume", "(I)I", 0);
            if (maxVol > 0) {
                jint target = (clampedPercent * maxVol + 50) / 100;
                safeSetStreamVolume(localAm, 0, target);
            }
        });
    } else {
        for (jint stream : {3, 2}) {
            jint maxVol = am.callMethod<jint>("getStreamMaxVolume", "(I)I", stream);
            if (maxVol > 0) {
                jint target = (clampedPercent * maxVol + 50) / 100;
                safeSetStreamVolume(am, stream, target);
            }
        }
    }
}

void playAndroidResSound(const QString &fileName, bool loop, bool isEarpiece)
{
    if (s_androidMediaPlayer.isValid()) {
        s_androidMediaPlayer.callMethod<void>("stop", "()V");
        s_androidMediaPlayer.callMethod<void>("release", "()V");
        s_androidMediaPlayer = QJniObject();
    }
    if (fileName.isEmpty()) return;

    QString cleanName = QFileInfo(fileName).fileName();
    QString validQrcPath = ":/qt/qml/TeleLoc/" + cleanName;
    if (!QFile::exists(validQrcPath)) validQrcPath = ":/" + cleanName;
    if (!QFile::exists(validQrcPath)) return;

    QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QDir().mkpath(cacheDir);
    QString localPath = cacheDir + "/" + cleanName;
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

    QFile audioFile(localPath);
    if (!audioFile.open(QIODevice::ReadOnly) || audioFile.handle() < 0) return;

    QJniObject pfd = QJniObject::callStaticObjectMethod(
        "android/os/ParcelFileDescriptor", "fromFd", "(I)Landroid/os/ParcelFileDescriptor;",
        static_cast<jint>(audioFile.handle()));
    if (!pfd.isValid()) return;

    QJniObject fileDescriptor = pfd.callObjectMethod("getFileDescriptor", "()Ljava/io/FileDescriptor;");
    QJniObject player("android/media/MediaPlayer", "()V");
    if (!player.isValid() || !fileDescriptor.isValid()) return;

    QJniObject attrBuilder("android/media/AudioAttributes$Builder", "()V");
    if (attrBuilder.isValid()) {
        attrBuilder = attrBuilder.callObjectMethod("setUsage", "(I)Landroid/media/AudioAttributes$Builder;", isEarpiece ? 2 : 1);
        attrBuilder = attrBuilder.callObjectMethod("setContentType", "(I)Landroid/media/AudioAttributes$Builder;", isEarpiece ? 1 : 2);
        QJniObject audioAttrs = attrBuilder.callObjectMethod("build", "()Landroid/media/AudioAttributes;");
        if (audioAttrs.isValid()) player.callMethod<void>("setAudioAttributes", "(Landroid/media/AudioAttributes;)V", audioAttrs.object());
    }

    player.callMethod<void>("setDataSource", "(Ljava/io/FileDescriptor;)V", fileDescriptor.object());
    player.callMethod<void>("setLooping", "(Z)V", static_cast<jboolean>(loop));
    player.callMethod<void>("prepare", "()V");
    player.callMethod<void>("setVolume", "(FF)V", 1.0f, 1.0f);
    player.callMethod<void>("start", "()V");
    pfd.callMethod<void>("close", "()V");

    QJniEnvironment env;
    if (env->ExceptionCheck()) { env->ExceptionClear(); return; }
    s_androidMediaPlayer = player;
}

void stopAndroidResSound() { playAndroidResSound(QString(), false, false); }

void playRing()
{
    saveAudio();
    setSpeakerVolumePercentage(false, 50, false);
    playAndroidResSound("ringtone.ogg", true, false);
}

void playRingBack()
{
    saveAudio();
    setSpeakerVolumePercentage(true, 20, false);
    playAndroidResSound("ringback.ogg", true, true);
}

void playBusy()
{
    setSpeakerVolumePercentage(true, 20, false);
    playAndroidResSound("busy.ogg", false, true);
    QTimer::singleShot(5000, netEngine, []() { playStop(); });
}

void playStop()
{
    stopAndroidResSound();
    restoreAudio();
}
