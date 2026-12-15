#include "audioengine.h"
#include "networkengine.h"
#include <QAudioFormat>
#include <QAudioSource>
#include <QAudioSink>
#include <QAudioDevice>
#include <QMediaDevices>
#include <QMediaPlayer>
#include <QAudioOutput>
#include <QUrl>
struct AudioPlatformData {
    QAudioSource *audioSource = nullptr;
    QAudioSink *audioSink = nullptr;
    QIODevice *audioInputDevice = nullptr;
    QIODevice *audioOutputDevice = nullptr;
    QTimer *playbackTimer = nullptr;
    QByteArray micAccumulator;
    bool isPlaybackStarted = false;
};

void AudioEngine::checkPlatformAudioTimeout() {}

void AudioWorker::initPlatformAudio()
{
    if (!m_platform) m_platform = new AudioPlatformData();

    QAudioFormat format;
    format.setSampleRate(48000);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);

    m_platform->audioSink = new QAudioSink(QMediaDevices::defaultAudioOutput(), format, this);
    m_platform->audioSink->setVolume(static_cast<float>(m_speakerLevel) / 100.0f);
    m_platform->audioSink->setBufferSize(96000);

    m_platform->audioSource = new QAudioSource(QMediaDevices::defaultAudioInput(), format, this);

    if (!m_platform->playbackTimer) {
        m_platform->playbackTimer = new QTimer(this);
        connect(m_platform->playbackTimer, &QTimer::timeout, this, &AudioWorker::onPlatformTick);
    }
}

void AudioWorker::startPlatformAudio()
{
    if (!m_platform) return;
    m_platform->isPlaybackStarted = false;
    m_platform->micAccumulator.clear();
    m_platform->audioOutputDevice = m_platform->audioSink->start();
    m_platform->audioInputDevice = m_platform->audioSource->start();

    if (m_platform->playbackTimer) m_platform->playbackTimer->start(20);

    connect(m_platform->audioInputDevice, &QIODevice::readyRead, this, [this]() {
        if (!m_platform || !m_platform->audioInputDevice || m_isMuted) return;
        QByteArray data = m_platform->audioInputDevice->readAll();
        if (data.isEmpty()) return;

        m_platform->micAccumulator.append(data);
        while (m_platform->micAccumulator.size() >= 1920) {
            QByteArray chunk = m_platform->micAccumulator.left(1920);
            m_platform->micAccumulator.remove(0, 1920);
            encodeAndSendFrame(reinterpret_cast<int16_t *>(chunk.data()), 960);
        }
    });
}

void AudioWorker::stopPlatformAudio()
{
    if (!m_platform) return;
    if (m_platform->playbackTimer) {
        m_platform->playbackTimer->stop();
        delete m_platform->playbackTimer;
        m_platform->playbackTimer = nullptr;
    }
    if (m_platform->audioInputDevice) {
        m_platform->audioInputDevice->disconnect(this);
        m_platform->audioInputDevice = nullptr;
    }
    if (m_platform->audioSource) {
        m_platform->audioSource->stop();
        delete m_platform->audioSource;
        m_platform->audioSource = nullptr;
    }
    if (m_platform->audioSink) {
        m_platform->audioSink->stop();
        delete m_platform->audioSink;
        m_platform->audioSink = nullptr;
    }
    m_platform->audioOutputDevice = nullptr;
}

void AudioWorker::pushDecodedAudioToOutput(int16_t *pcmBuf, int, int bytesDecoded)
{
    QMutexLocker locker(&m_bufferMutex);
    m_jitterBuffer.enqueue(QByteArray(reinterpret_cast<const char *>(pcmBuf), bytesDecoded));
    if (m_jitterBuffer.size() > 15) m_jitterBuffer.dequeue();
}

void AudioWorker::onPlatformTick()
{
    if (!m_platform || !m_platform->audioOutputDevice || !m_platform->audioSink) return;
    QByteArray pcmFrame;
    {
        QMutexLocker locker(&m_bufferMutex);
        if (!m_platform->isPlaybackStarted) {
            if (m_jitterBuffer.size() < m_minJitterPackets) return;
            m_platform->isPlaybackStarted = true;
        }
        if (m_jitterBuffer.isEmpty()) {
            m_platform->isPlaybackStarted = false;
            return;
        }
        pcmFrame = m_jitterBuffer.dequeue();
    }
    if (!pcmFrame.isEmpty()) m_platform->audioOutputDevice->write(pcmFrame);
}

// Заглушки Android-функций для ПК
void AudioWorker::setAndroidVoipMode(bool, int) {}
void initAudioManager() {}
int getSpeakerVolumePercentage(bool) { return 100; }
void setAndroidSystemMicMute(bool) {}
void setSpeakerVolumePercentage(bool, int, bool) {}
static QMediaPlayer *s_desktopPlayer = nullptr;
static QAudioOutput *s_desktopAudioOut = nullptr;

void playAndroidResSound(const QString &fileName, bool loop, bool isEarpiece)
{
    Q_UNUSED(isEarpiece);

    if (!s_desktopPlayer) {
        s_desktopPlayer = new QMediaPlayer(qApp);
        s_desktopAudioOut = new QAudioOutput(qApp);
        s_desktopAudioOut->setVolume(0.8f);
        s_desktopPlayer->setAudioOutput(s_desktopAudioOut);
    }

    s_desktopPlayer->stop();

    if (fileName.isEmpty()) {
        return;
    }

    // Путь в соответствии с RESOURCE_PREFIX /qt/qml и URI TeleLoc из CMakeLists.txt
    QUrl url(QStringLiteral("qrc:/qt/qml/TeleLoc/") + fileName);
    s_desktopPlayer->setSource(url);
    s_desktopPlayer->setLoops(loop ? QMediaPlayer::Infinite : 1);
    s_desktopPlayer->play();
}

void stopAndroidResSound()
{
    if (s_desktopPlayer) {
        s_desktopPlayer->stop();
    }
}

void playStop()
{
    stopAndroidResSound();
}

void playRing()
{
    playAndroidResSound("ringtone.ogg", true, false);
}

void playRingBack()
{
    playAndroidResSound("ringback.ogg", true, true);
}

void playBusy()
{
    playAndroidResSound("busy.ogg", false, true);
    QTimer::singleShot(5000, netEngine, []() { playStop(); });
}
void saveAudio() {}
void restoreAudio() {}
void setAndroidCallForegroundService(bool) {}
