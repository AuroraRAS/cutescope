#include "microscopeview.h"

#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QWheelEvent>
#include <QtMath>
#include <algorithm>
#include <cmath>

namespace {
constexpr double kMinZoom = 1.0;
constexpr double kMaxZoom = 20.0;
constexpr double kZoomStepFactor = 1.15;
} // namespace

MicroscopeView::MicroscopeView(QWidget *parent)
    : QWidget(parent)
    , m_placeholderText(QStringLiteral("No camera active.\nSelect a camera from File -> Open or the Controls panel."))
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setMinimumSize(320, 240);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    m_panTimer.setInterval(16);
    connect(&m_panTimer, &QTimer::timeout, this, &MicroscopeView::onPanTick);
}

void MicroscopeView::setFrame(const QImage &frame)
{
    setFrameAndStabilization(frame, frame.isNull() ? StabilizationState{} : m_stabilizationState);
}

void MicroscopeView::setFrameAndStabilization(const QImage &frame, const StabilizationState &state)
{
    const bool sizeChanged = (m_frame.size() != frame.size());
    m_frame = frame;
    m_stabilizationState = state;
    cancelInvalidPick();
    if (sizeChanged) {
        clampPan();
    }
    update();
}

void MicroscopeView::setStabilizationPickMode(bool enabled)
{
    if (enabled && (m_zoom <= 1.0 || m_frame.isNull())) {
        enabled = false;
    }
    if (m_pickStabilizationMode == enabled) {
        return;
    }
    m_pickStabilizationMode = enabled;
    if (enabled) {
        m_dragging = false;
        setCursor(Qt::CrossCursor);
        setFocus(Qt::OtherFocusReason);
    } else {
        unsetCursor();
    }
    update();
}

void MicroscopeView::setShowStabilizationMarker(bool show)
{
    if (m_showStabilizationMarker == show) {
        return;
    }
    m_showStabilizationMarker = show;
    if (m_stabilizationState.active) {
        update();
    }
}

void MicroscopeView::clearStabilizationOverlay(bool foldPan)
{
    if (foldPan && m_stabilizationState.active && m_zoom > 1.0) {
        m_pan = effectivePanOffset();
        clampPan();
    }
    m_stabilizationState = StabilizationState{};
    update();
}

void MicroscopeView::setPlaceholderText(const QString &text)
{
    m_placeholderText = text;
    if (m_frame.isNull()) {
        update();
    }
}

QSizeF MicroscopeView::rotatedBoundingSize() const
{
    if (m_frame.isNull()) {
        return QSizeF(0.0, 0.0);
    }
    const double w = static_cast<double>(m_frame.width());
    const double h = static_cast<double>(m_frame.height());
    const double rad = qDegreesToRadians(m_rotationDeg);
    const double c = std::abs(std::cos(rad));
    const double s = std::abs(std::sin(rad));
    return QSizeF(w * c + h * s, w * s + h * c);
}

double MicroscopeView::fitScale() const
{
    if (m_frame.isNull() || width() <= 0 || height() <= 0) {
        return 1.0;
    }
    const QSizeF rotSize = rotatedBoundingSize();
    if (rotSize.width() <= 0.0 || rotSize.height() <= 0.0) {
        return 1.0;
    }
    return std::min(static_cast<double>(width()) / rotSize.width(),
                    static_cast<double>(height()) / rotSize.height());
}

double MicroscopeView::totalScale() const
{
    return fitScale() * m_zoom;
}

QTransform MicroscopeView::rotFlipTransform() const
{
    QTransform t;
    t.scale(m_flipH ? -1.0 : 1.0, m_flipV ? -1.0 : 1.0);
    t.rotate(m_rotationDeg);
    return t;
}

