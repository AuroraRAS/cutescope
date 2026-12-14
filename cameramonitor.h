#ifndef CAMERAMONITOR_H
#define CAMERAMONITOR_H

#include "camerainfo.h"

#include <QObject>
#include <QSocketNotifier>
#include <QTimer>
#include <optional>

struct udev;
struct udev_monitor;

class CameraEnumerator
{
public:
    static QList<CameraDeviceInfo> enumerateCameras();
    static std::optional<CameraDeviceInfo> probeCamera(const QString &devicePath);
    static QString fourccToString(uint32_t fourcc);
};

class CameraHotplugMonitor : public QObject
{
    Q_OBJECT

public:
    explicit CameraHotplugMonitor(QObject *parent = nullptr);
    ~CameraHotplugMonitor() override;

    QList<CameraDeviceInfo> cameras() const { return m_cameras; }
    void refreshNow();

signals:
    void camerasChanged(const QList<CameraDeviceInfo> &devices);
    void cameraAdded(const QString &devicePath);
    void cameraRemoved(const QString &devicePath);

private slots:
    void onUdevActivated();
    void performRefresh();

private:
    struct udev *m_udev = nullptr;
    struct udev_monitor *m_monitor = nullptr;
    QSocketNotifier *m_notifier = nullptr;
    QTimer m_debounceTimer;
    QList<CameraDeviceInfo> m_cameras;
};

#endif // CAMERAMONITOR_H
