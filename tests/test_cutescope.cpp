#include <QtTest>

#include "cameramonitor.h"
#include "formatdialog.h"
#include "imageprocessor.h"
#include "mainwindow.h"
#include "microscopeview.h"
#include "rawframe.h"
#include "v4l2camera.h"

#include <QCheckBox>
#include <QColor>
#include <QDial>
#include <QToolButton>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabWidget>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <vector>

namespace {

QImage makeSyntheticMicroscopyImage(int w, int h)
{
    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        uint8_t *row = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const double dx = static_cast<double>(x - w / 2);
            const double dy = static_cast<double>(y - h / 2);
            const double r = std::hypot(dx, dy);
            const bool cell = (r < 22.0) || (std::hypot(x - w / 4.0, y - h / 3.0) < 10.0);
            const int bg = 45 + (x * 40) / w + (y * 25) / h;
            const int val = cell ? std::min(235, bg + 130) : bg;
            row[0] = static_cast<uint8_t>(val);
            row[1] = static_cast<uint8_t>(std::min(255, val + 10));
            row[2] = static_cast<uint8_t>(std::max(0, val - 15));
            row += 3;
        }
    }
    return img;
}

bool imageHasNonZeroContent(const QImage &img)
{
    if (img.isNull()) {
        return false;
    }
    const QImage rgb = img.convertToFormat(QImage::Format_RGB888);
    uint64_t sum = 0;
    const int stepY = std::max(1, rgb.height() / 32);
    const int stepX = std::max(1, rgb.width() / 32);
    for (int y = 0; y < rgb.height(); y += stepY) {
        const uint8_t *row = rgb.constScanLine(y);
        for (int x = 0; x < rgb.width(); x += stepX) {
            sum += row[x * 3] + row[x * 3 + 1] + row[x * 3 + 2];
        }
    }
    return sum > 0;
}

QImage makeTexturedMicroscopyImage(int w, int h, int shiftX, int shiftY, int brightnessBias = 0)
{
    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        uint8_t *row = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const double ux = static_cast<double>(x - shiftX);
            const double uy = static_cast<double>(y - shiftY);

            double val = 45.0;
            const double d1 = std::hypot(ux - w * 0.5, uy - h * 0.5);
            if (d1 < 18.0) {
                val += (d1 < 8.0) ? 140.0 : 85.0;
            }
            const double d2 = std::hypot(ux - (w * 0.5 + 14.0), uy - (h * 0.5 - 10.0));
            if (d2 < 6.0) {
                val -= 65.0;
            }
            const double d3 = std::hypot(ux - (w * 0.5 - 11.0), uy - (h * 0.5 + 12.0));
            if (d3 < 5.0) {
                val += 110.0;
            }
            // Subtle background micro-texture across whole field
            val += 18.0 * std::sin(ux * 0.17) * std::cos(uy * 0.19);
            const int iv = std::clamp(qRound(val) + brightnessBias, 0, 255);
            row[0] = static_cast<uint8_t>(iv);
            row[1] = static_cast<uint8_t>(std::clamp(iv + 8, 0, 255));
            row[2] = static_cast<uint8_t>(std::clamp(iv - 6, 0, 255));
            row += 3;
        }
    }
    return img;
}

QImage makeMultiFeatureMicroscopyImage(int w,
                                       int h,
                                       double shiftX,
                                       double shiftY,
                                       double rotDeg,
                                       int corruptFeatureIndex = -1)
{
    const QList<QPointF> features = {
        QPointF(150.0, 110.0),
        QPointF(250.0, 115.0),
        QPointF(245.0, 195.0),
        QPointF(155.0, 190.0)
    };

    const double cx = w * 0.5;
    const double cy = h * 0.5;
    const double rad = qDegreesToRadians(rotDeg);
    const double cosP = std::cos(rad);
    const double sinP = std::sin(rad);
    const double cosM = std::cos(-rad);
    const double sinM = std::sin(-rad);

    QPointF corruptCenter(-1000.0, -1000.0);
    if (corruptFeatureIndex >= 0 && corruptFeatureIndex < features.size()) {
        const QPointF rel = features[corruptFeatureIndex] - QPointF(cx, cy);
        corruptCenter = QPointF(cx + cosP * rel.x() - sinP * rel.y() + shiftX,
                                cy + sinP * rel.x() + cosP * rel.y() + shiftY);
    }

    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        uint8_t *row = img.scanLine(y);
        for (int x = 0; x < w; ++x) {
            if (corruptFeatureIndex >= 0 &&
                std::abs(x - corruptCenter.x()) < 22.0 &&
                std::abs(y - corruptCenter.y()) < 22.0) {
                // Occlude/corrupt feature with uniform dark blob
                row[0] = 30;
                row[1] = 30;
                row[2] = 30;
                row += 3;
                continue;
            }

            const double dx = static_cast<double>(x) - cx - shiftX;
            const double dy = static_cast<double>(y) - cy - shiftY;
            const double ux = cx + cosM * dx - sinM * dy;
            const double uy = cy + sinM * dx + cosM * dy;

            double val = 60.0 + 16.0 * std::sin(ux * 0.14) * std::cos(uy * 0.16);
            for (int fi = 0; fi < features.size(); ++fi) {
                const QPointF &fp = features[fi];
                const double fx = ux - fp.x();
                const double fy = uy - fp.y();
                const double d = std::hypot(fx, fy);
                if (d < 13.0) {
                    val += 110.0 * std::exp(-(d * d) / 28.0);
                    // Asymmetric sub-features so orientation and sub-pixel X/Y lock tightly
                    const double dSub1 = std::hypot(fx - 5.0, fy - 3.0);
                    const double dSub2 = std::hypot(fx + 4.0, fy + 5.0);
                    val -= 65.0 * std::exp(-(dSub1 * dSub1) / 8.0);
                    val += 75.0 * std::exp(-(dSub2 * dSub2) / 9.0);
                }
            }

            const int iv = std::clamp(qRound(val), 0, 255);
            row[0] = static_cast<uint8_t>(iv);
            row[1] = static_cast<uint8_t>(std::clamp(iv + 6, 0, 255));
            row[2] = static_cast<uint8_t>(std::clamp(iv - 4, 0, 255));
            row += 3;
        }
    }
    return img;
}

