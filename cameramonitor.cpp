#include "cameramonitor.h"

#include <QDir>
#include <QSet>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <libudev.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {

int xioctl(int fd, unsigned long request, void *arg)
{
    int r = 0;
    do {
        r = ::ioctl(fd, request, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

double fractToFps(const struct v4l2_fract &fract)
{
    if (fract.numerator == 0 || fract.denominator == 0) {
        return 0.0;
    }
    return static_cast<double>(fract.denominator) / static_cast<double>(fract.numerator);
}

QList<double> enumerateFps(int fd, uint32_t fourcc, uint32_t width, uint32_t height)
{
    QList<double> fpsList;
    struct v4l2_frmivalenum frmival {};
    frmival.pixel_format = fourcc;
    frmival.width = width;
    frmival.height = height;

    for (frmival.index = 0; xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &frmival) == 0; ++frmival.index) {
        if (frmival.type == V4L2_FRMIVAL_TYPE_DISCRETE) {
            const double fps = fractToFps(frmival.discrete);
            if (fps > 0.0) {
                fpsList.append(fps);
            }
        } else if (frmival.type == V4L2_FRMIVAL_TYPE_STEPWISE ||
                   frmival.type == V4L2_FRMIVAL_TYPE_CONTINUOUS) {
            const double maxFps = fractToFps(frmival.stepwise.min);
            const double minFps = fractToFps(frmival.stepwise.max);
            if (maxFps > 0.0) {
                fpsList.append(maxFps);
            }
            if (minFps > 0.0 && qAbs(minFps - maxFps) > 0.01) {
                fpsList.append(minFps);
            }
            for (double standard : {60.0, 30.0, 25.0, 20.0, 15.0, 10.0, 5.0}) {
                if (standard < maxFps - 0.1 && standard > minFps + 0.1) {
                    fpsList.append(standard);
                }
            }
            break;
        }
    }

    std::sort(fpsList.begin(), fpsList.end(), std::greater<double>());
    QList<double> uniqueFps;
    for (double fps : fpsList) {
        if (uniqueFps.isEmpty() || qAbs(uniqueFps.last() - fps) > 0.05) {
            uniqueFps.append(fps);
        }
    }
    return uniqueFps;
}

QList<ResolutionInfo> enumerateResolutions(int fd, uint32_t fourcc)
{
    QList<ResolutionInfo> resolutions;
    struct v4l2_frmsizeenum frmsize {};
    frmsize.pixel_format = fourcc;

    auto addResolution = [&](uint32_t w, uint32_t h) {
        if (w == 0 || h == 0) {
            return;
        }
        for (const auto &existing : resolutions) {
            if (existing.width == w && existing.height == h) {
                return;
            }
        }
        ResolutionInfo info;
        info.width = w;
        info.height = h;
        info.fpsList = enumerateFps(fd, fourcc, w, h);
        resolutions.append(info);
    };

    for (frmsize.index = 0; xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &frmsize) == 0; ++frmsize.index) {
        if (frmsize.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
            addResolution(frmsize.discrete.width, frmsize.discrete.height);
        } else if (frmsize.type == V4L2_FRMSIZE_TYPE_STEPWISE ||
                   frmsize.type == V4L2_FRMSIZE_TYPE_CONTINUOUS) {
            struct CommonSize {
                uint32_t w;
                uint32_t h;
            };
            const CommonSize common[] = {
                {2592, 1944}, {2048, 1536}, {1920, 1080}, {1600, 1200},
                {1280, 960},  {1280, 720},  {1024, 768},  {800, 600},
                {640, 480},   {320, 240}
            };
            for (const auto &sz : common) {
                if (sz.w >= frmsize.stepwise.min_width && sz.w <= frmsize.stepwise.max_width &&
                    sz.h >= frmsize.stepwise.min_height && sz.h <= frmsize.stepwise.max_height) {
                    addResolution(sz.w, sz.h);
                }
            }
            addResolution(frmsize.stepwise.max_width, frmsize.stepwise.max_height);
            addResolution(frmsize.stepwise.min_width, frmsize.stepwise.min_height);
            break;
        }
    }

    std::sort(resolutions.begin(), resolutions.end(), [](const ResolutionInfo &a, const ResolutionInfo &b) {
        const uint64_t areaA = static_cast<uint64_t>(a.width) * a.height;
        const uint64_t areaB = static_cast<uint64_t>(b.width) * b.height;
        if (areaA != areaB) {
            return areaA > areaB;
        }
        return a.width > b.width;
    });
    return resolutions;
}

void enrichFromUdev(struct udev *udevCtx, const QString &devPath, CameraDeviceInfo &info)
{
    if (!udevCtx) {
        return;
    }
    const QByteArray name = QFileInfo(devPath).fileName().toUtf8();
    struct udev_device *dev = udev_device_new_from_subsystem_sysname(udevCtx, "video4linux", name.constData());
    if (!dev) {
        return;
    }

    auto prop = [&](const char *key) -> QString {
        const char *val = udev_device_get_property_value(dev, key);
        return val ? QString::fromUtf8(val).trimmed() : QString();
    };

    info.vendorId = prop("ID_VENDOR_ID");
    info.productId = prop("ID_MODEL_ID");
    info.serial = prop("ID_SERIAL_SHORT");
    if (info.serial.isEmpty()) {
        info.serial = prop("ID_USB_SERIAL_SHORT");
    }
    const QString v4lProduct = prop("ID_V4L_PRODUCT");
    if (!v4lProduct.isEmpty() && info.cardName.isEmpty()) {
        info.cardName = v4lProduct;
    }

    udev_device_unref(dev);
}

QString formatDisplayName(const CameraDeviceInfo &info)
{
    QString label = info.cardName.isEmpty() ? info.devicePath : info.cardName;
    if (!info.vendorId.isEmpty() && !info.productId.isEmpty()) {
        label += QStringLiteral(" [%1:%2]").arg(info.vendorId, info.productId);
    }
    label += QStringLiteral(" (%1)").arg(info.devicePath);
    return label;
}

} // namespace

