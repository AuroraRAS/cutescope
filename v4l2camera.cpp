#include "v4l2camera.h"
#include "rawframe.h"

#include <QElapsedTimer>
#include <QMutexLocker>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <libswscale/swscale.h>
}

namespace {

int xioctl(int fd, unsigned long request, void *arg)
{
    int r = 0;
    do {
        r = ::ioctl(fd, request, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

bool isAutoControlId(uint32_t id)
{
    switch (id) {
    case V4L2_CID_FOCUS_AUTO:
    case V4L2_CID_AUTO_WHITE_BALANCE:
    case V4L2_CID_EXPOSURE_AUTO:
    case V4L2_CID_EXPOSURE_AUTO_PRIORITY:
    case V4L2_CID_AUTOGAIN:
    case V4L2_CID_AUTOBRIGHTNESS:
    case V4L2_CID_HUE_AUTO:
    case V4L2_CID_AUTO_N_PRESET_WHITE_BALANCE:
    case V4L2_CID_ISO_SENSITIVITY_AUTO:
        return true;
    default:
        return false;
    }
}

int32_t computeManualLockValue(const CameraControlInfo &ctrl)
{
    // Never substitute a supported automatic mode for a missing manual mode.
    return ctrl.id == V4L2_CID_EXPOSURE_AUTO ? V4L2_EXPOSURE_MANUAL : 0;
}

AVPixelFormat normalizeJpegPixelFormat(AVPixelFormat fmt, bool *isFullRange)
{
    switch (fmt) {
    case AV_PIX_FMT_YUVJ420P:
        *isFullRange = true;
        return AV_PIX_FMT_YUV420P;
    case AV_PIX_FMT_YUVJ422P:
        *isFullRange = true;
        return AV_PIX_FMT_YUV422P;
    case AV_PIX_FMT_YUVJ444P:
        *isFullRange = true;
        return AV_PIX_FMT_YUV444P;
    case AV_PIX_FMT_YUVJ440P:
        *isFullRange = true;
        return AV_PIX_FMT_YUV440P;
    default:
        return fmt;
    }
}

bool computeAllAutoLocked(const QList<CameraControlInfo> &controls)
{
    bool hasAuto = false;
    bool allAtManual = true;
    for (const auto &c : controls) {
        if (c.isAutoControl && !c.isReadOnly()) {
            hasAuto = true;
            if (!c.hasCurrentValue || c.currentValue != c.manualLockValue) {
                allAtManual = false;
            }
        }
    }
    return hasAuto && allAtManual;
}

} // namespace

class FrameDecoder
{
public:
    FrameDecoder()
    {
        av_log_set_level(AV_LOG_ERROR);
    }

    ~FrameDecoder()
    {
        reset();
    }

    bool configure(uint32_t fourcc, uint32_t width, uint32_t height, uint32_t bytesPerLine, QString *errorOut)
    {
        reset();
        m_fourcc = fourcc;
        m_width = width;
        m_height = height;
        if (av_image_check_size(width, height, 0, nullptr) < 0) {
            if (errorOut) {
                *errorOut = QStringLiteral("Invalid camera frame dimensions.");
            }
            return false;
        }

        AVCodecID codecId = AV_CODEC_ID_NONE;
        switch (fourcc) {
        case V4L2_PIX_FMT_MJPEG:
        case V4L2_PIX_FMT_JPEG:
            codecId = AV_CODEC_ID_MJPEG;
            break;
        case V4L2_PIX_FMT_H264:
            codecId = AV_CODEC_ID_H264;
            break;
        default:
            break;
        }

        if (codecId != AV_CODEC_ID_NONE) {
            const AVCodec *codec = avcodec_find_decoder(codecId);
            if (!codec) {
                if (errorOut) {
                    *errorOut = QStringLiteral("FFmpeg decoder not found for codec.");
                }
                return false;
            }
            m_codecCtx = avcodec_alloc_context3(codec);
            if (!m_codecCtx) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Failed to allocate FFmpeg codec context.");
                }
                return false;
            }
            m_codecCtx->width = static_cast<int>(width);
            m_codecCtx->height = static_cast<int>(height);
            m_codecCtx->thread_count = 2;
            if (avcodec_open2(m_codecCtx, codec, nullptr) < 0) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Failed to open FFmpeg codec.");
                }
                reset();
                return false;
            }
            m_pkt = av_packet_alloc();
            m_frame = av_frame_alloc();
            if (!m_pkt || !m_frame) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Failed to allocate FFmpeg packet/frame.");
                }
                reset();
                return false;
            }
            return true;
        }

        m_rawPixFmt = v4l2ToAvPixelFormat(fourcc);
        if (m_rawPixFmt == AV_PIX_FMT_NONE) {
            if (errorOut) {
                *errorOut = QStringLiteral("Unsupported V4L2 pixel format.");
            }
            return false;
        }
        if (!m_layout.configure(m_rawPixFmt, static_cast<int>(width), static_cast<int>(height), bytesPerLine)) {
            if (errorOut) {
                *errorOut = QStringLiteral("Invalid stride for camera pixel format.");
            }
            return false;
        }
        return true;
    }

    bool decode(const uint8_t *data, size_t size, QImage &outImage)
    {
        if (!data || size == 0) {
            return false;
        }

        if (m_codecCtx) {
            if (size > std::numeric_limits<int>::max() - AV_INPUT_BUFFER_PADDING_SIZE) {
                return false;
            }
            m_packetBuffer.resize(size + AV_INPUT_BUFFER_PADDING_SIZE);
            std::memcpy(m_packetBuffer.data(), data, size);
            std::memset(m_packetBuffer.data() + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);

            m_pkt->data = m_packetBuffer.data();
            m_pkt->size = static_cast<int>(size);

            if (avcodec_send_packet(m_codecCtx, m_pkt) < 0) {
                av_packet_unref(m_pkt);
                return false;
            }
            const int rx = avcodec_receive_frame(m_codecCtx, m_frame);
            av_packet_unref(m_pkt);
            if (rx < 0) {
                return false;
            }

            const int w = m_frame->width > 0 ? m_frame->width : static_cast<int>(m_width);
            const int h = m_frame->height > 0 ? m_frame->height : static_cast<int>(m_height);
            bool fullRange = (m_frame->color_range == AVCOL_RANGE_JPEG);
            const AVPixelFormat srcFmt = normalizeJpegPixelFormat(
                static_cast<AVPixelFormat>(m_frame->format), &fullRange);

            const bool ok = convertToRgb888(
                m_frame->data, m_frame->linesize, srcFmt, w, h, fullRange, outImage);
            av_frame_unref(m_frame);
            return ok;
        }

        const int w = static_cast<int>(m_width);
        const int h = static_cast<int>(m_height);
        const uint8_t *srcData[4]{};
        if (!m_layout.planes(data, size, srcData, m_fourcc == V4L2_PIX_FMT_YVU420)) {
            return false;
        }
        return convertToRgb888(srcData, m_layout.stride, m_rawPixFmt, w, h, false, outImage);
    }