// Keep the original device open so a hot-plug cannot redirect cleanup to
// another camera. Capture the controls before the test makes any edits.
class LiveCameraGuard : public QObject
{
public:
    explicit LiveCameraGuard(V4L2Camera &camera)
        : m_camera(camera)
    {
        if (!m_device.open(QIODevice::ReadWrite)) {
            return;
        }
        m_format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        m_params.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        m_hasFormat = ::ioctl(m_device.handle(), VIDIOC_G_FMT, &m_format) == 0;
        m_hasParams = ::ioctl(m_device.handle(), VIDIOC_G_PARM, &m_params) == 0 &&
                      (m_params.parm.capture.capability & V4L2_CAP_TIMEPERFRAME);
        connect(&camera, &V4L2Camera::controlsChanged, this,
                [this](const QList<CameraControlInfo> &controls) { m_controls = controls; },
                Qt::SingleShotConnection);
    }

    bool ready() const { return m_hasFormat; }

    ~LiveCameraGuard() override
    {
        const bool wasOpen = m_camera.isOpen();
        m_camera.close();
        if (!m_hasFormat || (!wasOpen && m_controls.isEmpty())) {
            return;
        }
        const int fd = m_device.handle();
        bool restored = ::ioctl(fd, VIDIOC_S_FMT, &m_format) == 0;
        if (m_hasParams) {
            restored &= ::ioctl(fd, VIDIOC_S_PARM, &m_params) == 0;
        }
        // Restore auto modes first to re-enable the original manual controls.
        for (bool automatic : {true, false}) {
            for (const auto &initial : m_controls) {
                if (initial.isAutoControl != automatic || !initial.hasCurrentValue || initial.isReadOnly() ||
                    initial.isInactive() || initial.type == V4L2_CTRL_TYPE_BUTTON ||
                    (initial.flags & V4L2_CTRL_FLAG_VOLATILE)) {
                    continue;
                }
                v4l2_control ctrl{};
                ctrl.id = initial.id;
                if (::ioctl(fd, VIDIOC_G_CTRL, &ctrl) != 0) {
                    restored = false;
                } else if (ctrl.value != initial.currentValue) {
                    ctrl.value = static_cast<int32_t>(initial.currentValue);
                    restored &= ::ioctl(fd, VIDIOC_S_CTRL, &ctrl) == 0;
                }
            }
        }
        if (!restored) {
            QTest::qFail("Could not restore all original camera settings", __FILE__, __LINE__);
        }
    }

private:
    V4L2Camera &m_camera;
    QFile m_device{QStringLiteral("/dev/video0")};
    v4l2_format m_format{};
    v4l2_streamparm m_params{};
    bool m_hasFormat = false;
    bool m_hasParams = false;
    QList<CameraControlInfo> m_controls;
};

} // namespace

class TestCuteScope : public QObject
{
    Q_OBJECT

private slots:
    void testStartupTabWidths();
    void testRawFrameLayout();
    void testExposureGainReadback();
    void testWorkerReset();
    void testDigitalAdjustments();
    void testGmicMicroscopyFilters();
    void testMicroscopeViewTransforms();
    void testCrosshairRendering();
    void testFeatureStabilization();
    void testMultiPointRigidStabilization();
    void testDarkFrameCorrection();
    void testMainWindowIntegration();
    void testLiveV4L2Camera();
    void testManualControlAdjustWhileAutoLocked();
    void testDarkCorrectionExposureGainEnforcement();
};

void TestCuteScope::testRawFrameLayout()
{
    RawFrameLayout layout;
    uint8_t buffer[64]{};
    const uint8_t *planes[4]{};

    QVERIFY(!layout.configure(AV_PIX_FMT_RGB24, 4, 2, 11));
    QVERIFY(!layout.configure(AV_PIX_FMT_YUYV422, 3, 2, 6));
    QVERIFY(!layout.configure(AV_PIX_FMT_GRAY8, 4, 2, UINT32_MAX));
    QVERIFY(layout.configure(AV_PIX_FMT_RGB24, 4, 2, 16));
    QVERIFY(!layout.planes(buffer, 31, planes, false));
    QVERIFY(layout.planes(buffer, 32, planes, false));
    QVERIFY(!planes[1]);

    // Two rows of chroma for three rows of luma.
    for (const auto format : {AV_PIX_FMT_NV12, AV_PIX_FMT_NV21}) {
        QVERIFY(layout.configure(format, 4, 3, 8));
        QVERIFY(!layout.planes(buffer, 39, planes, false));
        QVERIFY(layout.planes(buffer, 40, planes, false));
        QCOMPARE(planes[1] - buffer, 24);
        QVERIFY(!layout.configure(format, 3, 3, 3));
        QVERIFY(layout.configure(format, 3, 3, 0));
        QCOMPARE(layout.bytes, 17u);
    }

    QVERIFY(layout.configure(AV_PIX_FMT_YUV420P, 4, 3, 8));
    QVERIFY(!layout.planes(buffer, 39, planes, true));
    QVERIFY(layout.planes(buffer, 40, planes, true));
    QCOMPARE(planes[2] - buffer, 24);
    QCOMPARE(planes[1] - buffer, 32);
    QVERIFY(layout.configure(AV_PIX_FMT_YUV420P, 3, 3, 0));
    QCOMPARE(layout.bytes, 17u);
}

void TestCuteScope::testExposureGainReadback()
{
    CameraControlInfo mode, exposure, gain;
    mode.id = V4L2_CID_EXPOSURE_AUTO;
    mode.currentValue = V4L2_EXPOSURE_AUTO;
    exposure.id = V4L2_CID_EXPOSURE;
    exposure.currentValue = 20;
    gain.id = V4L2_CID_GAIN;
    auto readSettings = [&] {
        return V4L2Camera::computeExposureGainSettings({mode, exposure, gain});
    };
    QVERIFY(!readSettings().isFixed());
    mode.currentValue = V4L2_EXPOSURE_MANUAL;
    const auto initial = readSettings();
    QVERIFY(initial.isFixed());
    exposure.currentValue++;
    QVERIFY(!initial.matchesCalibration(readSettings()));
    exposure.hasCurrentValue = false;
    QVERIFY(!readSettings().isFixed());
    exposure.hasCurrentValue = true;
    gain.flags = V4L2_CTRL_FLAG_INACTIVE;
    QVERIFY(!readSettings().isFixed());
    gain.flags = V4L2_CTRL_FLAG_VOLATILE;
    QVERIFY(!readSettings().isFixed());
}