QString CameraEnumerator::fourccToString(uint32_t fourcc)
{
    char buf[5] = {
        static_cast<char>(fourcc & 0xFF),
        static_cast<char>((fourcc >> 8) & 0xFF),
        static_cast<char>((fourcc >> 16) & 0xFF),
        static_cast<char>((fourcc >> 24) & 0xFF),
        '\0'
    };
    return QString::fromLatin1(buf).trimmed();
}

std::optional<CameraDeviceInfo> CameraEnumerator::probeCamera(const QString &devicePath)
{
    const QByteArray pathBytes = devicePath.toLocal8Bit();
    int fd = ::open(pathBytes.constData(), O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        fd = ::open(pathBytes.constData(), O_RDONLY | O_NONBLOCK);
    }
    if (fd < 0) {
        return std::nullopt;
    }

    struct v4l2_capability cap {};
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) != 0) {
        ::close(fd);
        return std::nullopt;
    }

    const uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                              ? cap.device_caps
                              : cap.capabilities;

    // Exclude metadata-only and non-streaming video nodes (e.g., UVC metadata nodes).
    if ((caps & V4L2_CAP_VIDEO_CAPTURE) == 0 || (caps & V4L2_CAP_STREAMING) == 0) {
        ::close(fd);
        return std::nullopt;
    }

    CameraDeviceInfo info;
    info.devicePath = devicePath;
    info.cardName = QString::fromUtf8(reinterpret_cast<const char *>(cap.card)).trimmed();
    info.driverName = QString::fromUtf8(reinterpret_cast<const char *>(cap.driver)).trimmed();
    info.busInfo = QString::fromUtf8(reinterpret_cast<const char *>(cap.bus_info)).trimmed();

    struct v4l2_fmtdesc fmt {};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    for (fmt.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &fmt) == 0; ++fmt.index) {
        PixelFormatInfo pf;
        pf.fourcc = fmt.pixelformat;
        pf.fourccString = fourccToString(fmt.pixelformat);
        pf.description = QString::fromUtf8(reinterpret_cast<const char *>(fmt.description)).trimmed();
        pf.compressed = (fmt.flags & V4L2_FMT_FLAG_COMPRESSED) != 0;
        pf.resolutions = enumerateResolutions(fd, fmt.pixelformat);
        if (!pf.resolutions.isEmpty()) {
            info.formats.append(pf);
        }
    }

    ::close(fd);

    if (info.formats.isEmpty()) {
        return std::nullopt;
    }

    struct udev *udevCtx = udev_new();
    enrichFromUdev(udevCtx, devicePath, info);
    if (udevCtx) {
        udev_unref(udevCtx);
    }
    info.displayName = formatDisplayName(info);
    return info;
}