private:
    static AVPixelFormat v4l2ToAvPixelFormat(uint32_t fourcc)
    {
        switch (fourcc) {
        case V4L2_PIX_FMT_YUYV:
            return AV_PIX_FMT_YUYV422;
        case V4L2_PIX_FMT_UYVY:
            return AV_PIX_FMT_UYVY422;
        case V4L2_PIX_FMT_NV12:
            return AV_PIX_FMT_NV12;
        case V4L2_PIX_FMT_NV21:
            return AV_PIX_FMT_NV21;
        case V4L2_PIX_FMT_YUV420:
        case V4L2_PIX_FMT_YVU420:
            return AV_PIX_FMT_YUV420P;
        case V4L2_PIX_FMT_RGB24:
            return AV_PIX_FMT_RGB24;
        case V4L2_PIX_FMT_BGR24:
            return AV_PIX_FMT_BGR24;
        case V4L2_PIX_FMT_GREY:
            return AV_PIX_FMT_GRAY8;
        default:
            return AV_PIX_FMT_NONE;
        }
    }

    bool convertToRgb888(const uint8_t *const srcData[4],
                         const int srcLinesize[4],
                         AVPixelFormat srcFmt,
                         int width,
                         int height,
                         bool fullRange,
                         QImage &outImage)
    {
        if (srcFmt == AV_PIX_FMT_NONE || width <= 0 || height <= 0) {
            return false;
        }

        outImage = QImage(width, height, QImage::Format_RGB888);
        if (outImage.isNull()) {
            return false;
        }
        if (srcFmt == AV_PIX_FMT_RGB24) {
            const int rowBytes = width * 3;
            for (int y = 0; y < height; ++y) {
                std::memcpy(outImage.scanLine(y), srcData[0] + static_cast<ptrdiff_t>(y) * srcLinesize[0], rowBytes);
            }
            return true;
        }

        const bool recreate = !m_swsCtx || m_swsWidth != width || m_swsHeight != height ||
                              m_swsSrcFmt != srcFmt || m_swsFullRange != fullRange;
        if (recreate) {
            m_swsCtx = sws_getCachedContext(
                m_swsCtx, width, height, srcFmt,
                width, height, AV_PIX_FMT_RGB24,
                SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (!m_swsCtx) {
                return false;
            }
            if (fullRange || m_swsFullRange) {
                // A cached context may still be configured for full-range JPEG.
                sws_setColorspaceDetails(
                    m_swsCtx,
                    sws_getCoefficients(SWS_CS_ITU601), fullRange ? 1 : 0,
                    sws_getCoefficients(SWS_CS_ITU709), 1,
                    0, 1 << 16, 1 << 16);
            }
            m_swsWidth = width;
            m_swsHeight = height;
            m_swsSrcFmt = srcFmt;
            m_swsFullRange = fullRange;
        }

        uint8_t *dstData[4] = {outImage.bits(), nullptr, nullptr, nullptr};
        int dstLinesize[4] = {static_cast<int>(outImage.bytesPerLine()), 0, 0, 0};
        return sws_scale(m_swsCtx, srcData, srcLinesize, 0, height, dstData, dstLinesize) == height;
    }

    void reset()
    {
        if (m_swsCtx) {
            sws_freeContext(m_swsCtx);
            m_swsCtx = nullptr;
        }
        if (m_frame) {
            av_frame_free(&m_frame);
        }
        if (m_pkt) {
            av_packet_free(&m_pkt);
        }
        if (m_codecCtx) {
            avcodec_free_context(&m_codecCtx);
        }
        m_swsWidth = 0;
        m_swsHeight = 0;
        m_swsSrcFmt = AV_PIX_FMT_NONE;
        m_swsFullRange = false;
        m_rawPixFmt = AV_PIX_FMT_NONE;
    }

    uint32_t m_fourcc = 0;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    RawFrameLayout m_layout;

    AVCodecContext *m_codecCtx = nullptr;
    AVPacket *m_pkt = nullptr;
    AVFrame *m_frame = nullptr;
    AVPixelFormat m_rawPixFmt = AV_PIX_FMT_NONE;
    std::vector<uint8_t> m_packetBuffer;

    SwsContext *m_swsCtx = nullptr;
    int m_swsWidth = 0;
    int m_swsHeight = 0;
    AVPixelFormat m_swsSrcFmt = AV_PIX_FMT_NONE;
    bool m_swsFullRange = false;
};