QPointF MicroscopeView::clampPanValue(const QPointF &pan) const
{
    if (m_frame.isNull() || width() <= 0 || height() <= 0) {
        return QPointF(0.0, 0.0);
    }
    const QSizeF rotSize = rotatedBoundingSize();
    const double s = totalScale();
    if (s <= 0.0) {
        return QPointF(0.0, 0.0);
    }
    const double maxX = std::max(0.0, rotSize.width() * 0.5 - static_cast<double>(width()) / (2.0 * s));
    const double maxY = std::max(0.0, rotSize.height() * 0.5 - static_cast<double>(height()) / (2.0 * s));

    return QPointF(std::clamp(pan.x(), -maxX, maxX),
                   std::clamp(pan.y(), -maxY, maxY));
}

QPointF MicroscopeView::effectivePanOffset() const
{
    QPointF eff = m_pan;
    if (m_stabilizationState.active && m_zoom > 1.0) {
        const QPointF shift = (!m_stabilizationState.points.isEmpty() ||
                               m_stabilizationState.imageCenterShift != QPointF(0.0, 0.0) ||
                               m_stabilizationState.rawRotationDeg != 0.0)
                                  ? m_stabilizationState.imageCenterShift
                                  : m_stabilizationState.rawShift;
        eff += rotFlipTransform().map(shift);
    }
    return clampPanValue(eff);
}

QTransform MicroscopeView::imageTransform() const
{
    QTransform t;
    if (m_frame.isNull()) {
        return t;
    }

    const double s = totalScale();
    const QPointF effPan = effectivePanOffset();
    const double stabRotDeg = (m_stabilizationState.active && m_zoom > 1.0)
                                  ? m_stabilizationState.rawRotationDeg
                                  : 0.0;
    t.translate(static_cast<double>(width()) * 0.5, static_cast<double>(height()) * 0.5);
    t.scale(s, s);
    t.translate(-effPan.x(), -effPan.y());
    t.scale(m_flipH ? -1.0 : 1.0, m_flipV ? -1.0 : 1.0);
    t.rotate(m_rotationDeg - stabRotDeg);
    t.translate(-static_cast<double>(m_frame.width()) * 0.5,
                -static_cast<double>(m_frame.height()) * 0.5);
    return t;
}

QPointF MicroscopeView::imageToViewport(const QPointF &imgPoint) const
{
    return imageTransform().map(imgPoint);
}

QPointF MicroscopeView::viewportToImage(const QPointF &viewPoint) const
{
    bool ok = false;
    const QTransform inv = imageTransform().inverted(&ok);
    return ok ? inv.map(viewPoint) : QPointF();
}

void MicroscopeView::clampPan()
{
    m_pan = clampPanValue(m_pan);
}

void MicroscopeView::cancelInvalidPick()
{
    if (m_pickStabilizationMode && (m_zoom <= 1.0 || m_frame.isNull())) {
        setStabilizationPickMode(false);
        emit stabilizationPickCancelled();
    }
}

void MicroscopeView::setZoomCentered(double zoom)
{
    const double clamped = std::clamp(zoom, kMinZoom, kMaxZoom);
    const QPointF prevPan = m_pan;
    const bool zoomDiff = !qFuzzyCompare(m_zoom, clamped);
    m_zoom = clamped;
    clampPan();
    cancelInvalidPick();
    update();
    if (zoomDiff) {
        emit zoomChanged(m_zoom);
    }
    if (prevPan != m_pan) {
        emit panChanged(m_pan);
    }
}

void MicroscopeView::zoomAtPoint(double zoom, const QPointF &viewPos)
{
    const double oldZoom = m_zoom;
    const double newZoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    if (qFuzzyCompare(oldZoom, newZoom)) {
        return;
    }

    const double fit = fitScale();
    const QPointF viewCenter(static_cast<double>(width()) * 0.5,
                             static_cast<double>(height()) * 0.5);

    if (fit > 0.0) {
        const double invDelta = (1.0 / (fit * oldZoom)) - (1.0 / (fit * newZoom));
        m_pan += (viewPos - viewCenter) * invDelta;
    }

    m_zoom = newZoom;
    clampPan();
    cancelInvalidPick();
    update();
    emit zoomChanged(m_zoom);
    emit panChanged(m_pan);
}

