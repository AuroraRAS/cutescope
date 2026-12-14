#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include "camerainfo.h"
#include "imageprocessor.h"

#include <QMainWindow>
#include <QMap>
#include <QPointF>
#include <QSize>
#include <cstdint>

QT_BEGIN_NAMESPACE
namespace Ui {
class MainWindow;
}
QT_END_NAMESPACE

class QAction;
class QActionGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;
class QWidget;

class CameraHotplugMonitor;
class FormatDialog;
class FrameProcessorWorker;
class MicroscopeView;
class V4L2Camera;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr, bool autoStartCamera = true);
    ~MainWindow() override;

    MicroscopeView *microscopeView() const;
    V4L2Camera *camera() const { return m_camera; }
    CameraHotplugMonitor *hotplugMonitor() const { return m_hotplug; }
    FrameProcessorWorker *frameProcessor() const { return m_processor; }

    void resizeToNativeResolution(const QSize &nativeSize);
    DarkFrameInfo darkFrameInfo() const { return m_darkFrameInfo; }

public slots:
    void toggleFullScreen();
    void setFullScreenMode(bool enabled);
    void setGridEnabled(bool enabled);
    void lockAutoCameraParameters(bool lock);
    bool lockExposureAndGain();
    bool startStabilizationPick();
    void removeLastStabilizationPoint();
    void setStabilizationRotationEnabled(bool enabled);
    void unlockStabilization();
    bool startDarkFrameCapture(int frameCount = -1);
    void cancelDarkFrameCapture();
    void setDarkCorrectionEnabled(bool enabled);
    void clearDarkFrame();
    void openCameraStream(const QString &devicePath,
                          uint32_t fourcc,
                          uint32_t width,
                          uint32_t height,
                          double fps);
    void disconnectCamera();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private slots:
    void onStartupInit();
    void onCamerasChanged(const QList<CameraDeviceInfo> &devices);
    void onCameraComboChanged(int index);
    void onFormatComboChanged(int index);
    void onResolutionComboChanged(int index);
    void onShowFormatDialog();
    void onSaveSnapshot();

    void onFrameReady(const QImage &processed,
                      double processMs,
                      const QString &errorMsg,
                      const StabilizationState &stabilization);
    void onCaptureFrame(const QImage &rawFrame, double captureFps);
    void onCameraDisconnected(const QString &reason);
    void onCameraError(const QString &message);
    void onControlsChanged(const QList<CameraControlInfo> &controls);

    void onStabilizationPointPicked(const QPointF &rawImagePoint);
    void onStabilizationPickCancelled();
    void onStabilizationLockFailed(const QString &reason);
    void onStabilizationStateChanged(const StabilizationState &state);

    void onDarkCaptureProgress(int captured, int target);
    void onDarkCaptureFinished(const DarkFrameInfo &info);
    void onDarkCaptureCancelled(const QString &reason);

    void onFilterPresetChanged(int index);
    void onFilterParamChanged();
    void onDigitalAdjustmentChanged();
    void onResetAdjustments();
    void onFreezeToggled(bool frozen);
    void onRestoreDefaults();

private:
    void setupUiLayout();
    void setupMenus();
    void setupControlsDock();
    void sizeControlsDock();
    void setupStatusBar();

    void resetCameraStream();
    void rebuildCameraSelectors(const QList<CameraDeviceInfo> &devices);
    void populateFormatsForCamera(const CameraDeviceInfo &cam);
    void populateResolutionsForFormat(const PixelFormatInfo &fmt);
    void selectBestDefaultFormat(const CameraDeviceInfo &cam,
                                 uint32_t &outFourcc,
                                 uint32_t &outWidth,
                                 uint32_t &outHeight,
                                 double &outFps) const;
    const CameraDeviceInfo *findCameraByPath(const QString &devicePath) const;

    void applyHardwareControl(uint32_t id, int value);
    void rebuildHardwareControlsUi(const QList<CameraControlInfo> &controls);
    void updateFilterControlsUi();
    void updateStabilizationUi();
    void updateDarkCorrectionUi();
    void applyCurrentFilterCommand();
    void updateStatusBarText();

    Ui::MainWindow *ui = nullptr;
    V4L2Camera *m_camera = nullptr;
    CameraHotplugMonitor *m_hotplug = nullptr;
    FrameProcessorWorker *m_processor = nullptr;
    FormatDialog *m_formatDialog = nullptr;

    QList<CameraDeviceInfo> m_devices;
    QString m_activeDevicePath;
    uint32_t m_activeFourcc = 0;
    QSize m_activeResolution;
    double m_activeFps = 0.0;

    bool m_autoStartCamera = true;
    bool m_manuallyDisconnected = false;
    bool m_updatingCombos = false;
    bool m_updatingControlsUi = false;

    double m_lastCaptureFps = 0.0;
    double m_lastProcessMs = 0.0;
    QString m_lastGmicError;

    StabilizationState m_stabilizationState;
    ExposureGainSettings m_currentExpGain;
    ExposureGainSettings m_darkCaptureStartSettings;
    DarkFrameInfo m_darkFrameInfo;
    bool m_darkCapturing = false;
    bool m_darkEnabled = false;
    QString m_darkStatusNote;

    // Fullscreen chrome state
    bool m_wasMaximizedBeforeFullScreen = false;
    bool m_dockVisibleBeforeFullScreen = true;

    // Hardware Controls
    struct HardwareControlBinding
    {
        uint32_t id = 0;
        uint32_t type = 0;
        bool isAutoControl = false;
        QWidget *container = nullptr;
        QCheckBox *checkBox = nullptr;
        QComboBox *comboBox = nullptr;
        QSlider *slider = nullptr;
        QSpinBox *spinBox = nullptr;
        QPushButton *button = nullptr;
    };

    QList<HardwareControlBinding> m_hwBindings;

    // Dynamic Menu State
    QActionGroup *m_cameraMenuGroup = nullptr;
    QMap<QString, QAction *> m_filterMenuActions;

    // Status Bar
    QLabel *m_statusCameraLabel = nullptr;
    QLabel *m_statusPerfLabel = nullptr;
    QLabel *m_statusViewLabel = nullptr;
    QLabel *m_statusFilterLabel = nullptr;
};

#endif // MAINWINDOW_H