V4L2Camera::V4L2Camera(QObject *parent)
    : QObject(parent)
    , m_decoder(std::make_unique<FrameDecoder>())
{
}

V4L2Camera::~V4L2Camera()
{
    close();
}

QString V4L2Camera::devicePath() const
{
    QMutexLocker locker(&m_fdMutex);
    return m_devicePath;
}

bool V4L2Camera::open(const QString &devicePath,
                      uint32_t fourcc,
                      uint32_t width,
                      uint32_t height,
                      double fps,
                      QString *errorOut)
{
    close();

    QMutexLocker locker(&m_fdMutex);
    const QByteArray pathBytes = devicePath.toLocal8Bit();
    const int fd = ::open(pathBytes.constData(), O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("Cannot open %1: %2")
                            .arg(devicePath, QString::fromLocal8Bit(std::strerror(errno)));
        }
        return false;
    }

    struct v4l2_format fmt {};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = width;
    fmt.fmt.pix.height = height;
    fmt.fmt.pix.pixelformat = fourcc;
    fmt.fmt.pix.field = V4L2_FIELD_ANY;

    if (xioctl(fd, VIDIOC_S_FMT, &fmt) != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("VIDIOC_S_FMT failed: %1")
                            .arg(QString::fromLocal8Bit(std::strerror(errno)));
        }
        ::close(fd);
        return false;
    }

    const uint32_t actualFourcc = fmt.fmt.pix.pixelformat;
    const uint32_t actualWidth = fmt.fmt.pix.width;
    const uint32_t actualHeight = fmt.fmt.pix.height;
    const uint32_t actualBytesPerLine = fmt.fmt.pix.bytesperline;

    double actualFps = fps;
    if (fps > 0.0) {
        struct v4l2_streamparm parm {};
        parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        parm.parm.capture.timeperframe.numerator = 1000;
        parm.parm.capture.timeperframe.denominator = static_cast<uint32_t>(qMax(1, qRound(fps * 1000.0)));
        if (xioctl(fd, VIDIOC_S_PARM, &parm) == 0 &&
            parm.parm.capture.timeperframe.numerator > 0 &&
            parm.parm.capture.timeperframe.denominator > 0) {
            actualFps = static_cast<double>(parm.parm.capture.timeperframe.denominator) /
                        static_cast<double>(parm.parm.capture.timeperframe.numerator);
        }
    }

    if (!m_decoder->configure(actualFourcc, actualWidth, actualHeight, actualBytesPerLine, errorOut)) {
        ::close(fd);
        return false;
    }

    struct v4l2_requestbuffers req {};
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(fd, VIDIOC_REQBUFS, &req) != 0 || req.count < 2) {
        if (errorOut) {
            *errorOut = QStringLiteral("VIDIOC_REQBUFS failed: %1")
                            .arg(QString::fromLocal8Bit(std::strerror(errno)));
        }
        ::close(fd);
        return false;
    }

    std::vector<MmapBuffer> buffers(req.count);
    auto cleanupBuffers = [&]() {
        for (auto &buf : buffers) {
            if (buf.start && buf.start != MAP_FAILED) {
                ::munmap(buf.start, buf.length);
            }
        }
        struct v4l2_requestbuffers releaseReq {};
        releaseReq.count = 0;
        releaseReq.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        releaseReq.memory = V4L2_MEMORY_MMAP;
        xioctl(fd, VIDIOC_REQBUFS, &releaseReq);
        ::close(fd);
    };

    for (uint32_t i = 0; i < req.count; ++i) {
        struct v4l2_buffer buf {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(fd, VIDIOC_QUERYBUF, &buf) != 0) {
            if (errorOut) {
                *errorOut = QStringLiteral("VIDIOC_QUERYBUF failed.");
            }
            cleanupBuffers();
            return false;
        }
        void *mapped = ::mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, buf.m.offset);
        if (mapped == MAP_FAILED) {
            if (errorOut) {
                *errorOut = QStringLiteral("mmap failed for capture buffer.");
            }
            cleanupBuffers();
            return false;
        }
        buffers[i] = {mapped, buf.length};
    }

    for (uint32_t i = 0; i < req.count; ++i) {
        struct v4l2_buffer buf {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(fd, VIDIOC_QBUF, &buf) != 0) {
            if (errorOut) {
                *errorOut = QStringLiteral("VIDIOC_QBUF failed.");
            }
            cleanupBuffers();
            return false;
        }
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(fd, VIDIOC_STREAMON, &type) != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("VIDIOC_STREAMON failed: %1")
                            .arg(QString::fromLocal8Bit(std::strerror(errno)));
        }
        cleanupBuffers();
        return false;
    }

    m_fd = fd;
    m_devicePath = devicePath;
    m_fourcc = actualFourcc;
    m_width = actualWidth;
    m_height = actualHeight;
    m_bytesPerLine = actualBytesPerLine;
    m_fps = actualFps;
    m_buffers = std::move(buffers);
    m_savedAutoValues.clear();
    m_autoLocked = false;
    m_stopRequested.store(false);
    m_open.store(true);

    const QList<CameraControlInfo> ctrls = enumerateControlsLocked();
    m_autoLocked = computeAllAutoLocked(ctrls);
    m_captureThread = std::thread(&V4L2Camera::captureLoop, this);
    locker.unlock();

    emit controlsChanged(ctrls);
    return true;
}