void MicroscopeView::panByScreenDelta(const QPointF &screenDelta)
{
    const double s = totalScale();
    if (s <= 0.0 || m_frame.isNull()) {
        return;
    }
    const QPointF prevPan = m_pan;
    m_pan += screenDelta / s;
    clampPan();
    if (m_pan != prevPan) {
        update();
        emit panChanged(m_pan);
    }
}

void MicroscopeView::setRotationDegrees(double degrees)
{
    double norm = std::fmod(degrees, 360.0);
    if (norm < 0.0) {
        norm += 360.0;
    }
    if (qFuzzyCompare(m_rotationDeg + 1.0, norm + 1.0)) {
        return;
    }
    m_rotationDeg = norm;
    clampPan();
    update();
    emit rotationChanged(m_rotationDeg);
}

void MicroscopeView::setFlipHorizontal(bool flip)
{
    if (m_flipH == flip) {
        return;
    }
    m_flipH = flip;
    update();
    emit flipChanged(m_flipH, m_flipV);
}

void MicroscopeView::setFlipVertical(bool flip)
{
    if (m_flipV == flip) {
        return;
    }
    m_flipV = flip;
    update();
    emit flipChanged(m_flipH, m_flipV);
}

void MicroscopeView::setGridEnabled(bool enabled)
{
    if (m_gridEnabled == enabled) {
        return;
    }
    m_gridEnabled = enabled;
    update();
    emit gridChanged(m_gridEnabled);
}

void MicroscopeView::setGridMode(GridMode mode)
{
    if (m_gridMode == mode) {
        return;
    }
    m_gridMode = mode;
    if (m_gridEnabled) {
        update();
    }
}

void MicroscopeView::setGridSpacing(int pixels)
{
    const int clamped = std::clamp(pixels, 8, 512);
    if (m_gridSpacing == clamped) {
        return;
    }
    m_gridSpacing = clamped;
    if (m_gridEnabled) {
        update();
    }
}

void MicroscopeView::setGridCrosshair(bool enabled)
{
    if (m_gridCrosshair == enabled) {
        return;
    }
    m_gridCrosshair = enabled;
    if (m_gridEnabled) {
        update();
    }
}

void MicroscopeView::resetView()
{
    const bool zChanged = !qFuzzyCompare(m_zoom, 1.0);
    const bool rChanged = !qFuzzyCompare(m_rotationDeg + 1.0, 1.0);
    const bool fChanged = (m_flipH || m_flipV);
    const bool pChanged = (m_pan != QPointF(0.0, 0.0));

    m_zoom = 1.0;
    m_pan = QPointF(0.0, 0.0);
    m_rotationDeg = 0.0;
    m_flipH = false;
    m_flipV = false;
    stopKeyboardPan();
    cancelInvalidPick();

    update();

    if (zChanged) {
        emit zoomChanged(m_zoom);
    }
    if (pChanged) {
        emit panChanged(m_pan);
    }
    if (rChanged) {
        emit rotationChanged(m_rotationDeg);
    }
    if (fChanged) {
        emit flipChanged(m_flipH, m_flipV);
    }
}

bool MicroscopeView::handleNavigationKeyPress(int key, bool isAutoRepeat)
{
    switch (key) {
    case Qt::Key_Up:
        setZoomCentered(m_zoom * kZoomStepFactor);
        return true;
    case Qt::Key_Down:
        setZoomCentered(m_zoom / kZoomStepFactor);
        return true;
    case Qt::Key_W:
    case Qt::Key_A:
    case Qt::Key_S:
    case Qt::Key_D:
        if (!isAutoRepeat) {
            m_heldPanKeys.insert(key);
            applyPanDirectionStep(18.0);
            if (!m_panTimer.isActive()) {
                m_panTimer.start();
            }
        } else if (!m_panTimer.isActive()) {
            applyPanDirectionStep(18.0);
        }
        return true;
    default:
        return false;
    }
}

