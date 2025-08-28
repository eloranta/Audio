#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QApplication>
#include <QMainWindow>
#include <QComboBox>
#include <QPushButton>
#include <QLabel>
#include <QProgressBar>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QTimer>
#include <QByteArray>
#include <QtMultimedia/QMediaDevices>
#include <QtMultimedia/QAudioDevice>
#include <QtMultimedia/QAudioFormat>
#include <QtMultimedia/QAudioSource>
#include <QtEndian>
#include <cmath>

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    MainWindow(QWidget *parent = nullptr) : QMainWindow(parent)
    {
        auto *central = new QWidget(this);
        auto *v = new QVBoxLayout(central);

        auto *row1 = new QHBoxLayout();
        deviceBox = new QComboBox(this);
        refreshBtn = new QPushButton("Refresh", this);
        row1->addWidget(new QLabel("Input device:", this));
        row1->addWidget(deviceBox, 1);
        row1->addWidget(refreshBtn);
        v->addLayout(row1);

        auto *row2 = new QHBoxLayout();
        startBtn = new QPushButton("Start", this);
        stopBtn  = new QPushButton("Stop", this);
        stopBtn->setEnabled(false);
        row2->addWidget(startBtn);
        row2->addWidget(stopBtn);
        v->addLayout(row2);

        fmtLabel = new QLabel("Format: —", this);
        v->addWidget(fmtLabel);

        levelBar = new QProgressBar(this);
        levelBar->setRange(0, 100);
        levelBar->setFormat("Level: %p%");
        v->addWidget(levelBar);

        detailLabel = new QLabel("RMS: — dBFS   Peak: — dBFS", this);
        v->addWidget(detailLabel);

        setCentralWidget(central);
        setWindowTitle("Audio Reader (Qt 6)");

        connect(refreshBtn, &QPushButton::clicked, this, &MainWindow::refreshDevices);
        connect(startBtn,  &QPushButton::clicked, this, &MainWindow::startCapture);
        connect(stopBtn,   &QPushButton::clicked, this, &MainWindow::stopCapture);
    };
    ~MainWindow() override
    {
        //stopCapture();
    }
private slots:
    void refreshDevices()
    {
        devices = QMediaDevices::audioInputs();
        deviceBox->clear();
        for (const auto &dev : devices)
        {
            deviceBox->addItem(dev.description());
        }
        if (!devices.isEmpty())
            deviceBox->setCurrentIndex(0);
    }
    void startCapture()
    {
        if (audio) return;
        if (devices.isEmpty())
        {
            fmtLabel->setText("No input devices found.");
            return;
        }

        const int idx = deviceBox->currentIndex();
        if (idx < 0 || idx >= devices.size()) return;
        const QAudioDevice dev = devices.at(idx);

        // Request a common format; fall back to device's preferred if unsupported.
        QAudioFormat req;
        req.setSampleRate(48000);
        req.setChannelCount(1);                          // Mono for easy analysis
        req.setSampleFormat(QAudioFormat::Int16);        // Prefer signed 16-bit

        if (!dev.isFormatSupported(req)) {
            format = dev.preferredFormat();
        } else {
            format = req;
        }

        audio = new QAudioSource(dev, format, this);
        audio->setBufferSize(16 * 1024); // a smallish buffer for responsiveness
        io = audio->start();
        if (!io) {
            fmtLabel->setText("Failed to start audio.");
            delete audio; audio = nullptr;
            return;
        }

        // Clear stats
        pending.clear();
        samplesAccum = 0;
        sumSquares = 0.0;
        peak = 0.0;

        connect(io, &QIODevice::readyRead, this, &MainWindow::onReadyRead);

        const QString fmtStr = QString("Format: %1 Hz, %2 ch, %3")
                                   .arg(format.sampleRate())
                                   .arg(format.channelCount())
                                   .arg(sampleFormatName(format.sampleFormat()));
        fmtLabel->setText(fmtStr);

        startBtn->setEnabled(false);
        stopBtn->setEnabled(true);
    }
    void stopCapture()
    {
        if (!audio) return;
        disconnect(io, &QIODevice::readyRead, this, &MainWindow::onReadyRead);
        audio->stop();
        io = nullptr;
        delete audio; audio = nullptr;
        startBtn->setEnabled(true);
        stopBtn->setEnabled(false);
        detailLabel->setText("RMS: — dBFS   Peak: — dBFS");
        levelBar->setValue(0);
    }
    void onReadyRead() {
        pending.append(io->readAll());

        const int sampleBytes = bytesPerSample(format.sampleFormat());
        if (sampleBytes == 0) return;
        const int bytesPerFrame = sampleBytes * format.channelCount();
        if (bytesPerFrame == 0) return;

        const int frames = pending.size() / bytesPerFrame;
        if (frames <= 0) return;

        const char *data = pending.constData();

        double localPeak = 0.0;
        double localSumSquares = 0.0;
        int count = 0;

        for (int i = 0; i < frames; ++i) {
            // Mix-down all channels to mono for metering
            double mixed = 0.0;
            for (int ch = 0; ch < format.channelCount(); ++ch) {
                const char *p = data + (i * bytesPerFrame) + (ch * sampleBytes);
                mixed += sampleToFloat(p, format.sampleFormat());
            }
            mixed /= std::max(1, format.channelCount());

            // Clamp to [-1,1] just in case
            if (mixed > 1.0) mixed = 1.0;
            if (mixed < -1.0) mixed = -1.0;

            localSumSquares += mixed * mixed;
            localPeak = std::max(localPeak, std::fabs(mixed));
            ++count;
        }

        // consume processed bytes
        pending.remove(0, frames * bytesPerFrame);

        if (count > 0) {
            const double rms = std::sqrt(localSumSquares / count);
            sumSquares += localSumSquares;
            samplesAccum += count;
            peak = std::max(peak, localPeak);

            // Convert to dBFS
            const auto toDb = [](double x) {
                return (x <= 1e-9) ? -120.0 : 20.0 * std::log10(x);
            };
            const double rmsDb = toDb(rms);
            const double peakDb = toDb(localPeak);

            detailLabel->setText(QString("RMS: %1 dBFS   Peak: %2 dBFS")
                                     .arg(QString::number(rmsDb, 'f', 1))
                                     .arg(QString::number(peakDb, 'f', 1)));

            // Simple 0..100 meter from RMS
            int pct = static_cast<int>(std::round(std::min(1.0, rms) * 100.0));
            levelBar->setValue(pct);
        }
    }