void V4L2Camera::close()
{
    m_stopRequested.store(true);
    if (m_captureThread.joinable()) {
        m_captureThread.join();
    }

    QMutexLocker locker(&m_fdMutex);
    m_open.store(false);
    ++m_streamId;
    m_queuedFrame = {};

    if (m_fd >= 0) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        xioctl(m_fd, VIDIOC_STREAMOFF, &type);

        for (auto &buf : m_buffers) {
            if (buf.start && buf.start != MAP_FAILED) {
                ::munmap(buf.start, buf.length);
            }
        }
        m_buffers.clear();

        struct v4l2_requestbuffers req {};
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        xioctl(m_fd, VIDIOC_REQBUFS, &req);

        ::close(m_fd);
        m_fd = -1;
    }

    m_devicePath.clear();
    m_fourcc = 0;
    m_width = 0;
    m_height = 0;
    m_bytesPerLine = 0;
    m_fps = 0.0;
    m_savedAutoValues.clear();
    m_autoLocked = false;
}

void V4L2Camera::queueFrame(QImage frame, double fps)
{
    QMutexLocker locker(&m_fdMutex);
    const bool scheduled = !m_queuedFrame.isNull();
    m_queuedFrame = std::move(frame);
    m_queuedFps = fps;
    if (scheduled) {
        return;
    }

    QMetaObject::invokeMethod(this, [this, stream = m_streamId] {
        QMutexLocker lock(&m_fdMutex);
        if (stream != m_streamId) {
            return;
        }
        const QImage latest = std::move(m_queuedFrame);
        const double latestFps = m_queuedFps;
        lock.unlock();
        emit frameCaptured(latest, latestFps);
    }, Qt::QueuedConnection);
}