void TestCuteScope::testWorkerReset()
{
    FrameProcessorWorker worker;
    QSignalSpy frames(&worker, &FrameProcessorWorker::frameReady);
    const QImage frame = makeMultiFeatureMicroscopyImage(400, 300, 0, 0, 0);
    worker.submitFrame(frame);
    worker.addStabilizationPoint({150, 110});
    worker.addStabilizationPoint({250, 115});
    worker.addStabilizationPoint({245, 195});
    worker.start();
    QTRY_COMPARE(frames.count(), 1);
    QCOMPARE(frames.takeFirst().at(3).value<StabilizationState>().points.size(), 3);

    // Queue edits while stopped so they are processed in one batch.
    worker.stop();
    worker.removeLastStabilizationPoint();
    worker.removeLastStabilizationPoint();
    worker.start();
    QTRY_COMPARE(frames.count(), 1);
    QCOMPARE(frames.takeFirst().at(3).value<StabilizationState>().points.size(), 1);
    worker.stop();
    worker.clearFrame();
    worker.submitFrame(frame);
    worker.addStabilizationPoint({155, 190});
    worker.start();
    QTRY_COMPARE(frames.count(), 1);
    const auto state = frames.takeFirst().at(3).value<StabilizationState>();
    QCOMPARE(state.points.size(), 1);
    QCOMPARE(state.points.first().anchorPoint, QPointF(155, 190));

    // Queue a stream reset ahead of any result from the old frame.
    const auto replacement = makeSyntheticMicroscopyImage(64, 48);
    QMetaObject::invokeMethod(&worker, [&worker, replacement] {
        worker.clearFrame();
        worker.submitFrame(replacement);
    }, Qt::QueuedConnection);
    worker.submitFrame(frame);
    QTRY_COMPARE(frames.count(), 1);
    QCOMPARE(frames.first().at(0).value<QImage>(), replacement);
    QVERIFY(!frames.first().at(3).value<StabilizationState>().active);
}

void TestCuteScope::testDigitalAdjustments()
{
    QImage base(8, 8, QImage::Format_RGB888);
    base.fill(QColor(180, 60, 60));

    // Identity
    {
        QImage img = base.copy();
        applyDigitalAdjustments(img, DigitalAdjustments{0, 0, 0});
        QCOMPARE(img.pixelColor(2, 2), QColor(180, 60, 60));
    }

    // Brightness +20 -> +51
    {
        QImage img = base.copy();
        applyDigitalAdjustments(img, DigitalAdjustments{20, 0, 0});
        const QColor c = img.pixelColor(2, 2);
        QVERIFY(c.red() > 220 && c.green() > 100 && c.blue() > 100);
    }

    // Contrast +50 around 128 -> pushes 180 higher and 60 lower
    {
        QImage img = base.copy();
        applyDigitalAdjustments(img, DigitalAdjustments{0, 50, 0});
        const QColor c = img.pixelColor(2, 2);
        QVERIFY(c.red() > 180);
        QVERIFY(c.green() < 60);
    }

    // Hue +120 degrees maps pure-ish red (180, 60, 60) -> green (60, 180, 60)
    {
        QImage img = base.copy();
        applyDigitalAdjustments(img, DigitalAdjustments{0, 0, 120});
        const QColor c = img.pixelColor(2, 2);
        QVERIFY(qAbs(c.red() - 60) <= 2);
        QVERIFY(qAbs(c.green() - 180) <= 2);
        QVERIFY(qAbs(c.blue() - 60) <= 2);
    }
}

void TestCuteScope::testGmicMicroscopyFilters()
{
    GmicEngine engine;
    const QImage input = makeSyntheticMicroscopyImage(96, 72);
    const auto &presets = GmicFilterCatalog::presets();
    QVERIFY(presets.size() >= 20);

    for (const auto &preset : presets) {
        if (preset.isCustom) {
            continue;
        }
        const QString cmd = GmicFilterCatalog::buildCommand(
            preset, preset.param1.defaultValue, preset.param2.defaultValue);
        QImage output;
        QString err;
        const bool ok = engine.applyFilter(input, cmd, output, &err);
        QVERIFY2(ok, qPrintable(QStringLiteral("Filter %1 failed: %2").arg(preset.id, err)));
        QCOMPARE(output.size(), input.size());
        QCOMPARE(output.format(), QImage::Format_RGB888);
    }

    // Invalid custom command must fail gracefully and recover on next valid call
    QImage badOut;
    QString badErr;
    QVERIFY(!engine.applyFilter(input, QStringLiteral("nonexistent_gmic_command_xyz 1,2"), badOut, &badErr));
    QVERIFY(!badErr.isEmpty());

    QImage recoveredOut;
    QString recErr;
    QVERIFY(engine.applyFilter(input, QStringLiteral("negate 255 cut 0,255"), recoveredOut, &recErr));
    QCOMPARE(recoveredOut.size(), input.size());

    engine.requestAbort();
    QVERIFY(!engine.applyFilter(input, QStringLiteral("blur 1"), recoveredOut, &recErr));
    engine.requestAbort(false);
    QVERIFY(engine.applyFilter(input, QStringLiteral("fill nan"), recoveredOut, &recErr));
    QCOMPARE(recoveredOut.pixelColor(0, 0), QColor(Qt::black));
}