QList<CameraDeviceInfo> CameraEnumerator::enumerateCameras()
{
    QStringList candidatePaths;
    QSet<QString> seen;

    struct udev *udevCtx = udev_new();
    if (udevCtx) {
        struct udev_enumerate *enumerate = udev_enumerate_new(udevCtx);
        if (enumerate) {
            udev_enumerate_add_match_subsystem(enumerate, "video4linux");
            udev_enumerate_scan_devices(enumerate);
            struct udev_list_entry *devices = udev_enumerate_get_list_entry(enumerate);
            struct udev_list_entry *entry = nullptr;
            udev_list_entry_foreach(entry, devices) {
                const char *syspath = udev_list_entry_get_name(entry);
                struct udev_device *dev = udev_device_new_from_syspath(udevCtx, syspath);
                if (dev) {
                    const char *node = udev_device_get_devnode(dev);
                    if (node) {
                        const QString path = QString::fromUtf8(node);
                        if (!seen.contains(path)) {
                            seen.insert(path);
                            candidatePaths.append(path);
                        }
                    }
                    udev_device_unref(dev);
                }
            }
            udev_enumerate_unref(enumerate);
        }
        udev_unref(udevCtx);
    }

    // Fallback scan of /dev/video* in case udev did not enumerate nodes.
    const QDir devDir(QStringLiteral("/dev"));
    const QStringList entries = devDir.entryList({QStringLiteral("video*")}, QDir::System | QDir::Readable, QDir::Name);
    for (const QString &name : entries) {
        const QString path = QStringLiteral("/dev/") + name;
        if (!seen.contains(path)) {
            seen.insert(path);
            candidatePaths.append(path);
        }
    }

    std::sort(candidatePaths.begin(), candidatePaths.end());

    QList<CameraDeviceInfo> result;
    for (const QString &path : candidatePaths) {
        if (auto cam = probeCamera(path)) {
            result.append(*cam);
        }
    }
    return result;
}

CameraHotplugMonitor::CameraHotplugMonitor(QObject *parent)
    : QObject(parent)
{
    m_debounceTimer.setSingleShot(true);
    m_debounceTimer.setInterval(150);
    connect(&m_debounceTimer, &QTimer::timeout, this, &CameraHotplugMonitor::performRefresh);

    m_udev = udev_new();
    if (m_udev) {
        m_monitor = udev_monitor_new_from_netlink(m_udev, "udev");
        if (m_monitor) {
            udev_monitor_filter_add_match_subsystem_devtype(m_monitor, "video4linux", nullptr);
            if (udev_monitor_enable_receiving(m_monitor) >= 0) {
                const int fd = udev_monitor_get_fd(m_monitor);
                if (fd >= 0) {
                    m_notifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
                    connect(m_notifier, &QSocketNotifier::activated, this, &CameraHotplugMonitor::onUdevActivated);
                }
            }
        }
    }

    m_cameras = CameraEnumerator::enumerateCameras();
}

CameraHotplugMonitor::~CameraHotplugMonitor()
{
    if (m_notifier) {
        m_notifier->setEnabled(false);
    }
    if (m_monitor) {
        udev_monitor_unref(m_monitor);
        m_monitor = nullptr;
    }
    if (m_udev) {
        udev_unref(m_udev);
        m_udev = nullptr;
    }
}

void CameraHotplugMonitor::refreshNow()
{
    m_debounceTimer.stop();
    performRefresh();
}

void CameraHotplugMonitor::onUdevActivated()
{
    if (!m_monitor) {
        return;
    }

    bool relevantEvent = false;
    while (struct udev_device *dev = udev_monitor_receive_device(m_monitor)) {
        const char *action = udev_device_get_action(dev);
        if (action && (std::strcmp(action, "add") == 0 ||
                       std::strcmp(action, "remove") == 0 ||
                       std::strcmp(action, "change") == 0)) {
            relevantEvent = true;
        }
        udev_device_unref(dev);
    }

    if (relevantEvent) {
        m_debounceTimer.start();
    }
}

void CameraHotplugMonitor::performRefresh()
{
    const QList<CameraDeviceInfo> updated = CameraEnumerator::enumerateCameras();

    QSet<QString> oldPaths;
    for (const auto &cam : m_cameras) {
        oldPaths.insert(cam.devicePath);
    }
    QSet<QString> newPaths;
    for (const auto &cam : updated) {
        newPaths.insert(cam.devicePath);
    }

    const QList<QString> removed = (oldPaths - newPaths).values();
    const QList<QString> added = (newPaths - oldPaths).values();

    m_cameras = updated;

    for (const QString &path : removed) {
        emit cameraRemoved(path);
    }
    for (const QString &path : added) {
        emit cameraAdded(path);
    }
    emit camerasChanged(m_cameras);
}