void V4L2Camera::captureLoop()
{
    QElapsedTimer window;
    window.start();
    QString failure;
    bool ioError = false;
    int frameCount = 0;
    double rollingFps = 0.0;

    while (!m_stopRequested.load()) {
        struct pollfd pfd {};
        pfd.fd = m_fd;
        pfd.events = POLLIN;

        const int pr = ::poll(&pfd, 1, 100);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            failure = QStringLiteral("Camera poll error.");
            break;
        }
        if (pr == 0) {
            continue;
        }
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            failure = QStringLiteral("Camera disconnected.");
            break;
        }
        if (!(pfd.revents & POLLIN)) {
            continue;
        }

        struct v4l2_buffer buf {};
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;

        if (xioctl(m_fd, VIDIOC_DQBUF, &buf) != 0) {
            if (errno == EAGAIN) {
                continue;
            }
            if (errno == ENODEV || errno == EIO) {
                failure = QStringLiteral("Camera disconnected.");
                break;
            }
            ioError = true;
            failure = QStringLiteral("Frame dequeue error: %1")
                          .arg(QString::fromLocal8Bit(std::strerror(errno)));
            break;
        }

        QImage decoded;
        bool validFrame = false;
        if (!(buf.flags & V4L2_BUF_FLAG_ERROR) && buf.index < m_buffers.size() && buf.bytesused > 0) {
            const auto &mm = m_buffers[buf.index];
            const size_t usable = std::min(static_cast<size_t>(buf.bytesused), mm.length);
            validFrame = m_decoder->decode(static_cast<const uint8_t *>(mm.start), usable, decoded);
        }

        if (xioctl(m_fd, VIDIOC_QBUF, &buf) != 0) {
            ioError = errno != ENODEV && errno != EIO;
            failure = QStringLiteral("Frame requeue error: %1")
                          .arg(QString::fromLocal8Bit(std::strerror(errno)));
            break;
        }

        if (validFrame && !decoded.isNull()) {
            ++frameCount;
            const qint64 elapsed = window.elapsed();
            if (elapsed >= 500) {
                rollingFps = (frameCount * 1000.0) / static_cast<double>(elapsed);
                frameCount = 0;
                window.restart();
            }
            queueFrame(std::move(decoded), rollingFps);
        }
    }

    if (!failure.isEmpty()) {
        // close() joins this thread. Run it on the owner thread and ignore
        // failures from a stream that was already replaced in the meantime.
        QMetaObject::invokeMethod(this, [this, stream = m_streamId, failure, ioError] {
            if (stream == m_streamId) {
                close();
                if (ioError) {
                    emit errorOccurred(failure);
                } else {
                    emit deviceDisconnected(failure);
                }
            }
        }, Qt::QueuedConnection);
    }
}

QList<CameraControlInfo> V4L2Camera::enumerateControls()
{
    QMutexLocker locker(&m_fdMutex);
    return enumerateControlsLocked();
}