void TestCuteScope::testMicroscopeViewTransforms()
{
    MicroscopeView view;
    view.resize(640, 480);
    const QImage frame = makeSyntheticMicroscopyImage(640, 480);
    view.setFrame(frame);

    // Dynamic scaling on window resize
    const double scaleSmall = view.totalScale();
    QVERIFY(qAbs(scaleSmall - 1.0) < 1e-4);
    view.resize(1280, 960);
    const double scaleLarge = view.totalScale();
    QVERIFY(qAbs(scaleLarge - 2.0) < 1e-4);

    // Mouse-pointer-centered zoom with arbitrary rotation and horizontal flip
    view.resize(800, 600);
    view.setRotationDegrees(37.5);
    view.setFlipHorizontal(true);
    view.setZoomCentered(2.0);

    const QPointF mousePos(275.0, 190.0);
    const QPointF imgPtBefore = view.viewportToImage(mousePos);
    view.zoomAtPoint(5.0, mousePos);
    const QPointF viewPtAfter = view.imageToViewport(imgPtBefore);
    QVERIFY(QLineF(mousePos, viewPtAfter).length() < 1e-3);

    // Up/Down arrow key zoom is centered on view (ignores cursor position)
    view.resetView();
    const QPointF imgCenter(frame.width() * 0.5, frame.height() * 0.5);
    view.handleNavigationKeyPress(Qt::Key_Up, false);
    QVERIFY(view.zoom() > 1.1);
    const QPointF centerInView = view.imageToViewport(imgCenter);
    QVERIFY(QLineF(centerInView, QPointF(view.width() * 0.5, view.height() * 0.5)).length() < 1e-3);
    view.handleNavigationKeyPress(Qt::Key_Down, false);
    QVERIFY(qAbs(view.zoom() - 1.0) < 1e-3);

    // WASD panning moves in all 4 directions when zoomed in, and clamps at 1.0x
    view.setZoomCentered(4.0);
    const QPointF pan0 = view.panOffset();
    view.handleNavigationKeyPress(Qt::Key_D, false);
    view.handleNavigationKeyRelease(Qt::Key_D, false);
    QVERIFY(view.panOffset().x() > pan0.x());

    const QPointF panRight = view.panOffset();
    view.handleNavigationKeyPress(Qt::Key_A, false);
    view.handleNavigationKeyRelease(Qt::Key_A, false);
    QVERIFY(view.panOffset().x() < panRight.x());

    view.handleNavigationKeyPress(Qt::Key_S, false);
    view.handleNavigationKeyRelease(Qt::Key_S, false);
    QVERIFY(view.panOffset().y() > pan0.y());

    const QPointF panDown = view.panOffset();
    view.handleNavigationKeyPress(Qt::Key_W, false);
    view.handleNavigationKeyRelease(Qt::Key_W, false);
    QVERIFY(view.panOffset().y() < panDown.y());

    view.setZoomCentered(1.0);
    QVERIFY(QLineF(view.panOffset(), QPointF(0.0, 0.0)).length() < 1e-6);

    QSignalSpy cancelled(&view, &MicroscopeView::stabilizationPickCancelled);
    view.setZoomCentered(2.0);
    view.setStabilizationPickMode(true);
    view.resetView();
    QVERIFY(!view.isStabilizationPickMode());
    QCOMPARE(cancelled.count(), 1);

    // Double-click signal emission
    QSignalSpy dblSpy(&view, &MicroscopeView::doubleClicked);
    QMouseEvent dblEv(QEvent::MouseButtonDblClick, QPointF(100, 100), QPointF(100, 100),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&view, &dblEv);
    QCOMPARE(dblSpy.count(), 1);

    // Grid rendering in both modes
    QPixmap target(view.size());
    view.setGridEnabled(true);
    view.setGridMode(MicroscopeView::GridMode::ScreenReticle);
    view.render(&target);
    view.setGridMode(MicroscopeView::GridMode::ImageGrid);
    view.render(&target);
}

void TestCuteScope::testCrosshairRendering()
{
    MicroscopeView view;
    view.resize(320, 240);
    QImage black(320, 240, QImage::Format_RGB888);
    black.fill(Qt::black);
    view.setFrame(black);
    view.setGridMode(MicroscopeView::GridMode::ScreenReticle);
    view.setGridSpacing(64);
    view.setGridCrosshair(true);
    view.setGridEnabled(true);

    QImage rendered(320, 240, QImage::Format_ARGB32);
    rendered.fill(Qt::black);
    view.render(&rendered);

    const int cx = view.width() / 2;
    const int cy = view.height() / 2;
    auto isYellowAxisPixel = [](const QColor &c) {
        return c.red() > 120 && c.green() > 100 && c.blue() < 80;
    };

    // Non-tick horizontal scanlines above and below center must only have yellow at the single center axis
    for (int y : {cy - 8, cy + 8, cy - 24, cy + 24}) {
        int yellowCount = 0;
        for (int x = 0; x < rendered.width(); ++x) {
            if (isYellowAxisPixel(rendered.pixelColor(x, y))) {
                QVERIFY2(qAbs(x - cx) <= 1,
                         qPrintable(QStringLiteral("Unexpected yellow pixel at (%1, %2)").arg(x).arg(y)));
                ++yellowCount;
            }
        }
        QVERIFY(yellowCount >= 1);
    }

    // Upper and lower tick rows (tickStep = 64 / 4 = 16) must stay tightly within |x - cx| <= 5
    for (int y : {cy - 16, cy + 16}) {
        int yellowCount = 0;
        for (int x = 0; x < rendered.width(); ++x) {
            if (isYellowAxisPixel(rendered.pixelColor(x, y))) {
                QVERIFY2(qAbs(x - cx) <= 5,
                         qPrintable(QStringLiteral("Spurious diagonal tick pixel at (%1, %2)").arg(x).arg(y)));
                ++yellowCount;
            }
        }
        QVERIFY(yellowCount >= 5);
    }
}

void TestCuteScope::testStartupTabWidths()
{
    MainWindow win(nullptr, false);
    win.resize(win.width(), 480);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    auto *tabs = win.findChild<QTabWidget *>("tabWidget");
    QVERIFY(tabs);
    QCOMPARE(tabs->currentIndex(), 0);
    auto *dial = tabs->findChild<QDial *>("rotationDial");
    QVERIFY(dial);
    QVERIFY(dial->maximumWidth() > 84);
    auto *rotationGroup = tabs->findChild<QWidget *>("rotGroup");
    QVERIFY(rotationGroup);
    QCOMPARE(rotationGroup->findChildren<QToolButton *>().size(), 4);
    for (int i = 0; i < tabs->count(); ++i) {
        tabs->setCurrentIndex(i);
        auto *scroll = tabs->currentWidget()->findChild<QScrollArea *>();
        QVERIFY(scroll);
        QTRY_VERIFY(scroll->viewport()->width() >= scroll->widget()->sizeHint().width());
        QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    }
}