bool MicroscopeView::handleNavigationKeyRelease(int key, bool isAutoRepeat)
{
    if (isAutoRepeat) {
        return false;
    }
    switch (key) {
    case Qt::Key_W:
    case Qt::Key_A:
    case Qt::Key_S:
    case Qt::Key_D:
        if (!m_heldPanKeys.remove(key)) {
            return false;
        }
        if (m_heldPanKeys.isEmpty()) {
            m_panTimer.stop();
        }
        return true;
    default:
        return false;
    }
}

void MicroscopeView::applyPanDirectionStep(double screenStep)
{
    double dx = 0.0;
    double dy = 0.0;
    if (m_heldPanKeys.contains(Qt::Key_A)) {
        dx -= 1.0;
    }
    if (m_heldPanKeys.contains(Qt::Key_D)) {
        dx += 1.0;
    }
    if (m_heldPanKeys.contains(Qt::Key_W)) {
        dy -= 1.0;
    }
    if (m_heldPanKeys.contains(Qt::Key_S)) {
        dy += 1.0;
    }
    if (dx == 0.0 && dy == 0.0) {
        return;
    }
    const double len = std::hypot(dx, dy);
    panByScreenDelta(QPointF((dx / len) * screenStep, (dy / len) * screenStep));
}

void MicroscopeView::onPanTick()
{
    if (m_heldPanKeys.isEmpty()) {
        m_panTimer.stop();
        return;
    }
    const double baseDim = std::max(240, std::min(width(), height()));
    const double stepPx = std::max(6.0, baseDim * 0.014);
    applyPanDirectionStep(stepPx);
}