QList<CameraControlInfo> V4L2Camera::enumerateControlsLocked()
{
    QList<CameraControlInfo> controls;
    if (m_fd < 0) {
        return controls;
    }

    auto populateMenu = [&](CameraControlInfo &info) {
        if (info.type != V4L2_CTRL_TYPE_MENU && info.type != V4L2_CTRL_TYPE_INTEGER_MENU) {
            return;
        }
        for (int64_t idx = info.minValue; idx <= info.maxValue; ++idx) {
            struct v4l2_querymenu qm {};
            qm.id = info.id;
            qm.index = static_cast<uint32_t>(idx);
            if (xioctl(m_fd, VIDIOC_QUERYMENU, &qm) == 0) {
                CameraControlMenuItem item;
                item.index = static_cast<int32_t>(idx);
                if (info.type == V4L2_CTRL_TYPE_INTEGER_MENU) {
                    item.name = QString::number(qm.value);
                } else {
                    item.name = QString::fromUtf8(reinterpret_cast<const char *>(qm.name)).trimmed();
                }
                info.menuItems.append(item);
            }
        }
    };

    struct v4l2_query_ext_ctrl qext {};
    qext.id = V4L2_CTRL_FLAG_NEXT_CTRL | V4L2_CTRL_FLAG_NEXT_COMPOUND;
    bool usedExt = false;

    while (xioctl(m_fd, VIDIOC_QUERY_EXT_CTRL, &qext) == 0) {
        usedExt = true;
        const uint32_t currentId = qext.id;
        qext.id |= V4L2_CTRL_FLAG_NEXT_CTRL | V4L2_CTRL_FLAG_NEXT_COMPOUND;

        if (qext.type == V4L2_CTRL_TYPE_CTRL_CLASS ||
            (qext.flags & V4L2_CTRL_FLAG_DISABLED) ||
            (qext.flags & V4L2_CTRL_FLAG_WRITE_ONLY) ||
            (qext.flags & V4L2_CTRL_FLAG_HAS_PAYLOAD)) {
            continue;
        }

        if (qext.type != V4L2_CTRL_TYPE_INTEGER &&
            qext.type != V4L2_CTRL_TYPE_BOOLEAN &&
            qext.type != V4L2_CTRL_TYPE_MENU &&
            qext.type != V4L2_CTRL_TYPE_INTEGER_MENU &&
            qext.type != V4L2_CTRL_TYPE_BUTTON) {
            continue;
        }

        CameraControlInfo info;
        info.id = currentId;
        info.name = QString::fromUtf8(qext.name).trimmed();
        info.type = qext.type;
        info.minValue = qext.minimum;
        info.maxValue = qext.maximum;
        info.step = qMax<int64_t>(1, qext.step);
        info.defaultValue = qext.default_value;
        info.flags = qext.flags;
        info.isAutoControl = isAutoControlId(currentId);

        populateMenu(info);
        info.manualLockValue = computeManualLockValue(info);

        if (info.type != V4L2_CTRL_TYPE_BUTTON) {
            struct v4l2_control ctrl {};
            ctrl.id = currentId;
            if (xioctl(m_fd, VIDIOC_G_CTRL, &ctrl) == 0) {
                info.currentValue = ctrl.value;
            } else {
                info.hasCurrentValue = false;
                info.currentValue = info.defaultValue;
            }
        }
        controls.append(info);
    }

    if (!usedExt) {
        struct v4l2_queryctrl qctrl {};
        qctrl.id = V4L2_CTRL_FLAG_NEXT_CTRL;
        while (xioctl(m_fd, VIDIOC_QUERYCTRL, &qctrl) == 0) {
            const uint32_t currentId = qctrl.id;
            qctrl.id |= V4L2_CTRL_FLAG_NEXT_CTRL;

            if (qctrl.type == V4L2_CTRL_TYPE_CTRL_CLASS ||
                (qctrl.flags & V4L2_CTRL_FLAG_DISABLED) ||
                (qctrl.flags & V4L2_CTRL_FLAG_WRITE_ONLY)) {
                continue;
            }

            CameraControlInfo info;
            info.id = currentId;
            info.name = QString::fromUtf8(reinterpret_cast<const char *>(qctrl.name)).trimmed();
            info.type = qctrl.type;
            info.minValue = qctrl.minimum;
            info.maxValue = qctrl.maximum;
            info.step = qMax<int64_t>(1, qctrl.step);
            info.defaultValue = qctrl.default_value;
            info.flags = qctrl.flags;
            info.isAutoControl = isAutoControlId(currentId);
            populateMenu(info);
            info.manualLockValue = computeManualLockValue(info);

            if (info.type != V4L2_CTRL_TYPE_BUTTON) {
                struct v4l2_control ctrl {};
                ctrl.id = currentId;
                if (xioctl(m_fd, VIDIOC_G_CTRL, &ctrl) == 0) {
                    info.currentValue = ctrl.value;
                } else {
                    info.hasCurrentValue = false;
                    info.currentValue = info.defaultValue;
                }
            }
            controls.append(info);
        }
    }

    return controls;
}

