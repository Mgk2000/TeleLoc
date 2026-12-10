#ifndef AUDIOENGINE_H
#define AUDIOENGINE_H

#include <QObject>
#include <QThread>
#include <QUdpSocket>
#include <QMediaDevices>
#include <QIODevice>
#include <QByteArray>
#include <QFile>
#include <QTimer>
#include <QMutex>
#include <QQueue>
#include <atomic>
#include <array>
#include <cstring>

// Подключаем Oboe (только для Android)
#ifdef Q_OS_ANDROID
#include <oboe/Oboe.h>
#else
// Оставляем Qt Multimedia для десктоп-версии (удобно для тестов)
#include <QAudioSource>
#include <QAudioSink>
#endif

extern bool m_writeToFile;
extern int m_savedMicLevel, m_savedSpeakerLevel;
extern int remoteMicLevel, remoteSpeakerLevel;
extern int m_maxSpeakerLevel;
extern int m_micLevel, m_speakerLevel;
extern int globalSpeakerLevel;

// ============================================================================
// LOCK-FREE SPSC RING BUFFER (без мьютексов и аллокаций для Oboe Callbacks)
// ============================================================================
template <size_t Capacity>
class SpscRingBuffer {
public:
    void clear() {
        m_readIndex.store(0, std::memory_order_relaxed);
        m_writeIndex.store(0, std::memory_order_relaxed);
    }

    size_t availableToRead() const {
        return m_writeIndex.load(std::memory_order_acquire) -
               m_readIndex.load(std::memory_order_relaxed);
    }

    size_t write(const int16_t *data, size_t count) {
        size_t w = m_writeIndex.load(std::memory_order_relaxed);
        size_t r = m_readIndex.load(std::memory_order_acquire);
        size_t freeSpace = Capacity - (w - r);
        if (count > freeSpace) count = freeSpace;
        for (size_t i = 0; i < count; ++i) {
            m_buffer[(w + i) % Capacity] = data[i];
        }
        m_writeIndex.store(w + count, std::memory_order_release);
        return count;
    }

    size_t read(int16_t *dest, size_t count) {
        size_t r = m_readIndex.load(std::memory_order_relaxed);
        size_t w = m_writeIndex.load(std::memory_order_acquire);
        size_t avail = w - r;
        if (count > avail) count = avail;
        for (size_t i = 0; i < count; ++i) {
            dest[i] = m_buffer[(r + i) % Capacity];
        }
        m_readIndex.store(r + count, std::memory_order_release);
        return count;
    }

private:
    std::array<int16_t, Capacity> m_buffer{};
    std::atomic<size_t> m_readIndex{0};
    std::atomic<size_t> m_writeIndex{0};
};

// ============================================================================
// WORKER: Вся тяжелая логика звука, Opus, UDP и Oboe Callbacks
// ============================================================================
class AudioWorker : public QObject
#ifdef Q_OS_ANDROID
    , public oboe::AudioStreamDataCallback
    , public oboe::AudioStreamErrorCallback
#endif
{
    Q_OBJECT
public:
    explicit AudioWorker(QObject *parent = nullptr);
    ~AudioWorker();

    void initAudio(const QString &targetIp);
    void startAudio();
    void stopAudio();

    void setWriteToFile(bool enable);
    void setMute(bool mute);
    void setEchoTest(bool enable);
    void setAndroidVoipMode(bool enable, int audioSessionId = 0);
    int speakerDataCount = 0;
    bool wasSound = false;
    int getMicLevel() const { return m_micLevel; }
    int getSpeakerLevel() const { return m_speakerLevel; }
    void setMicLevel(int l)
    {
        qDebug() << "@@@sound setMicLevel" << l;
        m_micLevel = l;
    }
    void setSpeakerLevel(int l);
    bool isRunning();

#ifdef Q_OS_ANDROID
    // Вызывается в высокоприоритетном real-time потоке Android Audio
    oboe::DataCallbackResult onAudioReady(oboe::AudioStream *audioStream, void *audioData, int32_t numFrames) override;
    void onErrorAfterClose(oboe::AudioStream *audioStream, oboe::Result error) override;
#endif

signals:
    void micVolumeMeasured(int volume);
    void speakerVolumeMeasured(int volume);
    void NotchChanged();
    void attSpeakerChanged(float);
private slots:
    void onReadyReadUdp();
#if defined(Q_OS_ANDROID)
    void processAndroidCapture();
#else
    void onMicDataReady();
    void processPlayback();
#endif

private:
    void writeWavHeader(QFile &file, int dataSize);
    void applyFilters(short *samples, int count);
    void initOpus();
    void freeOpus();
    void openFiles();

    QUdpSocket *m_udpReceiver = nullptr;
    QUdpSocket *m_udpSender = nullptr;
    QString m_targetIp;

#ifdef Q_OS_ANDROID
    oboe::ManagedStream m_recordingStream;
    oboe::ManagedStream m_playbackStream;
    int32_t m_androidSessionId = 0;

    SpscRingBuffer<16384> m_captureRing;
    SpscRingBuffer<16384> m_playbackRing;
    QTimer *m_androidTxTimer = nullptr;
    std::atomic<bool> m_jitterBuffering{true};
#else
    QAudioSource *m_audioSource = nullptr;
    QAudioSink *m_audioSink = nullptr;
    QIODevice *m_audioInputDevice = nullptr;
    QIODevice *m_audioOutputDevice = nullptr;
    QTimer *m_playbackTimer = nullptr;
#endif

private:
    int m_lastZeroCrossings = 0;
    int m_consecutiveGrowthFrames = 0;
    int m_lastMaxAmplitude = 0;
    float m_notchFreq = 0.0f;
    float m_nz1 = 0.0f, m_nz2 = 0.0f;

    QQueue<QByteArray> m_jitterBuffer;
    QMutex m_bufferMutex;
    int m_minJitterPackets = 3;

    QFile m_unixFileSenderIn;
    int   m_unixSizeSenderIn = 0;
    QFile m_unixFileSenderNet;
    int   m_unixSizeSenderNet = 0;
    QFile m_unixFileReceiverNet;
    int   m_unixSizeReceiverNet = 0;
    QFile m_unixFileReceiverOut;
    int   m_unixSizeReceiverOut = 0;

    bool m_isMuted = false;
    bool m_isEchoTestMode = false;

    void *m_opusEncoder = nullptr;
    void *m_opusDecoder = nullptr;

    float m_x1 = 0.0f, m_x2 = 0.0f;
    float m_y1 = 0.0f, m_y2 = 0.0f;
    void applyFilters1(short *samples, int count);
};

