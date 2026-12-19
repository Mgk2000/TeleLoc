#include "audioengine.h"
#include "networkengine.h"
#include <QCoreApplication>
#include <QDir>
#include <QStandardPaths>
#include <QJsonObject>
#include <QDateTime>
#include <QDataStream>
#include <algorithm>
#include <cmath>
#include <opus.h>

bool m_writeToFile = false;
int m_savedMicLevel = 0;
int m_savedSpeakerLevel = 0;
int remoteMicLevel = 0;
int remoteSpeakerLevel = 0;
int m_maxSpeakerLevel = 100;
int m_micLevel = 30;
int m_speakerLevel = 30;
bool noiseSuppressFlag = true;
bool m_Notch = true;
bool m_preventWhistle = true;
qint64 m_sampleCounter = 0;
qint64 m_sumSample = 0;
int m_midSample = 0;
qint64 lastUdpReceive = 0;
bool filter1 = true;

int globalSpeakerLevel = 100;

AudioEngine::AudioEngine(QObject *parent)
    : QObject(parent)
    , m_worker(nullptr)
    , m_isEchoTestMode(false)
{
    initAudioManager();
    readLevels();

    m_worker = new AudioWorker();
    m_worker->moveToThread(&m_workerThread);

    connect(&m_workerThread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(m_worker, &AudioWorker::micVolumeMeasured, this, &AudioEngine::micVolumeUpdated);
    connect(m_worker, &AudioWorker::speakerVolumeMeasured, this, &AudioEngine::netVolumeUpdated);

    m_workerThread.start(QThread::TimeCriticalPriority);

    speakerTimer.setInterval(1000);
    connect(&speakerTimer, SIGNAL(timeout()), this, SLOT(onSpeakerTick()));
    initConfigLevels();
}

AudioEngine::~AudioEngine()
{
    m_workerThread.quit();
    m_workerThread.wait();
}

void AudioEngine::startRecording(const QString &targetIp, const QString &localBindIp)
{
    saveAudio();
    lastUdpReceive = QDateTime::currentMSecsSinceEpoch();
    setSpeakerVolumePercentage(true, m_speakerLevel, true);

    m_worker->setWriteToFile(m_writeToFile);
    m_worker->setEchoTest(m_isEchoTestMode);
    m_worker->wasSound = false;
    speakSecs = 0;
    speakerTimer.start();

    QMetaObject::invokeMethod(m_worker, [this, targetIp, localBindIp]() {
            m_worker->initAudio(targetIp, localBindIp);
            m_worker->startAudio();
        }, Qt::QueuedConnection);
}

void AudioEngine::stop()
{
    QMetaObject::invokeMethod(m_worker, [this]() {m_worker->stopAudio(true);}, Qt::QueuedConnection);
    speakerTimer.stop();
    if (netEngine) {
        netEngine->closeCallDialog();
    }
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

void AudioEngine::setMicLevel(int level, bool save, bool remoteToo)
{
    if (remoteToo) {
//        netEngine->setRemoteMicLevel(level);
        netEngine->setRemoteSpeakerLevel(level);
//        return;
    }
    QMetaObject::invokeMethod(m_worker, [this, level]() {
        m_worker->setMicLevel(level);
    }, Qt::QueuedConnection);

    if (save) saveConfigLevels(level, getSpeakerLevel());
    if (!remoteToo) emit showMicLevel(level);
}

void AudioEngine::toggleEchoTest()
{
    m_isEchoTestMode = !m_isEchoTestMode;
    QMetaObject::invokeMethod(m_worker, [this]() {
        m_worker->setEchoTest(m_isEchoTestMode);
    }, Qt::QueuedConnection);
}

void AudioEngine::setNoiseSuppress(bool sup)
{
    noiseSuppressFlag = sup;
}

void AudioEngine::setNotch(bool bn) { m_Notch = bn; }
void AudioEngine::setPreventWhistle(bool bn) { m_preventWhistle = bn; }
void AudioEngine::readLevels() {}

int AudioEngine::getRemoteSpeakerLevel() const { return remoteSpeakerLevel; }
void AudioEngine::setRemoteSpeakerLevel(int v) { remoteSpeakerLevel = v; }
int AudioEngine::getRemoteMicLevel() const { return remoteMicLevel; }
void AudioEngine::setRemoteMicLevel(int v) { remoteMicLevel = v; }

void AudioEngine::saveConfigLevels(int mic, int speek)
{
    jsonConfig["mic_level"] = mic;
    jsonConfig["speaker_level"] = speek;
    saveConfig();
    if (netEngine) netEngine->synchronizeConfig();
}
void AudioEngine::requestRemoteLevels()
{
    if (!netEngine) return;
    QJsonObject obj;
    obj["type"] = "request_levels";
    netEngine->sendTCP(obj);
}

void AudioEngine::sendLevels()
{
    if (!netEngine) return;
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
    int m = remoteControl ? remoteMicLevel : m_micLevel;
    int s = remoteControl ? remoteSpeakerLevel : m_speakerLevel;
    emit showLevels(m, s);
}

void AudioEngine::initConfigLevels()
{
    int mic = jsonConfig.contains("mic_level") ? jsonConfig["mic_level"].toInt(65) : 80;
    int speak = jsonConfig["speaker_level"].toInt(30);
    setMicLevel(mic, false, false);
    setSpeakerLevel(speak, false, false);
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
    checkPlatformAudioTimeout();
    //if (m_preventWhistle)
     //  qDebug() << "@@@ onSpeakerTick()" << m_sumSample << m_worker->bytesSendinSec;
    m_worker->bytesSendinSec = 0;
    m_worker->speakerDataCount = 0;
    m_sampleCounter = 0;
    m_sumSample = 0;

    speakSecs++;
    int hh = speakSecs / 3600;
    int mm = (speakSecs / 60) - hh * 60;
    int ss = speakSecs - hh * 3600 - mm * 60;
    QTime t(hh, mm, ss);
    emit updateSpeakerTimer(t.toString("hh:mm:ss"));
    QJsonObject obj;
    obj["type"] = "ping_abonent";
    netEngine->sendTCP(obj);
}
void AudioWorker::restartAudioOnError()
{
    if (m_targetIp.isEmpty()) return;
    QString savedIp = m_targetIp;
    QString savedBindIp = m_localBindIp;
    initAudio(savedIp, savedBindIp);
    startAudio();
}
void AudioEngine::setSpeakerLevel(int level, bool save, bool remoteToo)
{
    if (remoteToo && netEngine)
        netEngine->setRemoteMicLevel(level);
    m_worker->setSpeakerLevel(level);
    if (m_worker->isRunning()) {
        setSpeakerVolumePercentage(true, level, true);
    }
    if (save) saveConfigLevels(getMicLevel(), level);

    if (!remoteToo) emit showSpeakerLevel(level);
}

void AudioEngine::setWriteToFile(bool w)
{
    m_writeToFile = w;
}

void AudioEngine::setFilter1(bool b)
{
    filter1 = b;
}

// ============================================================================
// WORKER (ОБЩАЯ ЧАСТЬ: UDP, OPUS, DSP-ФИЛЬТРЫ, WAV)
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
    stopAudio(true);
}

bool AudioWorker::isRunning()
{
    return m_udpSender != nullptr;
}

void AudioWorker::setSpeakerLevel(int l)
{
    m_speakerLevel = l;
    setSpeakerVolumePercentage(true, l, true);
}
void AudioWorker::onReadyReadUdp()
{
    if (!m_udpReceiver) return;

    while (m_udpReceiver->hasPendingDatagrams()) {
        QByteArray datagram;
        QHostAddress senderAddress;
        quint16 senderPort;
        lastUdpReceive = QDateTime::currentMSecsSinceEpoch();

        datagram.resize(static_cast<int>(m_udpReceiver->pendingDatagramSize()));
        m_udpReceiver->readDatagram(datagram.data(), datagram.size(), &senderAddress, &senderPort);

        // Минимум 2 байта заголовка seqNum + данные Opus
        if (datagram.size() <= 2) continue;

        speakerDataCount++;
        wasSound = true;

        if (m_isEchoTestMode && m_udpSender) {
            m_udpSender->writeDatagram(datagram, senderAddress, 28002);
            continue;
        }

        const unsigned char *raw = reinterpret_cast<const unsigned char *>(datagram.constData());
        uint16_t seq = (static_cast<uint16_t>(raw[0]) << 8) | static_cast<uint16_t>(raw[1]);
        const unsigned char *opusPayload = raw + 2;
        int opusLen = datagram.size() - 2;

        if (!m_opusDecoder) continue;

        int16_t pcmBuf[2880];

        if (!m_rxSeqInitialized) {
            m_rxLastSeq = seq;
            m_rxSeqInitialized = true;
        } else {
            // Знаковая разница с учётом переполнения uint16_t (65535 -> 0)
            int16_t diff = static_cast<int16_t>(seq - m_rxLastSeq);

            // Если пришёл дубликат или сильно опоздавший старый пакет — отбрасываем
            if (diff <= 0) {
                continue;
            }

            // Если пропущено от 1 до 3 пакетов — дорисовываем их через Opus PLC
            if (diff > 1 && diff <= 4) {
                int lostCount = diff - 1;
                for (int k = 0; k < lostCount; ++k) {
                    int plcSamples = opus_decode(
                        reinterpret_cast<OpusDecoder *>(m_opusDecoder),
                        nullptr, 0, pcmBuf, 960, 0);
                    if (plcSamples > 0) {
                        pushDecodedAudioToOutput(pcmBuf, plcSamples, plcSamples * sizeof(int16_t));
                    }
                }
            }
            m_rxLastSeq = seq;
        }

        int decodedSamples = opus_decode(
            reinterpret_cast<OpusDecoder *>(m_opusDecoder),
            opusPayload, opusLen, pcmBuf, 2880, 0);

        if (decodedSamples <= 0) continue;

        int bytesDecoded = decodedSamples * static_cast<int>(sizeof(int16_t));
        if (m_writeToFile) {
            openFiles();
            m_unixFileReceiverNet.write(reinterpret_cast<const char *>(pcmBuf), bytesDecoded);
            m_unixSizeReceiverNet += bytesDecoded;
        }

        m_sampleCounter += decodedSamples;

        int maxAmp = 0;
        for (int i = 0; i < decodedSamples; ++i) {
            int sample = pcmBuf[i];
            if (sample < 0) sample = -sample;
            if (sample > maxAmp) maxAmp = sample;
            m_sumSample += sample;
        }

        emit speakerVolumeMeasured((maxAmp * 100) / 32767);

        // Программный буст, если слайдер выкручен выше 100% (до 500%)
        float boostGain = (m_speakerLevel > 100) ? (static_cast<float>(m_speakerLevel) / 100.0f) : 1.0f;
        if (m_micLevel == 0) boostGain *= 0.4f;

        if (std::abs(boostGain - 1.0f) > 0.001f) {
            for (int i = 0; i < decodedSamples; ++i) {
                int boosted = static_cast<int>(pcmBuf[i] * boostGain);
                pcmBuf[i] = static_cast<int16_t>(std::clamp(boosted, -32768, 32767));
            }
        }

        // Мягкий лимитер сглаживает пики после буста
        if (filter1) applyFilters(pcmBuf, decodedSamples);
        else applyFilters1(pcmBuf, decodedSamples);

        if (m_writeToFile) {
            openFiles();
            m_unixFileReceiverOut.write(reinterpret_cast<const char *>(pcmBuf), bytesDecoded);
            m_unixSizeReceiverOut += bytesDecoded;
        }

        pushDecodedAudioToOutput(pcmBuf, decodedSamples, bytesDecoded);
    }
}

void AudioWorker::encodeAndSendFrame(int16_t *frame, int sampleCount)
{
    int bytesCount = sampleCount * static_cast<int>(sizeof(int16_t));
    bytesSendinSec += bytesCount;

    if (m_writeToFile) {
        openFiles();
        m_unixFileSenderIn.write(reinterpret_cast<const char *>(frame), bytesCount);
        m_unixSizeSenderIn += bytesCount;
    }

    float micGain = static_cast<float>(m_micLevel) / 100.0f;
    int maxAmp = 0;
    for (int i = 0; i < sampleCount; ++i) {
        int s = static_cast<int>(frame[i] * micGain);
        s = std::clamp(s, -32768, 32767);
        frame[i] = static_cast<int16_t>(s);
        int absS = s < 0 ? -s : s;
        if (absS > maxAmp) maxAmp = absS;
    }
    emit micVolumeMeasured((maxAmp * 100) / 32767);

    if (m_writeToFile) {
        m_unixFileSenderNet.write(reinterpret_cast<const char *>(frame), bytesCount);
        m_unixSizeSenderNet += bytesCount;
    }

    if (m_opusEncoder && m_udpSender && !m_targetIp.isEmpty()) {
        unsigned char packet[260];
        uint16_t seq = m_txSeq++;
        packet[0] = static_cast<unsigned char>((seq >> 8) & 0xFF);
        packet[1] = static_cast<unsigned char>(seq & 0xFF);

        int bytes = opus_encode(
            reinterpret_cast<OpusEncoder *>(m_opusEncoder),
            frame, sampleCount, packet + 2, sizeof(packet) - 2);

        if (bytes > 0) {
            m_udpSender->writeDatagram(
                reinterpret_cast<const char *>(packet), bytes + 2,
                QHostAddress(m_targetIp), 28002);
        }
    }
}

void AudioWorker::initAudio(const QString &targetIp, const QString &localBindIp)
{
    stopAudio(false);
    m_targetIp = targetIp;
    m_localBindIp = localBindIp;
    lastUdpReceive = QDateTime::currentMSecsSinceEpoch();
    m_txSeq = 0;
    m_rxLastSeq = 0;
    m_rxSeqInitialized = false;
    m_sampleCounter = 0;
    m_x1 = m_x2 = m_y1 = m_y2 = 0.0f;

    m_udpReceiver = new QUdpSocket(this);
    QHostAddress bindAddr = !m_localBindIp.isEmpty() ? QHostAddress(m_localBindIp) : QHostAddress::AnyIPv4;
    m_udpReceiver->bind(bindAddr, 28002,
                        QAbstractSocket::ShareAddress | QAbstractSocket::ReuseAddressHint);
    connect(m_udpReceiver, &QUdpSocket::readyRead, this, &AudioWorker::onReadyReadUdp);

    m_udpSender = new QUdpSocket(this);
    if (!m_localBindIp.isEmpty()) {
        m_udpSender->bind(QHostAddress(m_localBindIp), 0);
    }

    freeOpus();
    initOpus();
    initPlatformAudio();
}
void AudioWorker::startAudio()
{
    bytesSendinSec = 0;
    lastUdpReceive = QDateTime::currentMSecsSinceEpoch();
    startPlatformAudio();
}

void AudioWorker::stopAudio(bool isFinalStop)
{
    m_targetIp.clear();
    stopPlatformAudio();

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

    if (isFinalStop) {
        setAndroidCallForegroundService(false);
        restoreAudio();
    }
}

void AudioWorker::openFiles()
{
    if (m_unixFileSenderIn.isOpen()) return;
    m_unixFileSenderIn.open(QIODevice::WriteOnly);
    m_unixFileSenderNet.open(QIODevice::WriteOnly);
    m_unixFileReceiverNet.open(QIODevice::WriteOnly);
    m_unixFileReceiverOut.open(QIODevice::WriteOnly);
}

void AudioWorker::setWriteToFile(bool enable)
{
    m_writeToFile = enable;
    if (m_writeToFile) {
        m_unixSizeSenderIn = m_unixSizeSenderNet = 0;
        m_unixSizeReceiverNet = m_unixSizeReceiverOut = 0;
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
    out << static_cast<quint32>(48000);
    out << static_cast<quint32>(96000);
    out << static_cast<quint16>(2);
    out << static_cast<quint16>(16);
    out.writeRawData("data", 4);
    out << static_cast<quint32>(dataSize);
}

void AudioWorker::applyFilters(short *samples, int count)
{
    const float b0 = 0.4034f, b1 = 0.8068f, b2 = 0.4034f;
    const float a1 = -0.1349f, a2 = 0.4785f;
    const float headroomGain = 0.70f, softThreshold = 22000.0f, maxCeiling = 30000.0f;

    for (int i = 0; i < count; ++i) {
        float x0 = static_cast<float>(samples[i]) * headroomGain;
        float y0 = (b0 * x0) + (b1 * m_x1) + (b2 * m_x2) - (a1 * m_y1) - (a2 * m_y2);
        m_x2 = m_x1; m_x1 = x0;
        m_y2 = m_y1; m_y1 = y0;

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
    const float b0 = 0.4034f, b1 = 0.8068f, b2 = 0.4034f;
    const float a1 = -0.1349f, a2 = 0.4785f;

    for (int i = 0; i < count; ++i) {
        float x0 = static_cast<float>(samples[i]);
        float y0 = (b0 * x0) + (b1 * m_x1) + (b2 * m_x2) - (a1 * m_y1) - (a2 * m_y2);
        m_x2 = m_x1; m_x1 = x0;
        m_y2 = m_y1; m_y1 = y0;
        samples[i] = static_cast<short>(std::clamp(y0, -32768.0f, 32767.0f));
    }
}

void AudioWorker::initOpus()
{
    int error = 0;
    m_opusEncoder = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &error);
    if (error == OPUS_OK) {
        opus_encoder_ctl(reinterpret_cast<OpusEncoder *>(m_opusEncoder), OPUS_SET_BITRATE(36000));
        opus_encoder_ctl(reinterpret_cast<OpusEncoder *>(m_opusEncoder), OPUS_SET_MAX_BANDWIDTH(OPUS_BANDWIDTH_FULLBAND));
        opus_encoder_ctl(reinterpret_cast<OpusEncoder *>(m_opusEncoder), OPUS_SET_INBAND_FEC(1));
        opus_encoder_ctl(reinterpret_cast<OpusEncoder *>(m_opusEncoder), OPUS_SET_PACKET_LOSS_PERC(10));
    }
    m_opusDecoder = opus_decoder_create(48000, 1, &error);
}

void AudioWorker::freeOpus()
{
    if (m_opusEncoder) {
        opus_encoder_destroy(reinterpret_cast<OpusEncoder *>(m_opusEncoder));
        m_opusEncoder = nullptr;
    }
    if (m_opusDecoder) {
        opus_decoder_destroy(reinterpret_cast<OpusDecoder *>(m_opusDecoder));
        m_opusDecoder = nullptr;
    }
}

void AudioWorker::setMute(bool mute) { m_isMuted = mute; }
void AudioWorker::setEchoTest(bool enable) { m_isEchoTestMode = enable; }
