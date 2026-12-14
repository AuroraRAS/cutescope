#ifndef MICROSCOPEVIEW_H
#define MICROSCOPEVIEW_H

#include "imageprocessor.h"

#include <QImage>
#include <QPointF>
#include <QSet>
#include <QSize>
#include <QTimer>
#include <QTransform>
#include <QWidget>

class MicroscopeView : public QWidget
{
    Q_OBJECT

public:
    enum class GridMode
    {
        ScreenReticle = 0,
        ImageGrid = 1
    };

    explicit MicroscopeView(QWidget *parent = nullptr);

    void setFrame(const QImage &frame);
    void setFrameAndStabilization(const QImage &frame, const StabilizationState &state);
    QImage currentFrame() const { return m_frame; }
    QSize frameSize() const { return m_frame.size(); }

    void setPlaceholderText(const QString &text);

    double zoom() const { return m_zoom; }
    QPointF panOffset() const { return m_pan; }
    QPointF effectivePanOffset() const;
    double rotationDegrees() const { return m_rotationDeg; }
    bool flipHorizontal() const { return m_flipH; }
    bool flipVertical() const { return m_flipV; }

    void setStabilizationPickMode(bool enabled);
    bool isStabilizationPickMode() const { return m_pickStabilizationMode; }
    void setShowStabilizationMarker(bool show);
    bool showStabilizationMarker() const { return m_showStabilizationMarker; }
    void clearStabilizationOverlay(bool foldPan = true);
    StabilizationState stabilizationState() const { return m_stabilizationState; }

    bool gridEnabled() const { return m_gridEnabled; }
    GridMode gridMode() const { return m_gridMode; }
    int gridSpacing() const { return m_gridSpacing; }
    bool gridCrosshair() const { return m_gridCrosshair; }

    double fitScale() const;
    double totalScale() const;
    QTransform imageTransform() const;
    QPointF imageToViewport(const QPointF &imgPoint) const;
    QPointF viewportToImage(const QPointF &viewPoint) const;

    void stopKeyboardPan();
    bool handleNavigationKeyPress(int key, bool isAutoRepeat);
    bool handleNavigationKeyRelease(int key, bool isAutoRepeat);

public slots:
    void setZoomCentered(double zoom);
    void zoomAtPoint(double zoom, const QPointF &viewPos);
    void panByScreenDelta(const QPointF &screenDelta);
    void setRotationDegrees(double degrees);
    void setFlipHorizontal(bool flip);
    void setFlipVertical(bool flip);
    void setGridEnabled(bool enabled);
    void setGridMode(GridMode mode);
    void setGridSpacing(int pixels);
    void setGridCrosshair(bool enabled);
    void resetView();

signals:
    void doubleClicked();
    void zoomChanged(double zoom);
    void panChanged(const QPointF &pan);
    void rotationChanged(double degrees);
    void flipChanged(bool flipH, bool flipV);
    void gridChanged(bool enabled);
    void stabilizationPointPicked(const QPointF &rawImagePoint);
    void stabilizationPickCancelled();

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;

private slots:
    void onPanTick();

private:
    QSizeF rotatedBoundingSize() const;
    QTransform rotFlipTransform() const;
    QPointF clampPanValue(const QPointF &pan) const;
    void clampPan();
    void cancelInvalidPick();
    void applyPanDirectionStep(double screenStep);

    QImage m_frame;
    QString m_placeholderText;

    double m_zoom = 1.0;
    QPointF m_pan{0.0, 0.0};
    double m_rotationDeg = 0.0;
    bool m_flipH = false;
    bool m_flipV = false;

    bool m_gridEnabled = false;
    GridMode m_gridMode = GridMode::ScreenReticle;
    int m_gridSpacing = 64;
    bool m_gridCrosshair = true;

    StabilizationState m_stabilizationState;
    bool m_pickStabilizationMode = false;
    bool m_showStabilizationMarker = true;

    bool m_dragging = false;
    QPointF m_lastMousePos;
    QSet<int> m_heldPanKeys;
    QTimer m_panTimer;
};

#endif // MICROSCOPEVIEW_H