bool V4L2Camera::setControlLocked(uint32_t id, int32_t value, QString *errorOut)
{
    if (m_fd < 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("Camera is not open.");
        }
        return false;
    }

    struct v4l2_control ctrl {};
    ctrl.id = id;
    ctrl.value = value;
    if (xioctl(m_fd, VIDIOC_S_CTRL, &ctrl) != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("VIDIOC_S_CTRL failed: %1")
                            .arg(QString::fromLocal8Bit(std::strerror(errno)));
        }
        return false;
    }
    return true;
}

bool V4L2Camera::setControl(uint32_t id, int32_t value, QString *errorOut)
{
    QList<CameraControlInfo> updated;
    bool ok = false;
    {
        QMutexLocker locker(&m_fdMutex);
        ok = setControlLocked(id, value, errorOut);
        if (ok) {
            m_savedAutoValues.remove(id);
            updated = enumerateControlsLocked();
            m_autoLocked = computeAllAutoLocked(updated);
        }
    }

    if (ok) {
        emit controlsChanged(updated);
    }
    return ok;
}

bool V4L2Camera::lockAllAutoControls(bool lock)
{
    QList<CameraControlInfo> updated;
    bool success = false;
    {
        QMutexLocker locker(&m_fdMutex);
        if (m_fd < 0) {
            return false;
        }

        const QList<CameraControlInfo> ctrls = enumerateControlsLocked();
        bool allSucceeded = true;
        bool hasAuto = false;
        for (const auto &ctrl : ctrls) {
            if (!ctrl.isAutoControl || ctrl.isReadOnly()) {
                continue;
            }
            hasAuto = true;
            if (!ctrl.hasCurrentValue) {
                allSucceeded = false;
                continue;
            }
            if (lock && !m_savedAutoValues.contains(ctrl.id)) {
                m_savedAutoValues.insert(ctrl.id, static_cast<int32_t>(ctrl.currentValue));
            }
            const int32_t target = lock ? ctrl.manualLockValue
                                        : m_savedAutoValues.value(ctrl.id, static_cast<int32_t>(ctrl.defaultValue));
            if (ctrl.currentValue != target && !setControlLocked(ctrl.id, target, nullptr)) {
                allSucceeded = false;
            } else if (!lock) {
                m_savedAutoValues.remove(ctrl.id);
            }
        }
        updated = enumerateControlsLocked();
        m_autoLocked = computeAllAutoLocked(updated);
        success = hasAuto && allSucceeded && (!lock || m_autoLocked);
    }

    emit controlsChanged(updated);
    return success;
}

bool V4L2Camera::areAutoControlsLocked() const
{
    QMutexLocker locker(&m_fdMutex);
    return m_autoLocked;
}

bool V4L2Camera::resetControlsToDefault()
{
    QList<CameraControlInfo> updated;
    {
        QMutexLocker locker(&m_fdMutex);
        if (m_fd < 0) {
            return false;
        }

        const QList<CameraControlInfo> ctrls = enumerateControlsLocked();
        // Reset manual controls first while they may still be writable, then auto controls.
        for (const auto &ctrl : ctrls) {
            if (!ctrl.isAutoControl && !ctrl.isReadOnly() && ctrl.type != V4L2_CTRL_TYPE_BUTTON) {
                setControlLocked(ctrl.id, static_cast<int32_t>(ctrl.defaultValue), nullptr);
            }
        }
        for (const auto &ctrl : ctrls) {
            if (ctrl.isAutoControl && !ctrl.isReadOnly() && ctrl.type != V4L2_CTRL_TYPE_BUTTON) {
                setControlLocked(ctrl.id, static_cast<int32_t>(ctrl.defaultValue), nullptr);
            }
        }
        m_savedAutoValues.clear();
        updated = enumerateControlsLocked();
        m_autoLocked = computeAllAutoLocked(updated);
    }

    emit controlsChanged(updated);
    return true;
}