private:
    static QString sampleFormatName(QAudioFormat::SampleFormat f)
    {
        switch (f)
        {
        case QAudioFormat::UInt8:  return "UInt8";
        case QAudioFormat::Int16:  return "Int16";
        //case QAudioFormat::Int24:  return "Int24";
        case QAudioFormat::Int32:  return "Int32";
        case QAudioFormat::Float:  return "Float32";
        default:                   return "Unknown";
        }
    }
    static int bytesPerSample(QAudioFormat::SampleFormat f) {
        switch (f) {
        case QAudioFormat::UInt8:  return 1;
        case QAudioFormat::Int16:  return 2;
        //case QAudioFormat::Int24:  return 3;
        case QAudioFormat::Int32:  return 4;
        case QAudioFormat::Float:  return 4;
        default:                    return 0;
        }
    }
    static double sampleToFloat(const char *p, QAudioFormat::SampleFormat f) {
        switch (f) {
        case QAudioFormat::UInt8: {
            // Unsigned 8-bit: 0..255 -> center at 128
            const quint8 v = *reinterpret_cast<const quint8*>(p);
            return ((int)v - 128) / 128.0;
        }
        case QAudioFormat::Int16: {
            const qint16 v = qFromLittleEndian<qint16>(reinterpret_cast<const uchar*>(p));
            return std::max(-1.0, std::min(1.0, v / 32768.0));
        }
        // case QAudioFormat::Int24: {
        //     // 24-bit little-endian packed
        //     // Read 3 bytes, sign-extend to 32
        //     qint32 v = (qint32(p[0] & 0xFF)) |
        //                (qint32(p[1] & 0xFF) << 8) |
        //                (qint32(p[2] & 0xFF) << 16);
        //     if (v & 0x00800000) v |= 0xFF000000; // sign extend
        //     return std::max(-1.0, std::min(1.0, v / 8388608.0)); // 2^23
        // }
        case QAudioFormat::Int32: {
            const qint32 v = qFromLittleEndian<qint32>(reinterpret_cast<const uchar*>(p));
            return std::max(-1.0, std::min(1.0, v / 2147483648.0)); // 2^31
        }
        case QAudioFormat::Float: {
            float fv;
            std::memcpy(&fv, p, sizeof(float));
            // assume -1..+1
            return std::max(-1.0f, std::min(1.0f, fv));
        }
        default:
            return 0.0;
        }
    }
    QComboBox   *deviceBox = nullptr;
    QPushButton *refreshBtn = nullptr;
    QPushButton *startBtn = nullptr;
    QPushButton *stopBtn = nullptr;
    QProgressBar *levelBar = nullptr;
    QLabel *fmtLabel = nullptr;
    QLabel *detailLabel = nullptr;

    // Audio
    // QMediaDevices *mediaDevices = nullptr;
    QList<QAudioDevice> devices;
    QAudioSource *audio = nullptr;
    QIODevice *io = nullptr;
    QAudioFormat format;
    QByteArray pending;

    // Stats
    double sumSquares = 0.0;
    int    samplesAccum = 0;
    double peak = 0.0;
};
#endif // MAINWINDOW_H