// ============================================================================
// CONTROLLER: Внешний интерфейс для QML / Widgets / NetworkEngine (Main Thread)
// ============================================================================
class AudioEngine : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool writeToFile READ isWritingToFile WRITE setWriteToFile NOTIFY writeToFileChanged)
public:
    explicit AudioEngine(QObject *parent = nullptr);
    ~AudioEngine();

    Q_INVOKABLE void startRecording(const QString &targetIp);
    Q_INVOKABLE void stop();

    Q_INVOKABLE void startWriteToFile();
    Q_INVOKABLE void stopWriteToFile();
    Q_INVOKABLE void setWriteToFile(bool enable);
    bool isWritingToFile() const { return m_writeToFile; }

    Q_INVOKABLE void muteMicrophone(bool mute);
    Q_INVOKABLE void setMicLevel(int level, bool save = false, bool signal = false);
    Q_INVOKABLE void setSpeakerLevel(int level, bool save = false, bool signal = false);

    Q_INVOKABLE int getMicLevel() { return m_worker->getMicLevel(); }
    Q_INVOKABLE int getSpeakerLevel() { return m_worker->getSpeakerLevel(); }
    Q_INVOKABLE void toggleEchoTest();
    Q_INVOKABLE void initConfigLevels();
    Q_INVOKABLE int currMicLevel();
    Q_INVOKABLE int currSpeakerLevel();
    Q_INVOKABLE int getRemoteMicLevel() const;
    Q_INVOKABLE void setRemoteMicLevel(int newRemoteMicLevel);

    Q_INVOKABLE int getRemoteSpeakerLevel() const;
    Q_INVOKABLE void setRemoteSpeakerLevel(int newRemoteSpeakerLevel);
    Q_INVOKABLE void setNoiseSuppress(bool sup);
    Q_INVOKABLE void setNotch(bool bn);
    Q_INVOKABLE void setPreventWhistle(bool bn);
    Q_INVOKABLE bool isSpeakerPhone();
    Q_INVOKABLE void setSpeakerPhone(bool b);
    Q_INVOKABLE void setFilter1 (bool b);
    void sendLevels();
    void updateRemoteLevels(int, int);
    void requestRemoteLevels();
    void updateLevels();
signals:
    void micVolumeUpdated(int volume);
    void netVolumeUpdated(int volume);
    void initMicLevel(int level);
    void initSpeakerLevel(int level);
    void stopWritingSound();
    void writeToFileChanged();
    void showMicLevel(int);
    void showSpeakerLevel(int);
    void showAttenuator(int);
    void updateSpeakerTimer(const QString &stimer);
    void showLevels(int, int);

private:
    void readLevels();

    QThread m_workerThread;
    AudioWorker *m_worker = nullptr;
    int noSoundCounter = 0;
    void saveLevels() { m_savedMicLevel = m_micLevel; m_savedSpeakerLevel = m_speakerLevel; }
    void restoreLevels() { m_micLevel = m_savedMicLevel; m_speakerLevel = m_savedSpeakerLevel; }
    void saveConfigLevels(int mic, int speek);

    bool m_isEchoTestMode = false;
    QTimer speakerTimer;
    int speakSecs = 0;
private slots:
    void onSpeakerTick();
    void saveAttenuatedSpeakerLevel(float l);
};

void initAudioManager();
int getSpeakerVolumePercentage(bool);
void setAndroidSystemMicMute(bool mute);
void setSpeakerVolumePercentage(bool voice, int percentage, bool speakerphone);
void playAndroidResSound(const QString &qrcPath, bool loop, bool isEarpiece);
void stopAndroidResSound();
void playStop();
void playRing();
void playRingBack();
void playBusy();

#endif // AUDIOENGINE_H