void TestCuteScope::testMainWindowIntegration()
{
    MainWindow win(nullptr, false);
    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    // Navigation in another window should never zoom the microscope.
    FormatDialog other(&win);
    QTest::keyClick(&other, Qt::Key_Up);
    QCOMPARE(win.microscopeView()->zoom(), 1.0);

    // Double-click on view toggles fullscreen on and off
    QVERIFY(!win.isFullScreen());
    QMouseEvent dblEv(QEvent::MouseButtonDblClick, QPointF(100, 100), QPointF(100, 100),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(win.microscopeView(), &dblEv);
    QCoreApplication::processEvents();
    QVERIFY(win.isFullScreen());

    // Space must work when the controls dock is hidden.
    QPushButton *freeze = nullptr;
    for (auto *button : win.findChildren<QPushButton *>()) {
        if (button->text() == QStringLiteral("Freeze")) {
            freeze = button;
        }
    }
    QVERIFY(freeze);
    QTest::keyClick(win.microscopeView(), Qt::Key_Space);
    QVERIFY(freeze->isChecked());
    QTest::keyClick(win.microscopeView(), Qt::Key_Space);
    QVERIFY(!freeze->isChecked());

    QApplication::sendEvent(win.microscopeView(), &dblEv);
    QCoreApplication::processEvents();
    QVERIFY(!win.isFullScreen());

    // Native resolution resize
    win.resizeToNativeResolution(QSize(640, 480));
    QCoreApplication::processEvents();
    QVERIFY(win.microscopeView()->width() >= 320);
    QVERIFY(win.microscopeView()->height() >= 240);

    // Grid toggle sync
    win.setGridEnabled(true);
    QVERIFY(win.microscopeView()->gridEnabled());
    win.setGridEnabled(false);
    QVERIFY(!win.microscopeView()->gridEnabled());

    // A failed switch must drop both the visible frame and the worker's copy.
    win.frameProcessor()->submitFrame(makeTexturedMicroscopyImage(128, 96, 0, 0));
    QTRY_VERIFY(!win.microscopeView()->currentFrame().isNull());
    win.openCameraStream(QStringLiteral("/dev/null"), V4L2_PIX_FMT_MJPEG, 640, 480, 15.0);
    QVERIFY(!win.camera()->isOpen());
    QVERIFY(win.microscopeView()->currentFrame().isNull());
    win.frameProcessor()->setAdjustments({20, 0, 0});
    QCoreApplication::processEvents();
    QVERIFY(win.microscopeView()->currentFrame().isNull());

    // FormatDialog population smoke check
    FormatDialog dlg;
    dlg.setCameras(win.hotplugMonitor()->cameras(), QString(), 0, 0, 0);
}

void TestCuteScope::testLiveV4L2Camera()
{
    if (!QFileInfo::exists(QStringLiteral("/dev/video0"))) {
        QSKIP("/dev/video0 not present; skipping live V4L2 camera test.");
    }

    const QList<CameraDeviceInfo> cameras = CameraEnumerator::enumerateCameras();
    QVERIFY(!cameras.isEmpty());

    bool hasVideo0 = false;
    bool hasVideo1 = false;
    CameraDeviceInfo cam0;
    for (const auto &c : cameras) {
        if (c.devicePath == QStringLiteral("/dev/video0")) {
            hasVideo0 = true;
            cam0 = c;
        }
        if (c.devicePath == QStringLiteral("/dev/video1")) {
            hasVideo1 = true;
        }
    }
    QVERIFY(hasVideo0);
    // /dev/video1 on 0c45:6366 is metadata-only and must be excluded
    if (cam0.vendorId == QStringLiteral("0c45") && cam0.productId == QStringLiteral("6366")) {
        QVERIFY(!hasVideo1);
        QVERIFY(cam0.formats.size() >= 2);
    }

    V4L2Camera camera;
    LiveCameraGuard guard(camera);
    QVERIFY(guard.ready());

    // Test MJPG capture at 640x480
    QSignalSpy frameSpy(&camera, &V4L2Camera::frameCaptured);
    QString err;
    QVERIFY2(camera.open(QStringLiteral("/dev/video0"), V4L2_PIX_FMT_MJPEG, 640, 480, 15.0, &err),
             qPrintable(err));
    QCOMPARE(camera.currentFourcc(), V4L2_PIX_FMT_MJPEG);
    QTRY_VERIFY_WITH_TIMEOUT(frameSpy.count() >= 1, 5000);
    // Some devices deliver black warm-up frames after a format switch.
    QTRY_VERIFY_WITH_TIMEOUT(imageHasNonZeroContent(frameSpy.last().at(0).value<QImage>()), 5000);
    const QImage mjpgFrame = frameSpy.last().at(0).value<QImage>();
    QCOMPARE(mjpgFrame.size(), QSize(640, 480));
    QCOMPARE(mjpgFrame.format(), QImage::Format_RGB888);

    // Test hardware auto-parameter locking and unlocking
    const QList<CameraControlInfo> initialCtrls = camera.enumerateControls();
    QVERIFY(!initialCtrls.isEmpty());
    QVERIFY(camera.lockAllAutoControls(true));
    QVERIFY(camera.areAutoControlsLocked());

    const QList<CameraControlInfo> lockedCtrls = camera.enumerateControls();
    for (const auto &ctrl : lockedCtrls) {
        if (ctrl.id == V4L2_CID_AUTO_WHITE_BALANCE) {
            QCOMPARE(ctrl.currentValue, int64_t(0));
        } else if (ctrl.id == V4L2_CID_EXPOSURE_AUTO) {
            QCOMPARE(ctrl.currentValue, int64_t(V4L2_EXPOSURE_MANUAL));
        } else if (ctrl.id == V4L2_CID_WHITE_BALANCE_TEMPERATURE ||
                   ctrl.id == V4L2_CID_EXPOSURE_ABSOLUTE) {
            QVERIFY(!ctrl.isInactive());
        }
    }

    QVERIFY(camera.lockAllAutoControls(false));
    const auto restoredCtrls = camera.enumerateControls();
    for (const auto &initial : initialCtrls) {
        if (initial.isAutoControl && !initial.isReadOnly()) {
            const auto restored = std::find_if(restoredCtrls.cbegin(), restoredCtrls.cend(),
                                               [&](const auto &c) { return c.id == initial.id; });
            QVERIFY(restored != restoredCtrls.cend());
            QCOMPARE(restored->currentValue, initial.currentValue);
        }
    }

    // Switch to YUYV capture at 640x480
    frameSpy.clear();
    QVERIFY2(camera.open(QStringLiteral("/dev/video0"), V4L2_PIX_FMT_YUYV, 640, 480, 15.0, &err),
             qPrintable(err));
    QCOMPARE(camera.currentFourcc(), V4L2_PIX_FMT_YUYV);
    QTRY_VERIFY_WITH_TIMEOUT(frameSpy.count() >= 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(imageHasNonZeroContent(frameSpy.last().at(0).value<QImage>()), 5000);
    const QImage yuyvFrame = frameSpy.last().at(0).value<QImage>();
    QCOMPARE(yuyvFrame.size(), QSize(640, 480));
    QCOMPARE(yuyvFrame.format(), QImage::Format_RGB888);
}

void TestCuteScope::testManualControlAdjustWhileAutoLocked()
{
    if (!QFileInfo::exists(QStringLiteral("/dev/video0"))) {
        QSKIP("/dev/video0 not present; skipping live auto-lock control adjustment test.");
    }

    MainWindow win(nullptr, false);
    LiveCameraGuard guard(*win.camera());
    QVERIFY(guard.ready());

    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    win.openCameraStream(QStringLiteral("/dev/video0"), V4L2_PIX_FMT_MJPEG, 640, 480, 15.0);
    QVERIFY(win.camera()->isOpen());

    const bool initiallyLocked = win.camera()->areAutoControlsLocked();
    win.lockAutoCameraParameters(true);
    QCoreApplication::processEvents();
    QVERIFY(win.camera()->areAutoControlsLocked());

    // Find all hardware sliders/spinboxes inside the Camera Controls tab (excluding View/Adjust sliders)
    auto *tabs = win.findChild<QTabWidget *>();
    QVERIFY(tabs != nullptr);
    QWidget *hwTab = tabs->widget(2);
    QVERIFY(hwTab != nullptr);

    const auto sliders = hwTab->findChildren<QSlider *>();
    const auto spins = hwTab->findChildren<QSpinBox *>();
    QVERIFY(!sliders.isEmpty());
    QVERIFY(!spins.isEmpty());

    QList<QPointer<QSlider>> sliderPtrs;
    for (QSlider *s : sliders) {
        sliderPtrs.append(s);
    }
    QList<QPointer<QSpinBox>> spinPtrs;
    for (QSpinBox *sp : spins) {
        spinPtrs.append(sp);
    }

    int adjustedCount = 0;
    for (int i = 0; i < sliderPtrs.size(); ++i) {
        QPointer<QSlider> s = sliderPtrs[i];
        if (!s || !s->isEnabled()) {
            continue;
        }
        const int orig = s->value();
        const int step = std::max(1, s->singleStep());
        const int target = (orig + step <= s->maximum()) ? (orig + step) : (orig - step);
        if (target != orig) {
            s->setValue(target);
            QCoreApplication::processEvents();
            QVERIFY2(!s.isNull(), "Hardware QSlider was deleted while adjusting value!");
            s->setValue(orig);
            QCoreApplication::processEvents();
            QVERIFY2(!s.isNull(), "Hardware QSlider was deleted when restoring value!");
            ++adjustedCount;
        }
    }
    QVERIFY(adjustedCount >= 1);

    for (const QPointer<QSpinBox> &sp : spinPtrs) {
        QVERIFY(!sp.isNull());
    }
    QVERIFY(win.camera()->areAutoControlsLocked());

    // Unlocking auto parameters must also update widgets in-place without deleting them
    win.lockAutoCameraParameters(false);
    QCoreApplication::processEvents();
    QCOMPARE(win.camera()->areAutoControlsLocked(), initiallyLocked);
    for (const QPointer<QSlider> &s : sliderPtrs) {
        QVERIFY(!s.isNull());
    }
}

void TestCuteScope::testFeatureStabilization()
{
    const int w = 320;
    const int h = 240;
    const QPointF anchor(w * 0.5, h * 0.5);

    const QImage base = makeTexturedMicroscopyImage(w, h, 0, 0, 0);
    const QImage shifted1 = makeTexturedMicroscopyImage(w, h, 15, -9, 15);
    const QImage shifted2 = makeTexturedMicroscopyImage(w, h, -12, 14, -10);

    FeatureStabilizer stab;

    // Flat uniform frame must be rejected
    QImage flat(w, h, QImage::Format_RGB888);
    flat.fill(QColor(100, 100, 100));
    QString flatErr;
    QVERIFY(!stab.lockPoint(flat, anchor, &flatErr));
    QVERIFY(!flatErr.isEmpty());

    QString lockErr;
    QVERIFY2(stab.lockPoint(base, anchor, &lockErr), qPrintable(lockErr));
    QVERIFY(stab.isActive());

    const StabilizationState s1 = stab.track(shifted1);
    QVERIFY(s1.active && !s1.trackingLost);
    QVERIFY(s1.confidence > 0.9);
    QVERIFY(QLineF(s1.rawShift, QPointF(15.0, -9.0)).length() < 0.5);

    const StabilizationState s2 = stab.track(shifted2);
    QVERIFY(s2.active && !s2.trackingLost);
    QVERIFY(s2.confidence > 0.9);
    QVERIFY(QLineF(s2.rawShift, QPointF(-12.0, 14.0)).length() < 0.5);

    const StabilizationState s0 = stab.track(base);
    QVERIFY(s0.active && !s0.trackingLost);
    QVERIFY(QLineF(s0.rawShift, QPointF(0.0, 0.0)).length() < 0.25);

    // MicroscopeView integration with digital zoom, rotation, and horizontal flip
    MicroscopeView view;
    view.resize(640, 480);
    view.setFrame(base);
    view.setRotationDegrees(33.0);
    view.setFlipHorizontal(true);

    // At 1.0x zoom, effectivePanOffset must remain centered (0, 0) even with active stabilization state
    view.setFrameAndStabilization(shifted1, s1);
    QVERIFY(QLineF(view.effectivePanOffset(), QPointF(0.0, 0.0)).length() < 1e-6);

    // At 3.0x zoom, locked feature remains at the exact same viewport coordinate across shifts
    view.clearStabilizationOverlay(false);
    view.setFrame(base);
    view.setZoomCentered(3.0);
    const QPointF vpAnchor = view.imageToViewport(anchor);

    view.setFrameAndStabilization(shifted1, s1);
    const QPointF vpTracked = view.imageToViewport(s1.trackedPoint);
    QVERIFY2(QLineF(vpAnchor, vpTracked).length() < 0.5,
             qPrintable(QStringLiteral("Viewport drift = %1 px").arg(QLineF(vpAnchor, vpTracked).length())));
}

void TestCuteScope::testMultiPointRigidStabilization()
{
    const int w = 400;
    const int h = 300;
    const QList<QPointF> anchors = {
        QPointF(150.0, 110.0),
        QPointF(250.0, 115.0),
        QPointF(245.0, 195.0),
        QPointF(155.0, 190.0)
    };

    const QImage base = makeMultiFeatureMicroscopyImage(w, h, 0.0, 0.0, 0.0);
    const QImage rigidShifted = makeMultiFeatureMicroscopyImage(w, h, 14.0, -11.0, 8.5);
    const QImage occludedShifted = makeMultiFeatureMicroscopyImage(w, h, 14.0, -11.0, 8.5, 2);

    FeatureStabilizer stab;
    QString err;
    for (const QPointF &pt : anchors) {
        QVERIFY2(stab.addPoint(base, pt, &err), qPrintable(err));
    }
    QCOMPARE(stab.pointCount(), 4);

    // Reject duplicate click too close to an existing feature
    QString dupErr;
    QVERIFY(!stab.addPoint(base, anchors[0] + QPointF(3.0, -2.0), &dupErr));
    QVERIFY(!dupErr.isEmpty());

    // Track rigid translation + rotation (+14, -11, +8.5 deg)
    const StabilizationState sRigid = stab.track(rigidShifted);
    QVERIFY(sRigid.active && !sRigid.trackingLost);
    QCOMPARE(sRigid.inlierCount, 4);
    QCOMPARE(sRigid.points.size(), 4);
    QVERIFY2(qAbs(sRigid.rawRotationDeg - 8.5) < 0.4,
             qPrintable(QStringLiteral("rawRotationDeg=%1").arg(sRigid.rawRotationDeg)));
    QVERIFY2(sRigid.residualRmsPx < 0.5,
             qPrintable(QStringLiteral("residualRmsPx=%1").arg(sRigid.residualRmsPx)));

    // Verify MicroscopeView applies strict rigid SE(2) transform (no stretch, no shear, no zoom breathing)
    MicroscopeView view;
    view.resize(800, 600);
    view.setFrame(base);
    view.setZoomCentered(3.0);
    view.setRotationDegrees(27.0);
    view.setFlipHorizontal(true);

    QList<QPointF> vpAnchors;
    for (const QPointF &pt : anchors) {
        vpAnchors.append(view.imageToViewport(pt));
    }
    const double expectedScale = view.totalScale();

    view.setFrameAndStabilization(rigidShifted, sRigid);

    // Check orthogonality & isotropic scale of imageTransform() basis vectors
    const QPointF vp0 = view.imageToViewport(QPointF(0.0, 0.0));
    const QPointF vx = view.imageToViewport(QPointF(100.0, 0.0)) - vp0;
    const QPointF vy = view.imageToViewport(QPointF(0.0, 100.0)) - vp0;
    const double lenX = std::hypot(vx.x(), vx.y());
    const double lenY = std::hypot(vy.x(), vy.y());
    const double dotXY = vx.x() * vy.x() + vx.y() * vy.y();
    QVERIFY(qAbs(lenX - lenY) < 1e-4);
    QVERIFY(qAbs(dotXY) < 1e-4);
    QVERIFY(qAbs(lenX - 100.0 * expectedScale) < 1e-4);

    // Every feature point must stay locked on screen AND preserve all 6 pairwise distances
    for (int i = 0; i < 4; ++i) {
        const QPointF vpTracked = view.imageToViewport(sRigid.points[i].trackedPoint);
        const double errPx = QLineF(vpAnchors[i], vpTracked).length();
        QVERIFY2(errPx < 0.75,
                 qPrintable(QStringLiteral("Feature %1 viewport drift = %2 px").arg(i).arg(errPx)));
    }
    for (int i = 0; i < 4; ++i) {
        for (int j = i + 1; j < 4; ++j) {
            const double dAnchor = QLineF(vpAnchors[i], vpAnchors[j]).length();
            const double dTracked = QLineF(view.imageToViewport(sRigid.points[i].trackedPoint),
                                          view.imageToViewport(sRigid.points[j].trackedPoint)).length();
            QVERIFY(qAbs(dAnchor - dTracked) < 0.75);
        }
    }

    // Track occluded frame: feature #3 (index 2) is occluded, remaining 3 preserve rigid geometry
    const StabilizationState sOcc = stab.track(occludedShifted);
    QVERIFY(sOcc.active && !sOcc.trackingLost);
    QCOMPARE(sOcc.inlierCount, 3);
    QVERIFY(!sOcc.points[2].geometricInlier || sOcc.points[2].trackingLost);
    QVERIFY(qAbs(sOcc.rawRotationDeg - 8.5) < 0.5);

    view.setFrameAndStabilization(occludedShifted, sOcc);
    for (int i : {0, 1, 3}) {
        const QPointF vpTracked = view.imageToViewport(sOcc.points[i].trackedPoint);
        QVERIFY(QLineF(vpAnchors[i], vpTracked).length() < 0.85);
    }

    QImage lost(w, h, QImage::Format_RGB888);
    lost.fill(Qt::black);
    QVERIFY(stab.track(lost).trackingLost);
    stab.setRotationStabilizationEnabled(false);
    QCOMPARE(stab.state().rawRotationDeg, 0.0);
    QCOMPARE(stab.state().imageCenterShift, stab.state().rawShift);

    // Adding a point mid-drift must preserve anchor consistency without jumping
    FeatureStabilizer midStab;
    const QImage transOnly = makeMultiFeatureMicroscopyImage(w, h, 10.0, -8.0, 0.0);
    QVERIFY(midStab.addPoint(base, anchors[0]));
    const StabilizationState sMid1 = midStab.track(transOnly);
    QVERIFY(QLineF(sMid1.rawShift, QPointF(10.0, -8.0)).length() < 0.5);

    QVERIFY(midStab.addPoint(transOnly, anchors[1] + QPointF(10.0, -8.0)));
    QCOMPARE(midStab.pointCount(), 2);
    const StabilizationState sMid2 = midStab.state();
    QVERIFY(QLineF(sMid2.points[1].anchorPoint, anchors[1]).length() < 0.6);
    QVERIFY(QLineF(sMid2.imageCenterShift, sMid1.imageCenterShift).length() < 0.6);

    QVERIFY(midStab.removeLastPoint());
    QCOMPARE(midStab.pointCount(), 1);
}

void TestCuteScope::testDarkFrameCorrection()
{
    const int w = 64;
    const int h = 48;
    const size_t total = static_cast<size_t>(w) * h * 3;

    // True fixed-pattern dark bias + hot pixels
    std::vector<float> trueDark(total, 0.0f);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const size_t baseIdx = static_cast<size_t>(y * w + x) * 3;
            const float bg = 8.0f + 12.0f * (static_cast<float>(x) / w) + 6.0f * (static_cast<float>(y) / h);
            trueDark[baseIdx + 0] = bg;
            trueDark[baseIdx + 1] = bg + 2.0f;
            trueDark[baseIdx + 2] = bg + 1.0f;
        }
    }
    const size_t hotIdx = static_cast<size_t>(20 * w + 30) * 3;
    trueDark[hotIdx + 0] = 120.0f;
    trueDark[hotIdx + 1] = 110.0f;
    trueDark[hotIdx + 2] = 95.0f;

    ExposureGainSettings fixedSettings;
    fixedSettings.exposureFixed = true;
    fixedSettings.gainIsoFixed = true;
    fixedSettings.hasExposureControl = true;
    fixedSettings.exposureValue = 200;

    const int nFrames = 25;
    DarkFrameCorrector corrector;
    corrector.beginCapture(nFrames, fixedSettings);
    QVERIFY(corrector.isCapturing());

    double singleFrameSqErr = 0.0;
    for (int f = 0; f < nFrames; ++f) {
        QImage darkFrame(w, h, QImage::Format_RGB888);
        for (int y = 0; y < h; ++y) {
            uint8_t *row = darkFrame.scanLine(y);
            for (int x = 0; x < w * 3; ++x) {
                const size_t idx = static_cast<size_t>(y * w * 3 + x);
                // Deterministic balanced zero-mean pseudo-random noise in [-14, +14]
                const uint32_t hash = static_cast<uint32_t>((f * 73856093u) ^ (idx * 19349663u) ^ 0x9e3779b9u);
                const int noise = static_cast<int>(hash % 29u) - 14;
                const int val = std::clamp(qRound(trueDark[idx]) + noise, 0, 255);
                row[x] = static_cast<uint8_t>(val);
                if (f == 0) {
                    const double diff = static_cast<double>(val) - static_cast<double>(trueDark[idx]);
                    singleFrameSqErr += diff * diff;
                }
            }
        }
        bool finished = false;
        QString err;
        QVERIFY(corrector.accumulateFrame(darkFrame, &finished, &err));
        QCOMPARE(finished, f == nFrames - 1);
    }

    QVERIFY(!corrector.isCapturing());
    QVERIFY(corrector.hasMasterDark());
    QVERIFY(corrector.isEnabled());
    const DarkFrameInfo info = corrector.info();
    QCOMPARE(info.frameCount, nFrames);
    QCOMPARE(info.size, QSize(w, h));
    QVERIFY(info.maxDarkLevel >= 110.0);

    double masterSqErr = 0.0;
    const auto &master = corrector.masterDarkData();
    QCOMPARE(master.size(), total);
    for (size_t i = 0; i < total; ++i) {
        const double diff = static_cast<double>(master[i]) - static_cast<double>(trueDark[i]);
        masterSqErr += diff * diff;
    }
    const double singleRms = std::sqrt(singleFrameSqErr / static_cast<double>(total));
    const double masterRms = std::sqrt(masterSqErr / static_cast<double>(total));
    QVERIFY2(masterRms * 3.0 < singleRms,
             qPrintable(QStringLiteral("masterRms=%1 singleRms=%2").arg(masterRms).arg(singleRms)));

    // Verify subtraction removes the hot pixel and dark gradient without underflow
    QImage sample(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        uint8_t *row = sample.scanLine(y);
        for (int x = 0; x < w * 3; ++x) {
            const size_t idx = static_cast<size_t>(y * w * 3 + x);
            const int val = std::clamp(50 + qRound(trueDark[idx]), 0, 255);
            row[x] = static_cast<uint8_t>(val);
        }
    }
    QVERIFY(corrector.apply(sample));
    const QColor hotCorrected = sample.pixelColor(30, 20);
    QVERIFY(qAbs(hotCorrected.red() - 50) <= 2);
    QVERIFY(qAbs(hotCorrected.green() - 50) <= 2);
    QVERIFY(qAbs(hotCorrected.blue() - 50) <= 2);
}