void MicroscopeView::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event);

    QPainter painter(this);
    painter.fillRect(rect(), QColor(20, 22, 25));

    if (m_frame.isNull()) {
        painter.setPen(QColor(175, 182, 192));
        QFont f = painter.font();
        f.setPointSize(11);
        painter.setFont(f);
        painter.drawText(rect().adjusted(24, 24, -24, -24),
                         Qt::AlignCenter | Qt::TextWordWrap,
                         m_placeholderText);
        return;
    }

    const double s = totalScale();
    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform, s < 3.5);
    painter.setTransform(imageTransform(), true);
    painter.drawImage(QPointF(0.0, 0.0), m_frame);
    painter.restore();

    if (m_gridEnabled) {
        const int spacing = std::max(8, m_gridSpacing);
        QPen gridPen(QColor(80, 220, 255, 115), 1.0);
        gridPen.setCosmetic(true);

        QPen axisPen(QColor(255, 220, 90, 175), 1.2);
        axisPen.setCosmetic(true);

        if (m_gridMode == GridMode::ScreenReticle) {
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing, false);
            painter.setPen(gridPen);

            const int cx = width() / 2;
            const int cy = height() / 2;

            for (int x = cx % spacing; x < width(); x += spacing) {
                painter.drawLine(x, 0, x, height());
            }
            for (int y = cy % spacing; y < height(); y += spacing) {
                painter.drawLine(0, y, width(), y);
            }

            if (m_gridCrosshair) {
                painter.setPen(axisPen);
                painter.drawLine(cx, 0, cx, height());
                painter.drawLine(0, cy, width(), cy);

                const int tickStep = std::max(8, spacing / 4);
                const int tickHalf = 4;
                for (int dx = tickStep; cx + dx < width() || cx - dx >= 0; dx += tickStep) {
                    if (cx + dx < width()) {
                        painter.drawLine(cx + dx, cy - tickHalf, cx + dx, cy + tickHalf);
                    }
                    if (cx - dx >= 0) {
                        painter.drawLine(cx - dx, cy - tickHalf, cx - dx, cy + tickHalf);
                    }
                }
                for (int dy = tickStep; cy + dy < height() || cy - dy >= 0; dy += tickStep) {
                    if (cy + dy < height()) {
                        painter.drawLine(cx - tickHalf, cy + dy, cx + tickHalf, cy + dy);
                    }
                    if (cy - dy >= 0) {
                        painter.drawLine(cx - tickHalf, cy - dy, cx + tickHalf, cy - dy);
                    }
                }
            }
            painter.restore();
        } else {
            painter.save();
            painter.setTransform(imageTransform(), true);
            painter.setPen(gridPen);

            const int w = m_frame.width();
            const int h = m_frame.height();
            for (int x = 0; x <= w; x += spacing) {
                painter.drawLine(QPointF(x, 0.0), QPointF(x, static_cast<double>(h)));
            }
            for (int y = 0; y <= h; y += spacing) {
                painter.drawLine(QPointF(0.0, y), QPointF(static_cast<double>(w), y));
            }

            if (m_gridCrosshair) {
                painter.setPen(axisPen);
                const double cx = static_cast<double>(w) * 0.5;
                const double cy = static_cast<double>(h) * 0.5;
                painter.drawLine(QPointF(cx, 0.0), QPointF(cx, static_cast<double>(h)));
                painter.drawLine(QPointF(0.0, cy), QPointF(static_cast<double>(w), cy));
            }
            painter.restore();
        }
    }

    if (m_stabilizationState.active && m_showStabilizationMarker) {
        const QTransform xform = imageTransform();
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QList<TrackedFeaturePoint> pts = [&]() {
            if (!m_stabilizationState.points.isEmpty()) {
                return m_stabilizationState.points;
            }
            TrackedFeaturePoint single;
            single.id = 1;
            single.anchorPoint = m_stabilizationState.anchorPoint;
            single.trackedPoint = m_stabilizationState.trackedPoint;
            single.confidence = m_stabilizationState.confidence;
            single.trackingLost = m_stabilizationState.trackingLost;
            single.geometricInlier = true;
            single.patchRadius = m_stabilizationState.patchRadius;
            return QList<TrackedFeaturePoint>{single};
        }();

        // Draw constellation edges between active geometric inliers to visualize rigid geometry
        QList<QPointF> inlierVpPts;
        for (const auto &fp : pts) {
            if (fp.geometricInlier && !fp.trackingLost) {
                inlierVpPts.append(xform.map(fp.trackedPoint));
            }
        }
        if (inlierVpPts.size() >= 2) {
            QColor edgeColor = (m_zoom <= 1.0) ? QColor(240, 173, 78, 150) : QColor(76, 217, 100, 150);
            QPen edgePen(edgeColor, 1.2, Qt::DashLine);
            edgePen.setCosmetic(true);
            painter.setPen(edgePen);
            for (int i = 0; i < inlierVpPts.size(); ++i) {
                const QPointF &a = inlierVpPts[i];
                const QPointF &b = inlierVpPts[(i + 1) % inlierVpPts.size()];
                if (inlierVpPts.size() > 2 || i == 0) {
                    painter.drawLine(a, b);
                }
            }
        }

        for (const auto &fp : pts) {
            QColor markerColor(76, 217, 100); // green: rigid inlier
            if (fp.trackingLost) {
                markerColor = QColor(255, 95, 86); // red: lost
            } else if (!fp.geometricInlier || m_zoom <= 1.0) {
                markerColor = QColor(240, 173, 78); // amber: outlier or paused at 1.0x
            }

            const QPointF pt = fp.trackedPoint;
            const double r = static_cast<double>(fp.patchRadius);
            const QPolygonF box = xform.map(QRectF(pt.x() - r, pt.y() - r, 2.0 * r, 2.0 * r));
            const QPointF vpCenter = xform.map(pt);

            QPen boxPen(markerColor, 1.5);
            boxPen.setCosmetic(true);
            painter.setPen(boxPen);
            painter.setBrush(Qt::NoBrush);
            painter.drawPolygon(box);

            painter.drawLine(QPointF(vpCenter.x() - 6.0, vpCenter.y()),
                             QPointF(vpCenter.x() + 6.0, vpCenter.y()));
            painter.drawLine(QPointF(vpCenter.x(), vpCenter.y() - 6.0),
                             QPointF(vpCenter.x(), vpCenter.y() + 6.0));

            QRectF br = box.boundingRect();
            const QString tag = QStringLiteral("#%1").arg(fp.id);
            painter.drawText(QPointF(br.left(), std::max(14.0, br.top() - 4.0)), tag);
        }

        painter.restore();
    }

    if (m_pickStabilizationMode) {
        painter.save();
        const QRect bannerRect(12, 12, std::max(200, width() - 24), 28);
        painter.fillRect(bannerRect, QColor(15, 20, 28, 205));
        painter.setPen(QColor(120, 225, 255));
        painter.drawRect(bannerRect);
        painter.setPen(Qt::white);
        const int count = m_stabilizationState.points.size();
        const QString msg = count > 0
                                ? QStringLiteral("Click feature points to add (%1 locked) — Right-click or Esc when done").arg(count)
                                : QStringLiteral("Click feature points in the image to lock stabilization (Right-click / Esc to finish)");
        painter.drawText(bannerRect, Qt::AlignCenter, msg);
        painter.restore();
    }
}

