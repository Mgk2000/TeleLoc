#ifndef AUDIOENGINE_H
#define AUDIOENGINE_H

#include <QObject>
#include <QThread>
#include <QUdpSocket>
#include <QIODevice>
#include <QByteArray>
#include <QFile>
#include <QTimer>
#include <QMutex>
#include <QQueue>
#include <atomic>
#include <array>
#include <cstring>

extern bool m_writeToFile;
extern int m_savedMicLevel, m_savedSpeakerLevel;
extern int remoteMicLevel, remoteSpeakerLevel;
extern int m_maxSpeakerLevel;
extern int m_micLevel, m_speakerLevel;
extern int globalSpeakerLevel;
extern bool filter1;
extern qint64 lastUdpReceive;

struct AudioPlatformData;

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

class AudioWorker : public QObject
{
    Q_OBJECT
public:
    explicit AudioWorker(QObject *parent = nullptr);
    ~AudioWorker();

    void initAudio(const QString &targetIp, const QString &localBindIp = QString());
    void startAudio();
    void stopAudio(bool isFinalStop);

    void setWriteToFile(bool enable);
    void setMute(bool mute);
    void setEchoTest(bool enable);
    void setAndroidVoipMode(bool enable, int audioSessionId = 0);

    int getMicLevel() const { return m_micLevel; }
    int getSpeakerLevel() const { return m_speakerLevel; }
    void setMicLevel(int l) { m_micLevel = l; }
    void setSpeakerLevel(int l);
    bool isRunning();

    // Общие буферы и методы, доступные платформенным бэкендам
    void encodeAndSendFrame(int16_t *frame, int sampleCount);
    void pushDecodedAudioToOutput(int16_t *pcmBuf, int decodedSamples, int bytesDecoded);

    int speakerDataCount = 0;
    bool wasSound = false;
    bool m_isMuted = false;

    SpscRingBuffer<49152> m_captureRing;
    SpscRingBuffer<49152> m_playbackRing;
    std::atomic<bool> m_jitterBuffering{true};
    QQueue<QByteArray> m_jitterBuffer;
    QMutex m_bufferMutex;
    int m_minJitterPackets = 3;
    int bytesSendinSec;

    void restartAudioOnError();
signals:
    void micVolumeMeasured(int volume);
    void speakerVolumeMeasured(int volume);
    void NotchChanged();

private slots:
    void onReadyReadUdp();
    void onPlatformTick();

private:
    void initPlatformAudio();
    void startPlatformAudio();
    void stopPlatformAudio();

    void writeWavHeader(QFile &file, int dataSize);
    void applyFilters(short *samples, int count);
    void applyFilters1(short *samples, int count);
    void initOpus();
    void freeOpus();
    void openFiles();

    AudioPlatformData *m_platform = nullptr;
    QUdpSocket *m_udpReceiver = nullptr;
    QUdpSocket *m_udpSender = nullptr;
    QString m_targetIp;

    QFile m_unixFileSenderIn;
    int m_unixSizeSenderIn = 0;
    QFile m_unixFileSenderNet;
    int m_unixSizeSenderNet = 0;
    QFile m_unixFileReceiverNet;
    int m_unixSizeReceiverNet = 0;
    QFile m_unixFileReceiverOut;
    int m_unixSizeReceiverOut = 0;

    bool m_isEchoTestMode = false;
    void *m_opusEncoder = nullptr;
    void *m_opusDecoder = nullptr;

    float m_x1 = 0.0f, m_x2 = 0.0f;
    float m_y1 = 0.0f, m_y2 = 0.0f;
    uint16_t m_txSeq = 0;
    uint16_t m_rxLastSeq = 0;
    bool m_rxSeqInitialized = false;
    QString m_localBindIp;
};

class AudioEngine : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool writeToFile READ isWritingToFile WRITE setWriteToFile NOTIFY writeToFileChanged)
public:
    explicit AudioEngine(QObject *parent = nullptr);
    ~AudioEngine();

    Q_INVOKABLE void startRecording(const QString &targetIp, const QString &localBindIp = QString());
    Q_INVOKABLE void stop();
    Q_INVOKABLE void startWriteToFile();
    Q_INVOKABLE void stopWriteToFile();
    Q_INVOKABLE void setWriteToFile(bool enable);
    bool isWritingToFile() const { return m_writeToFile; }

    Q_INVOKABLE void muteMicrophone(bool mute);
    Q_INVOKABLE void setMicLevel(int level, bool save, bool remoteToo);
    Q_INVOKABLE void setSpeakerLevel(int level, bool save, bool remoteToo);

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
    Q_INVOKABLE void setFilter1(bool b);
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
    void checkPlatformAudioTimeout();
    void saveConfigLevels(int mic, int speek);

    QThread m_workerThread;
    AudioWorker *m_worker = nullptr;
    bool m_isEchoTestMode = false;
    QTimer speakerTimer;
    int speakSecs = 0;

private slots:
    void onSpeakerTick();
};

// Платформенные аудио-утилиты (реализуются в audioengine_android.cpp / audioengine_desktop.cpp)
void initAudioManager();
int getSpeakerVolumePercentage(bool voice);
void setAndroidSystemMicMute(bool mute);
void setSpeakerVolumePercentage(bool voice, int percentage, bool speakerphone);
void playAndroidResSound(const QString &qrcPath, bool loop, bool isEarpiece);
void stopAndroidResSound();
void playStop();
void playRing();
void playRingBack();
void playBusy();
void saveAudio();
void restoreAudio();
void setAndroidCallForegroundService(bool start);

#endif // AUDIOENGINE_H