void TestCuteScope::testDarkCorrectionExposureGainEnforcement()
{
    if (!QFileInfo::exists(QStringLiteral("/dev/video0"))) {
        QSKIP("/dev/video0 not present; skipping live dark correction enforcement test.");
    }

    MainWindow win(nullptr, false);
    LiveCameraGuard guard(*win.camera());
    QVERIFY(guard.ready());

    win.show();
    QVERIFY(QTest::qWaitForWindowExposed(&win));

    win.openCameraStream(QStringLiteral("/dev/video0"), V4L2_PIX_FMT_MJPEG, 640, 480, 15.0);
    QVERIFY(win.camera()->isOpen());

    // Wait for first frame so view has content
    QTRY_VERIFY_WITH_TIMEOUT(!win.microscopeView()->currentFrame().isNull(), 5000);

    // Stabilization pick must fail at 1.0x zoom and succeed once zoomed > 1.0x
    QVERIFY(!win.startStabilizationPick());
    win.microscopeView()->setZoomCentered(2.5);
    QVERIFY(win.startStabilizationPick());
    win.unlockStabilization();
    win.microscopeView()->setZoomCentered(1.0);

    // Ensure auto-exposure is ON -> dark capture must be refused
    win.camera()->setControl(V4L2_CID_EXPOSURE_AUTO, V4L2_EXPOSURE_APERTURE_PRIORITY);
    QCoreApplication::processEvents();
    QVERIFY(!win.camera()->exposureGainSettings().isFixed());
    QVERIFY(!win.startDarkFrameCapture(6));

    // Lock exposure & gain -> dark capture must now succeed
    QVERIFY(win.lockExposureAndGain());
    QCoreApplication::processEvents();
    QVERIFY(win.camera()->exposureGainSettings().isFixed());
    QVERIFY(win.startDarkFrameCapture(6));
    QTRY_VERIFY_WITH_TIMEOUT(win.darkFrameInfo().valid, 5000);
    QCOMPARE(win.darkFrameInfo().frameCount, 6);
    QCOMPARE(win.darkFrameInfo().size, QSize(640, 480));

    // Changing exposure after dark capture must automatically disable dark correction
    const int64_t prevExp = win.camera()->exposureGainSettings().exposureValue;
    const int32_t newExp = (prevExp != 250) ? 250 : 120;
    QVERIFY(win.camera()->setControl(V4L2_CID_EXPOSURE_ABSOLUTE, newExp));
    QCoreApplication::processEvents();

    QList<QCheckBox *> checks = win.findChildren<QCheckBox *>();
    QCheckBox *darkCheck = nullptr;
    for (QCheckBox *cb : checks) {
        if (cb->text() == QStringLiteral("Enable Dark Correction")) {
            darkCheck = cb;
            break;
        }
    }
    QVERIFY(darkCheck != nullptr);
    QVERIFY(!darkCheck->isEnabled());
    QVERIFY(!darkCheck->isChecked());
}

QTEST_MAIN(TestCuteScope)
#include "test_cutescope.moc"