void MicroscopeView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    clampPan();
    update();
}

void MicroscopeView::wheelEvent(QWheelEvent *event)
{
    const int deltaY = event->angleDelta().y();
    if (deltaY == 0) {
        event->ignore();
        return;
    }

    const double steps = static_cast<double>(deltaY) / 120.0;
    const double factor = std::pow(kZoomStepFactor, steps);
    zoomAtPoint(m_zoom * factor, event->position());
    event->accept();
}

void MicroscopeView::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        emit doubleClicked();
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void MicroscopeView::mousePressEvent(QMouseEvent *event)
{
    setFocus(Qt::MouseFocusReason);

    if (m_pickStabilizationMode) {
        if (event->button() == Qt::RightButton) {
            setStabilizationPickMode(false);
            emit stabilizationPickCancelled();
            event->accept();
            return;
        }
        if (event->button() == Qt::LeftButton && !m_frame.isNull()) {
            const QPointF imgPt = viewportToImage(event->position());
            if (imgPt.x() >= 0.0 && imgPt.x() < m_frame.width() &&
                imgPt.y() >= 0.0 && imgPt.y() < m_frame.height()) {
                emit stabilizationPointPicked(imgPt);
            }
            event->accept();
            return;
        }
    }

    if (event->button() == Qt::LeftButton &&
        (event->modifiers() & Qt::ShiftModifier) &&
        m_zoom > 1.0 && !m_frame.isNull()) {
        const QPointF imgPt = viewportToImage(event->position());
        if (imgPt.x() >= 0.0 && imgPt.x() < m_frame.width() &&
            imgPt.y() >= 0.0 && imgPt.y() < m_frame.height()) {
            emit stabilizationPointPicked(imgPt);
            event->accept();
            return;
        }
    }

    if (event->button() == Qt::LeftButton && m_zoom > 1.0 && !m_frame.isNull()) {
        m_dragging = true;
        m_lastMousePos = event->position();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void MicroscopeView::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragging) {
        const QPointF delta = m_lastMousePos - event->position();
        m_lastMousePos = event->position();
        panByScreenDelta(delta);
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void MicroscopeView::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && m_dragging) {
        m_dragging = false;
        unsetCursor();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void MicroscopeView::keyPressEvent(QKeyEvent *event)
{
    if (event->modifiers() == Qt::NoModifier && handleNavigationKeyPress(event->key(), event->isAutoRepeat())) {
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void MicroscopeView::keyReleaseEvent(QKeyEvent *event)
{
    if (handleNavigationKeyRelease(event->key(), event->isAutoRepeat())) {
        event->accept();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void MicroscopeView::stopKeyboardPan()
{
    m_heldPanKeys.clear();
    m_panTimer.stop();
}

void MicroscopeView::focusOutEvent(QFocusEvent *event)
{
    stopKeyboardPan();
    m_dragging = false;
    if (!m_pickStabilizationMode) {
        unsetCursor();
    }
    QWidget::focusOutEvent(event);
}
