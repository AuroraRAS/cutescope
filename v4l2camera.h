#ifndef V4L2CAMERA_H
#define V4L2CAMERA_H

#include "camerainfo.h"

#include <QImage>
#include <QMap>
#include <QMutex>
#include <QObject>
#include <QSize>
#include <QString>
#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

class FrameDecoder;

class V4L2Camera : public QObject
{
    Q_OBJECT

public:
    explicit V4L2Camera(QObject *parent = nullptr);
    ~V4L2Camera() override;

    bool open(const QString &devicePath, uint32_t fourcc, uint32_t width, uint32_t height, double fps, QString *errorOut = nullptr);
    void close();

    bool isOpen() const { return m_open.load(); }
    QString devicePath() const;
    uint32_t currentFourcc() const { return m_fourcc; }
    QSize currentResolution() const { return QSize(static_cast<int>(m_width), static_cast<int>(m_height)); }
    double currentFps() const { return m_fps; }

    QList<CameraControlInfo> enumerateControls();
    bool setControl(uint32_t id, int32_t value, QString *errorOut = nullptr);
    bool lockAllAutoControls(bool lock);
    bool areAutoControlsLocked() const;
    bool resetControlsToDefault();

    ExposureGainSettings exposureGainSettings();
    bool lockExposureAndGain();
    static ExposureGainSettings computeExposureGainSettings(const QList<CameraControlInfo> &controls);

signals:
    void frameCaptured(const QImage &frame, double captureFps);
    void controlsChanged(const QList<CameraControlInfo> &controls);
    void errorOccurred(const QString &message);
    void deviceDisconnected(const QString &reason);

private:
    struct MmapBuffer
    {
        void *start = nullptr;
        size_t length = 0;
    };

    void captureLoop();
    void queueFrame(QImage frame, double fps);
    QList<CameraControlInfo> enumerateControlsLocked();
    bool setControlLocked(uint32_t id, int32_t value, QString *errorOut);

    mutable QMutex m_fdMutex;
    int m_fd = -1;
    QString m_devicePath;
    uint32_t m_fourcc = 0;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    uint32_t m_bytesPerLine = 0;
    double m_fps = 0.0;

    std::vector<MmapBuffer> m_buffers;
    std::unique_ptr<FrameDecoder> m_decoder;

    std::atomic<bool> m_open{false};
    std::atomic<bool> m_stopRequested{false};
    std::thread m_captureThread;

    // Only the latest capture waits for the GUI event loop.
    uint64_t m_streamId = 0;
    QImage m_queuedFrame;
    double m_queuedFps = 0.0;

    QMap<uint32_t, int32_t> m_savedAutoValues;
    bool m_autoLocked = false;
};

#endif // V4L2CAMERA_H