ExposureGainSettings V4L2Camera::computeExposureGainSettings(const QList<CameraControlInfo> &controls)
{
    ExposureGainSettings s;
    if (controls.isEmpty()) {
        s.statusSummary = QStringLiteral("No camera open");
        return s;
    }

    s.exposureFixed = true;
    s.gainIsoFixed = true;

    for (const auto &ctrl : controls) {
        const bool known = ctrl.hasCurrentValue && !(ctrl.flags & V4L2_CTRL_FLAG_VOLATILE);
        switch (ctrl.id) {
        case V4L2_CID_EXPOSURE_AUTO:
            if (!known || ctrl.currentValue != V4L2_EXPOSURE_MANUAL) {
                s.exposureFixed = false;
            }
            break;
        case V4L2_CID_EXPOSURE_AUTO_PRIORITY:
            if (!known || ctrl.currentValue != 0) {
                s.exposureFixed = false;
            }
            break;
        case V4L2_CID_AUTOGAIN:
        case V4L2_CID_ISO_SENSITIVITY_AUTO:
            if (!known || ctrl.currentValue != 0) {
                s.gainIsoFixed = false;
            }
            break;
        case V4L2_CID_EXPOSURE:
        case V4L2_CID_EXPOSURE_ABSOLUTE:
            s.exposureFixed &= known && !ctrl.isInactive();
            s.hasExposureControl = true;
            s.exposureValue = ctrl.currentValue;
            break;
        case V4L2_CID_GAIN:
            s.gainIsoFixed &= known && !ctrl.isInactive();
            s.hasGainControl = true;
            s.gainValue = ctrl.currentValue;
            break;
        case V4L2_CID_ISO_SENSITIVITY:
            s.gainIsoFixed &= known && !ctrl.isInactive();
            s.hasIsoControl = true;
            s.isoValue = ctrl.currentValue;
            break;
        case V4L2_CID_ANALOGUE_GAIN:
            s.gainIsoFixed &= known && !ctrl.isInactive();
            s.hasAnalogueGainControl = true;
            s.analogueGainValue = ctrl.currentValue;
            break;
        case V4L2_CID_DIGITAL_GAIN:
            s.gainIsoFixed &= known && !ctrl.isInactive();
            s.hasDigitalGainControl = true;
            s.digitalGainValue = ctrl.currentValue;
            break;
        default:
            break;
        }
    }

    QStringList parts;
    parts << QStringLiteral("Exposure: %1").arg(
        s.exposureFixed
            ? (s.hasExposureControl ? QStringLiteral("Fixed (%1)").arg(s.exposureValue) : QStringLiteral("Fixed"))
            : QStringLiteral("AUTO"));

    QStringList gainParts;
    if (s.hasGainControl) {
        gainParts << QStringLiteral("Gain=%1").arg(s.gainValue);
    }
    if (s.hasIsoControl) {
        gainParts << QStringLiteral("ISO=%1").arg(s.isoValue);
    }
    if (s.hasAnalogueGainControl) {
        gainParts << QStringLiteral("AGain=%1").arg(s.analogueGainValue);
    }
    if (s.hasDigitalGainControl) {
        gainParts << QStringLiteral("DGain=%1").arg(s.digitalGainValue);
    }

    const QString gainDetail = gainParts.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(gainParts.join(QStringLiteral(", ")));
    parts << QStringLiteral("Gain/ISO: %1%2")
                 .arg(s.gainIsoFixed ? QStringLiteral("Fixed") : QStringLiteral("AUTO"), gainDetail);
    s.statusSummary = parts.join(QStringLiteral(" | "));
    return s;
}

ExposureGainSettings V4L2Camera::exposureGainSettings()
{
    QMutexLocker locker(&m_fdMutex);
    return computeExposureGainSettings(enumerateControlsLocked());
}

bool V4L2Camera::lockExposureAndGain()
{
    QList<CameraControlInfo> updated;
    {
        QMutexLocker locker(&m_fdMutex);
        if (m_fd < 0) {
            return false;
        }

        const QList<CameraControlInfo> ctrls = enumerateControlsLocked();
        for (const auto &ctrl : ctrls) {
            if (ctrl.isReadOnly() || !ctrl.hasCurrentValue) {
                continue;
            }
            if (ctrl.id == V4L2_CID_EXPOSURE_AUTO ||
                ctrl.id == V4L2_CID_EXPOSURE_AUTO_PRIORITY ||
                ctrl.id == V4L2_CID_AUTOGAIN ||
                ctrl.id == V4L2_CID_ISO_SENSITIVITY_AUTO) {
                if (!m_savedAutoValues.contains(ctrl.id)) {
                    m_savedAutoValues.insert(ctrl.id, static_cast<int32_t>(ctrl.currentValue));
                }
                setControlLocked(ctrl.id, ctrl.manualLockValue, nullptr);
            }
        }
        updated = enumerateControlsLocked();
        m_autoLocked = computeAllAutoLocked(updated);
    }

    emit controlsChanged(updated);
    return computeExposureGainSettings(updated).isFixed();
}
