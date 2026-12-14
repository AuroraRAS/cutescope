#include "mainwindow.h"
#include "./ui_mainwindow.h"

#include "cameramonitor.h"
#include "formatdialog.h"
#include "imageprocessor.h"
#include "microscopeview.h"
#include "v4l2camera.h"

#include <QAbstractSpinBox>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QToolButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QStyle>
#include <QStyleOptionTabWidgetFrame>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStatusBar>
#include <QTextEdit>
#include <QTimer>
#include <algorithm>

namespace {

constexpr int kZoomScaleFactor = 100;
constexpr double kParamSliderScale = 100.0;

bool isTextInputWidget(QWidget *w)
{
    if (!w) {
        return false;
    }
    return qobject_cast<QLineEdit *>(w) != nullptr ||
           qobject_cast<QAbstractSpinBox *>(w) != nullptr ||
           qobject_cast<QTextEdit *>(w) != nullptr ||
           qobject_cast<QPlainTextEdit *>(w) != nullptr;
}

} // namespace

MainWindow::MainWindow(QWidget *parent, bool autoStartCamera)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
    , m_autoStartCamera(autoStartCamera)
{
    ui->setupUi(this);

    qRegisterMetaType<ExposureGainSettings>();
    qRegisterMetaType<TrackedFeaturePoint>();
    qRegisterMetaType<StabilizationState>();
    qRegisterMetaType<DarkFrameInfo>();

    m_camera = new V4L2Camera(this);
    m_hotplug = new CameraHotplugMonitor(this);
    m_processor = new FrameProcessorWorker(this);
    m_processor->start();

    setupUiLayout();
    setupMenus();
    setupControlsDock();
    setupStatusBar();

    qApp->installEventFilter(this);

    connect(m_hotplug, &CameraHotplugMonitor::camerasChanged,
            this, &MainWindow::onCamerasChanged);
    connect(m_camera, &V4L2Camera::frameCaptured,
            this, &MainWindow::onCaptureFrame);
    connect(m_camera, &V4L2Camera::controlsChanged,
            this, &MainWindow::onControlsChanged);
    connect(m_camera, &V4L2Camera::deviceDisconnected,
            this, &MainWindow::onCameraDisconnected);
    connect(m_camera, &V4L2Camera::errorOccurred,
            this, &MainWindow::onCameraError);
    connect(m_processor, &FrameProcessorWorker::frameReady,
            this, &MainWindow::onFrameReady);
    connect(m_processor, &FrameProcessorWorker::darkCaptureProgress,
            this, &MainWindow::onDarkCaptureProgress);
    connect(m_processor, &FrameProcessorWorker::darkCaptureFinished,
            this, &MainWindow::onDarkCaptureFinished);
    connect(m_processor, &FrameProcessorWorker::darkCaptureCancelled,
            this, &MainWindow::onDarkCaptureCancelled);
    connect(m_processor, &FrameProcessorWorker::stabilizationLockFailed,
            this, &MainWindow::onStabilizationLockFailed);
    connect(m_processor, &FrameProcessorWorker::stabilizationStateChanged,
            this, &MainWindow::onStabilizationStateChanged);

    m_devices = m_hotplug->cameras();
    rebuildCameraSelectors(m_devices);
    updateFilterControlsUi();
    updateStabilizationUi();
    updateDarkCorrectionUi();
    updateStatusBarText();

    QTimer::singleShot(0, this, [this] {
        if (m_autoStartCamera) {
            onStartupInit();
        }
        sizeControlsDock();
    });
}

void MainWindow::sizeControlsDock()
{
    // Measure the translated controls after camera setup, including inactive tabs.
    int pageWidth = 0;
    for (auto *scroll : ui->tabWidget->findChildren<QScrollArea *>()) {
        // Qt finalizes control sizes on show. Restore each page before the next
        // paint without changing the selected tab.
        QWidget *page = scroll->parentWidget();
        const bool hidden = page->isHidden();
        if (hidden) {
            page->show();
        }
        scroll->widget()->layout()->activate();
        const int width = scroll->widget()->sizeHint().width()
                          + scroll->verticalScrollBar()->sizeHint().width();
        if (hidden) {
            page->hide();
        }
        pageWidth = qMax(pageWidth, width);
    }

    QStyleOptionTabWidgetFrame option;
    option.initFrom(ui->tabWidget);
    const int tabWidth = ui->tabWidget->style()->sizeFromContents(
        QStyle::CT_TabWidget, &option, QSize(pageWidth, 0), ui->tabWidget).width();
    resizeDocks({ui->controlsDock}, {qMax(ui->controlsDock->sizeHint().width(), tabWidth)}, Qt::Horizontal);
}

MainWindow::~MainWindow()
{
    qApp->removeEventFilter(this);
    if (m_camera) {
        m_camera->close();
    }
    if (m_processor) {
        m_processor->stop();
    }
    delete ui;
}

MicroscopeView *MainWindow::microscopeView() const
{
    return ui->microscopeView;
}

void MainWindow::setupUiLayout()
{
    connect(ui->microscopeView, &MicroscopeView::doubleClicked,
            this, &MainWindow::toggleFullScreen);
    connect(ui->microscopeView, &MicroscopeView::stabilizationPointPicked,
            this, &MainWindow::onStabilizationPointPicked);
    connect(ui->microscopeView, &MicroscopeView::stabilizationPickCancelled,
            this, &MainWindow::onStabilizationPickCancelled);
    connect(ui->microscopeView, &MicroscopeView::zoomChanged, this, [this](double z) {
        const QSignalBlocker b1(ui->zoomSlider);
        const QSignalBlocker b2(ui->zoomSpin);
        ui->zoomSlider->setValue(qRound(z * kZoomScaleFactor));
        ui->zoomSpin->setValue(z);
        updateStabilizationUi();
        updateStatusBarText();
    });
    connect(ui->microscopeView, &MicroscopeView::rotationChanged, this, [this](double deg) {
        const QSignalBlocker b1(ui->rotationDial);
        const QSignalBlocker b2(ui->rotationSpin);
        ui->rotationDial->setValue(qRound(deg) % 360);
        ui->rotationSpin->setValue(deg);
        updateStatusBarText();
    });
    connect(ui->microscopeView, &MicroscopeView::flipChanged, this, [this](bool fh, bool fv) {
        const QSignalBlocker b1(ui->flipHCheck);
        const QSignalBlocker b2(ui->flipVCheck);
        ui->flipHCheck->setChecked(fh);
        ui->flipVCheck->setChecked(fv);
        updateStatusBarText();
    });
    connect(ui->microscopeView, &MicroscopeView::gridChanged, this, [this](bool enabled) {
        {
            const QSignalBlocker b1(ui->gridCheck);
            ui->gridCheck->setChecked(enabled);
        }
        {
            const QSignalBlocker b2(ui->actionGrid);
            ui->actionGrid->setChecked(enabled);
        }
    });
}

void MainWindow::setupMenus()
{
    m_cameraMenuGroup = new QActionGroup(this);
    m_cameraMenuGroup->setExclusive(true);

    // File menu actions
    connect(ui->actionDisconnectCamera, &QAction::triggered, this, &MainWindow::disconnectCamera);
    connect(ui->actionSaveSnapshot, &QAction::triggered, this, &MainWindow::onSaveSnapshot);
    connect(ui->actionExit, &QAction::triggered, this, &QWidget::close);

    // Camera menu actions
    connect(ui->actionOutputFormats, &QAction::triggered, this, &MainWindow::onShowFormatDialog);
    connect(ui->actionLockAllAuto, &QAction::toggled, this, &MainWindow::lockAutoCameraParameters);
    connect(ui->actionLockExposureGain, &QAction::triggered, this, &MainWindow::lockExposureAndGain);
    connect(ui->actionRefreshCameras, &QAction::triggered, m_hotplug, &CameraHotplugMonitor::refreshNow);

    // Filters menu stabilization actions + dynamic GmicFilterCatalog entries
    connect(ui->actionAddStabilizationPoint, &QAction::triggered, this, &MainWindow::startStabilizationPick);
    connect(ui->actionRemoveLastStabilizationPoint, &QAction::triggered, this, &MainWindow::removeLastStabilizationPoint);
    connect(ui->actionUnlockAllStabilization, &QAction::triggered, this, &MainWindow::unlockStabilization);

    auto *filterGroup = new QActionGroup(this);
    filterGroup->setExclusive(true);

    QMap<QString, QMenu *> categoryMenus;
    const auto &presets = GmicFilterCatalog::presets();
    for (int i = 0; i < presets.size(); ++i) {
        const auto &p = presets[i];
        QMenu *targetMenu = ui->menuFilters;
        if (p.id != QStringLiteral("none") && p.id != QStringLiteral("custom")) {
            if (!categoryMenus.contains(p.category)) {
                categoryMenus.insert(p.category, ui->menuFilters->addMenu(p.category));
            }
            targetMenu = categoryMenus.value(p.category);
        } else if (p.id == QStringLiteral("custom")) {
            ui->menuFilters->addSeparator();
        }
        QAction *act = targetMenu->addAction(p.name);
        act->setCheckable(true);
        if (i == 0) {
            act->setChecked(true);
        }
        filterGroup->addAction(act);
        m_filterMenuActions.insert(p.id, act);
        connect(act, &QAction::triggered, this, [this, i]() {
            ui->filterCombo->setCurrentIndex(i);
        });
    }

    // Window menu actions
    connect(ui->actionGrid, &QAction::toggled, this, &MainWindow::setGridEnabled);
    connect(ui->actionResizeNative, &QAction::triggered, this, [this]() {
        if (m_activeResolution.isValid()) {
            resizeToNativeResolution(m_activeResolution);
        }
    });
    connect(ui->actionFullScreen, &QAction::toggled, this, &MainWindow::setFullScreenMode);
    connect(ui->actionRestoreDefaults, &QAction::triggered, this, &MainWindow::onRestoreDefaults);
}

void MainWindow::setupControlsDock()
{
    connect(ui->controlsDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (!isFullScreen()) {
            const QSignalBlocker b(ui->actionShowControlsPanel);
            ui->actionShowControlsPanel->setChecked(visible);
        }
    });
    connect(ui->actionShowControlsPanel, &QAction::toggled, ui->controlsDock, &QWidget::setVisible);

    // Global Space shortcut so freeze still works when the dock is hidden (e.g. fullscreen)
    auto *freezeShortcut = new QShortcut(QKeySequence(Qt::Key_Space), this);
    freezeShortcut->setAutoRepeat(false);
    connect(freezeShortcut, &QShortcut::activated, ui->freezeBtn, &QPushButton::click);

    // Populate runtime item data/choices before wiring signals
    ui->gridModeCombo->setItemData(0, static_cast<int>(MicroscopeView::GridMode::ScreenReticle));
    ui->gridModeCombo->setItemData(1, static_cast<int>(MicroscopeView::GridMode::ImageGrid));

    for (const auto &preset : GmicFilterCatalog::presets()) {
        ui->filterCombo->addItem(preset.name, preset.id);
    }

    // Tab 1: View & Camera
    connect(ui->cameraCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onCameraComboChanged);
    connect(ui->refreshCamerasBtn, &QPushButton::clicked, m_hotplug, &CameraHotplugMonitor::refreshNow);
    connect(ui->formatCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onFormatComboChanged);
    connect(ui->resolutionCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onResolutionComboChanged);
    connect(ui->nativeResizeBtn, &QPushButton::clicked, this, [this]() {
        if (m_activeResolution.isValid()) {
            resizeToNativeResolution(m_activeResolution);
        }
    });
    connect(ui->allFormatsBtn, &QPushButton::clicked, this, &MainWindow::onShowFormatDialog);
    connect(ui->freezeBtn, &QPushButton::toggled, this, &MainWindow::onFreezeToggled);

    connect(ui->zoomSlider, &QSlider::valueChanged, this, [this](int val) {
        ui->microscopeView->setZoomCentered(static_cast<double>(val) / kZoomScaleFactor);
    });
    connect(ui->zoomSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            ui->microscopeView, &MicroscopeView::setZoomCentered);
    connect(ui->resetViewBtn, &QPushButton::clicked, ui->microscopeView, &MicroscopeView::resetView);

    connect(ui->rotationDial, &QDial::valueChanged, this, [this](int val) {
        ui->microscopeView->setRotationDegrees(static_cast<double>(val));
    });
    connect(ui->rotationSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            ui->microscopeView, &MicroscopeView::setRotationDegrees);
    connect(ui->rotM90Btn, &QToolButton::clicked, this, [this]() {
        ui->microscopeView->setRotationDegrees(ui->microscopeView->rotationDegrees() - 90.0);
    });
    connect(ui->rotP90Btn, &QToolButton::clicked, this, [this]() {
        ui->microscopeView->setRotationDegrees(ui->microscopeView->rotationDegrees() + 90.0);
    });
    connect(ui->rot180Btn, &QToolButton::clicked, this, [this]() {
        ui->microscopeView->setRotationDegrees(ui->microscopeView->rotationDegrees() + 180.0);
    });
    connect(ui->rot0Btn, &QToolButton::clicked, this, [this]() {
        ui->microscopeView->setRotationDegrees(0.0);
    });
    connect(ui->flipHCheck, &QCheckBox::toggled, ui->microscopeView, &MicroscopeView::setFlipHorizontal);
    connect(ui->flipVCheck, &QCheckBox::toggled, ui->microscopeView, &MicroscopeView::setFlipVertical);

    connect(ui->gridCheck, &QCheckBox::toggled, this, &MainWindow::setGridEnabled);
    connect(ui->gridCrosshairCheck, &QCheckBox::toggled, ui->microscopeView, &MicroscopeView::setGridCrosshair);
    connect(ui->gridModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const auto mode = static_cast<MicroscopeView::GridMode>(ui->gridModeCombo->itemData(idx).toInt());
        ui->microscopeView->setGridMode(mode);
    });
    connect(ui->gridSpacingSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            ui->microscopeView, &MicroscopeView::setGridSpacing);

    connect(ui->pickStabBtn, &QPushButton::clicked, this, [this](bool checked) {
        if (checked) {
            if (!startStabilizationPick()) {
                const QSignalBlocker b(ui->pickStabBtn);
                ui->pickStabBtn->setChecked(false);
            }
        } else {
            ui->microscopeView->setStabilizationPickMode(false);
            updateStabilizationUi();
        }
    });
    connect(ui->removeStabPointBtn, &QPushButton::clicked,
            this, &MainWindow::removeLastStabilizationPoint);
    connect(ui->unlockStabBtn, &QPushButton::clicked, this, &MainWindow::unlockStabilization);
    connect(ui->showStabMarkerCheck, &QCheckBox::toggled,
            ui->microscopeView, &MicroscopeView::setShowStabilizationMarker);
    connect(ui->stabRotationCheck, &QCheckBox::toggled,
            this, &MainWindow::setStabilizationRotationEnabled);

    // Tab 2: Adjust & Filters
    connect(ui->lockExpGainBtn, &QPushButton::clicked, this, &MainWindow::lockExposureAndGain);
    connect(ui->captureDarkBtn, &QPushButton::clicked, this, [this]() {
        startDarkFrameCapture(-1);
    });
    connect(ui->cancelDarkBtn, &QPushButton::clicked, this, &MainWindow::cancelDarkFrameCapture);
    connect(ui->clearDarkBtn, &QPushButton::clicked, this, &MainWindow::clearDarkFrame);
    connect(ui->enableDarkCheck, &QCheckBox::toggled, this, &MainWindow::setDarkCorrectionEnabled);

    auto connectAdjPair = [this](QSlider *slider, QSpinBox *spin) {
        connect(slider, &QSlider::valueChanged, this, [this, spin](int val) {
            const QSignalBlocker b(spin);
            spin->setValue(val);
            onDigitalAdjustmentChanged();
        });
        connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, slider](int val) {
            const QSignalBlocker b(slider);
            slider->setValue(val);
            onDigitalAdjustmentChanged();
        });
    };
    connectAdjPair(ui->brightnessSlider, ui->brightnessSpin);
    connectAdjPair(ui->contrastSlider, ui->contrastSpin);
    connectAdjPair(ui->hueSlider, ui->hueSpin);
    connect(ui->resetAdjBtn, &QPushButton::clicked, this, &MainWindow::onResetAdjustments);

    auto connectFilterParamPair = [this](QSlider *slider, QDoubleSpinBox *spin) {
        connect(slider, &QSlider::valueChanged, this, [this, spin](int val) {
            const QSignalBlocker b(spin);
            spin->setValue(static_cast<double>(val) / kParamSliderScale);
            onFilterParamChanged();
        });
        connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, slider](double val) {
            const QSignalBlocker b(slider);
            slider->setValue(qRound(val * kParamSliderScale));
            onFilterParamChanged();
        });
    };
    connectFilterParamPair(ui->param1Slider, ui->param1Spin);
    connectFilterParamPair(ui->param2Slider, ui->param2Spin);

    connect(ui->filterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onFilterPresetChanged);
    connect(ui->applyCustomBtn, &QPushButton::clicked, this, &MainWindow::applyCurrentFilterCommand);
    connect(ui->customCmdEdit, &QLineEdit::returnPressed, this, &MainWindow::applyCurrentFilterCommand);

    // Tab 3: Camera Controls (Hardware)
    connect(ui->lockAutoBtn, &QPushButton::toggled, this, &MainWindow::lockAutoCameraParameters);
    connect(ui->resetHwBtn, &QPushButton::clicked, this, [this]() {
        if (m_camera && m_camera->isOpen()) {
            m_camera->resetControlsToDefault();
        }
    });
}

void MainWindow::setupStatusBar()
{
    m_statusCameraLabel = new QLabel(this);
    m_statusPerfLabel = new QLabel(this);
    m_statusViewLabel = new QLabel(this);
    m_statusFilterLabel = new QLabel(this);

    statusBar()->addWidget(m_statusCameraLabel, 2);
    statusBar()->addPermanentWidget(m_statusPerfLabel);
    statusBar()->addPermanentWidget(m_statusViewLabel);
    statusBar()->addPermanentWidget(m_statusFilterLabel);
}

void MainWindow::onStartupInit()
{
    if (m_manuallyDisconnected || m_camera->isOpen() || m_devices.isEmpty()) {
        return;
    }
    const CameraDeviceInfo &cam = m_devices.first();
    uint32_t fourcc = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    double fps = 0.0;
    selectBestDefaultFormat(cam, fourcc, w, h, fps);
    if (fourcc != 0 && w > 0 && h > 0) {
        openCameraStream(cam.devicePath, fourcc, w, h, fps);
    }
}

void MainWindow::selectBestDefaultFormat(const CameraDeviceInfo &cam,
                                         uint32_t &outFourcc,
                                         uint32_t &outWidth,
                                         uint32_t &outHeight,
                                         double &outFps) const
{
    outFourcc = 0;
    outWidth = 0;
    outHeight = 0;
    outFps = 0.0;

    if (cam.formats.isEmpty()) {
        return;
    }

    const PixelFormatInfo *chosenFmt = &cam.formats.first();
    for (const auto &fmt : cam.formats) {
        if (fmt.fourcc == V4L2_PIX_FMT_MJPEG) {
            chosenFmt = &fmt;
            break;
        }
    }
    if (chosenFmt->resolutions.isEmpty()) {
        return;
    }

    const ResolutionInfo *chosenRes = &chosenFmt->resolutions.first();
    for (const auto &res : chosenFmt->resolutions) {
        if (res.width <= 1280 && res.height <= 960) {
            chosenRes = &res;
            break;
        }
    }

    outFourcc = chosenFmt->fourcc;
    outWidth = chosenRes->width;
    outHeight = chosenRes->height;
    outFps = chosenRes->fpsList.isEmpty() ? 0.0 : chosenRes->fpsList.first();
}

const CameraDeviceInfo *MainWindow::findCameraByPath(const QString &devicePath) const
{
    for (const auto &cam : m_devices) {
        if (cam.devicePath == devicePath) {
            return &cam;
        }
    }
    return nullptr;
}

void MainWindow::rebuildCameraSelectors(const QList<CameraDeviceInfo> &devices)
{
    m_updatingCombos = true;

    // Rebuild File -> Open submenu
    if (m_cameraMenuGroup) {
        for (QAction *oldAct : m_cameraMenuGroup->actions()) {
            m_cameraMenuGroup->removeAction(oldAct);
        }
        ui->menuOpenCamera->clear();

        if (devices.isEmpty()) {
            QAction *noneAct = ui->menuOpenCamera->addAction(QStringLiteral("(No cameras detected)"));
            noneAct->setEnabled(false);
        } else {
            for (const auto &cam : devices) {
                QAction *act = ui->menuOpenCamera->addAction(cam.displayName);
                act->setCheckable(true);
                act->setData(cam.devicePath);
                if (cam.devicePath == m_activeDevicePath) {
                    act->setChecked(true);
                }
                m_cameraMenuGroup->addAction(act);
                connect(act, &QAction::triggered, this, [this, path = cam.devicePath]() {
                    const CameraDeviceInfo *found = findCameraByPath(path);
                    if (!found) {
                        return;
                    }
                    uint32_t fourcc = 0, w = 0, h = 0;
                    double fps = 0.0;
                    selectBestDefaultFormat(*found, fourcc, w, h, fps);
                    if (fourcc != 0 && w > 0 && h > 0) {
                        openCameraStream(path, fourcc, w, h, fps);
                    }
                });
            }
        }
    }

    // Rebuild Camera QComboBox
    ui->cameraCombo->clear();
    if (devices.isEmpty()) {
        ui->cameraCombo->addItem(QStringLiteral("(No cameras detected)"), QString());
        ui->cameraCombo->setEnabled(false);
        ui->formatCombo->clear();
        ui->resolutionCombo->clear();
    } else {
        ui->cameraCombo->setEnabled(true);
        int activeIdx = -1;
        for (int i = 0; i < devices.size(); ++i) {
            ui->cameraCombo->addItem(devices[i].displayName, devices[i].devicePath);
            if (devices[i].devicePath == m_activeDevicePath) {
                activeIdx = i;
            }
        }
        ui->cameraCombo->setCurrentIndex(activeIdx);
        if (activeIdx >= 0) {
            populateFormatsForCamera(devices[activeIdx]);
        } else {
            ui->formatCombo->clear();
            ui->resolutionCombo->clear();
        }
    }

    m_updatingCombos = false;
}

void MainWindow::populateFormatsForCamera(const CameraDeviceInfo &cam)
{
    const QSignalBlocker b(ui->formatCombo);
    ui->formatCombo->clear();

    int selectedIdx = 0;
    for (int i = 0; i < cam.formats.size(); ++i) {
        const auto &fmt = cam.formats[i];
        const QString label = QStringLiteral("%1 — %2").arg(fmt.fourccString, fmt.description);
        ui->formatCombo->addItem(label, QVariant::fromValue(fmt.fourcc));
        if (fmt.fourcc == m_activeFourcc) {
            selectedIdx = i;
        }
    }
    if (!cam.formats.isEmpty()) {
        ui->formatCombo->setCurrentIndex(selectedIdx);
        populateResolutionsForFormat(cam.formats[selectedIdx]);
    } else {
        ui->resolutionCombo->clear();
    }
}

void MainWindow::populateResolutionsForFormat(const PixelFormatInfo &fmt)
{
    const QSignalBlocker b(ui->resolutionCombo);
    ui->resolutionCombo->clear();

    int selectedIdx = 0;
    for (int i = 0; i < fmt.resolutions.size(); ++i) {
        const auto &res = fmt.resolutions[i];
        const double bestFps = res.fpsList.isEmpty() ? 0.0 : res.fpsList.first();
        QString label = QStringLiteral("%1 × %2").arg(res.width).arg(res.height);
        if (bestFps > 0.0) {
            label += QStringLiteral(" @ %1 fps").arg(bestFps, 0, 'f', 1);
        }
        QVariantMap meta;
        meta.insert(QStringLiteral("width"), res.width);
        meta.insert(QStringLiteral("height"), res.height);
        meta.insert(QStringLiteral("fps"), bestFps);
        ui->resolutionCombo->addItem(label, meta);

        if (static_cast<int>(res.width) == m_activeResolution.width() &&
            static_cast<int>(res.height) == m_activeResolution.height()) {
            selectedIdx = i;
        }
    }
    if (!fmt.resolutions.isEmpty()) {
        ui->resolutionCombo->setCurrentIndex(selectedIdx);
    }
}

void MainWindow::onCamerasChanged(const QList<CameraDeviceInfo> &devices)
{
    const bool hadActive = !m_activeDevicePath.isEmpty();
    const QString prevActive = m_activeDevicePath;
    const bool wasEmpty = m_devices.isEmpty();
    m_devices = devices;

    bool activeStillPresent = false;
    if (hadActive) {
        for (const auto &cam : m_devices) {
            if (cam.devicePath == prevActive) {
                activeStillPresent = true;
                break;
            }
        }
    }

    if (hadActive && !activeStillPresent) {
        resetCameraStream();
        ui->microscopeView->setPlaceholderText(
            QStringLiteral("Camera %1 was disconnected.\nPlug in a camera or select another source.").arg(prevActive));
    }

    rebuildCameraSelectors(m_devices);

    if (!hadActive && wasEmpty && !m_devices.isEmpty() && m_autoStartCamera) {
        onStartupInit();
    }

    if (m_formatDialog && m_formatDialog->isVisible()) {
        m_formatDialog->setCameras(m_devices, m_activeDevicePath, m_activeFourcc,
                                   static_cast<uint32_t>(m_activeResolution.width()),
                                   static_cast<uint32_t>(m_activeResolution.height()));
    }
    updateStatusBarText();
}

void MainWindow::onCameraComboChanged(int index)
{
    if (m_updatingCombos || index < 0) {
        return;
    }
    const QString devPath = ui->cameraCombo->itemData(index).toString();
    const CameraDeviceInfo *cam = findCameraByPath(devPath);
    if (!cam) {
        return;
    }

    uint32_t fourcc = 0, w = 0, h = 0;
    double fps = 0.0;
    selectBestDefaultFormat(*cam, fourcc, w, h, fps);
    if (fourcc != 0 && w > 0 && h > 0) {
        openCameraStream(devPath, fourcc, w, h, fps);
    }
}

void MainWindow::onFormatComboChanged(int index)
{
    if (m_updatingCombos || index < 0) {
        return;
    }
    const QString devPath = ui->cameraCombo->currentData().toString();
    const CameraDeviceInfo *cam = findCameraByPath(devPath);
    if (!cam || index >= cam->formats.size()) {
        return;
    }

    const PixelFormatInfo &fmt = cam->formats[index];
    populateResolutionsForFormat(fmt);
    if (!fmt.resolutions.isEmpty()) {
        const ResolutionInfo *chosen = &fmt.resolutions.first();
        for (const auto &r : fmt.resolutions) {
            if (static_cast<int>(r.width) == m_activeResolution.width() &&
                static_cast<int>(r.height) == m_activeResolution.height()) {
                chosen = &r;
                break;
            }
        }
        const double fps = chosen->fpsList.isEmpty() ? 0.0 : chosen->fpsList.first();
        openCameraStream(devPath, fmt.fourcc, chosen->width, chosen->height, fps);
    }
}

void MainWindow::onResolutionComboChanged(int index)
{
    if (m_updatingCombos || index < 0) {
        return;
    }
    const QString devPath = ui->cameraCombo->currentData().toString();
    const uint32_t fourcc = ui->formatCombo->currentData().toUInt();
    const QVariantMap meta = ui->resolutionCombo->itemData(index).toMap();
    const uint32_t w = meta.value(QStringLiteral("width")).toUInt();
    const uint32_t h = meta.value(QStringLiteral("height")).toUInt();
    const double fps = meta.value(QStringLiteral("fps")).toDouble();
    if (!devPath.isEmpty() && fourcc != 0 && w > 0 && h > 0) {
        openCameraStream(devPath, fourcc, w, h, fps);
    }
}

void MainWindow::openCameraStream(const QString &devicePath,
                                  uint32_t fourcc,
                                  uint32_t width,
                                  uint32_t height,
                                  double fps)
{
    resetCameraStream();
    m_manuallyDisconnected = false;

    QString errMsg;
    if (!m_camera->open(devicePath, fourcc, width, height, fps, &errMsg)) {
        statusBar()->showMessage(QStringLiteral("Failed to open camera: %1").arg(errMsg), 5000);
        ui->microscopeView->setPlaceholderText(QStringLiteral("Failed to open %1\n%2").arg(devicePath, errMsg));
        rebuildCameraSelectors(m_devices);
        return;
    }

    m_activeDevicePath = m_camera->devicePath();
    m_activeFourcc = m_camera->currentFourcc();
    m_activeResolution = m_camera->currentResolution();
    m_activeFps = m_camera->currentFps();
    m_lastCaptureFps = 0.0;
    m_currentExpGain = m_camera->exposureGainSettings();

    ui->actionDisconnectCamera->setEnabled(true);
    ui->microscopeView->setPlaceholderText(QStringLiteral("Waiting for camera frames..."));
    rebuildCameraSelectors(m_devices);

    if (ui->actionAutoResizeNative->isChecked() && m_activeResolution.isValid()) {
        resizeToNativeResolution(m_activeResolution);
    }
    updateStabilizationUi();
    updateDarkCorrectionUi();
    updateStatusBarText();
}

void MainWindow::disconnectCamera()
{
    m_manuallyDisconnected = true;
    resetCameraStream();
    rebuildCameraSelectors(m_devices);
}

void MainWindow::resetCameraStream()
{
    m_camera->close();
    m_processor->clearFrame();
    ui->microscopeView->setFrame(QImage());
    ui->microscopeView->setPlaceholderText(QStringLiteral("No camera active. Select a camera to start."));
    ui->freezeBtn->setChecked(false);
    ui->filterStatusLabel->clear();
    m_lastProcessMs = 0.0;
    m_lastGmicError.clear();

    m_activeDevicePath.clear();
    m_activeFourcc = 0;
    m_activeResolution = QSize();
    m_activeFps = 0.0;
    m_lastCaptureFps = 0.0;
    m_currentExpGain = ExposureGainSettings{};

    ui->actionDisconnectCamera->setEnabled(false);
    rebuildHardwareControlsUi({});
    unlockStabilization();
    clearDarkFrame();
}

void MainWindow::onCaptureFrame(const QImage &rawFrame, double captureFps)
{
    if (captureFps > 0.0) {
        m_lastCaptureFps = captureFps;
    }
    m_processor->submitFrame(rawFrame);
}

void MainWindow::onFrameReady(const QImage &processed,
                              double processMs,
                              const QString &errorMsg,
                              const StabilizationState &stabilization)
{
    m_lastProcessMs = processMs;
    m_lastGmicError = errorMsg;
    m_stabilizationState = stabilization;
    ui->microscopeView->setFrameAndStabilization(processed, stabilization);

    if (!errorMsg.isEmpty()) {
        ui->filterStatusLabel->setStyleSheet(QStringLiteral("color: #e06c75; font-size: 11px;"));
        ui->filterStatusLabel->setText(QStringLiteral("G'MIC error: %1").arg(errorMsg));
    } else {
        ui->filterStatusLabel->setStyleSheet(QStringLiteral("color: #98c379; font-size: 11px;"));
        ui->filterStatusLabel->setText(QStringLiteral("Processing time: %1 ms").arg(processMs, 0, 'f', 1));
    }
    updateStabilizationUi();
    updateStatusBarText();
}

void MainWindow::onCameraDisconnected(const QString &reason)
{
    resetCameraStream();
    ui->microscopeView->setPlaceholderText(reason);
    m_hotplug->refreshNow();
}

void MainWindow::onCameraError(const QString &message)
{
    if (!m_camera->isOpen()) {
        resetCameraStream();
        rebuildCameraSelectors(m_devices);
        ui->microscopeView->setPlaceholderText(message);
    }
    statusBar()->showMessage(message, 4000);
}

void MainWindow::onShowFormatDialog()
{
    if (!m_formatDialog) {
        m_formatDialog = new FormatDialog(this);
        connect(m_formatDialog, &FormatDialog::formatSelected,
                this, &MainWindow::openCameraStream);
    }
    m_formatDialog->setCameras(m_devices, m_activeDevicePath, m_activeFourcc,
                               static_cast<uint32_t>(m_activeResolution.width()),
                               static_cast<uint32_t>(m_activeResolution.height()));
    m_formatDialog->show();
    m_formatDialog->raise();
    m_formatDialog->activateWindow();
}

void MainWindow::onSaveSnapshot()
{
    const QImage frame = ui->microscopeView->currentFrame();
    if (frame.isNull()) {
        statusBar()->showMessage(QStringLiteral("No frame available to save."), 3000);
        return;
    }

    const QString filePath = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("Save Microscope Snapshot"),
        QStringLiteral("microscope_snapshot.png"),
        QStringLiteral("PNG Image (*.png);;JPEG Image (*.jpg *.jpeg);;TIFF Image (*.tif *.tiff)"));
    if (filePath.isEmpty()) {
        return;
    }
    if (frame.save(filePath)) {
        statusBar()->showMessage(QStringLiteral("Snapshot saved to %1").arg(filePath), 4000);
    } else {
        QMessageBox::warning(this, QStringLiteral("Save Snapshot"),
                             QStringLiteral("Failed to write snapshot to %1").arg(filePath));
    }
}

void MainWindow::resizeToNativeResolution(const QSize &nativeSize)
{
    if (!nativeSize.isValid() || isFullScreen()) {
        return;
    }
    if (isMaximized()) {
        showNormal();
    }

    QSize chrome(340, 60);
    if (isVisible() && ui->microscopeView->width() > 0 && ui->microscopeView->height() > 0) {
        chrome = size() - ui->microscopeView->size();
        chrome.setWidth(qMax(0, chrome.width()));
        chrome.setHeight(qMax(0, chrome.height()));
    } else if (ui->controlsDock->isVisible()) {
        chrome = QSize(ui->controlsDock->sizeHint().width() + 12, 56);
    }

    QSize target = nativeSize + chrome;
    if (QScreen *scr = screen() ? screen() : QGuiApplication::primaryScreen()) {
        const QRect avail = scr->availableGeometry();
        QSize frameDecor(0, 0);
        if (isVisible()) {
            frameDecor = frameGeometry().size() - geometry().size();
            frameDecor.setWidth(qMax(0, frameDecor.width()));
            frameDecor.setHeight(qMax(0, frameDecor.height()));
        }
        const int maxW = qMax(minimumWidth(), avail.width() - frameDecor.width());
        const int maxH = qMax(minimumHeight(), avail.height() - frameDecor.height());
        target.setWidth(qMin(target.width(), maxW));
        target.setHeight(qMin(target.height(), maxH));
    }

    resize(target);
}

void MainWindow::toggleFullScreen()
{
    setFullScreenMode(!isFullScreen());
}

void MainWindow::setFullScreenMode(bool enabled)
{
    if (enabled == isFullScreen()) {
        return;
    }

    if (enabled) {
        m_wasMaximizedBeforeFullScreen = isMaximized();
        m_dockVisibleBeforeFullScreen = ui->controlsDock->isVisible();
        ui->controlsDock->hide();
        menuBar()->hide();
        statusBar()->hide();
        showFullScreen();
        ui->microscopeView->setFocus();
    } else {
        if (m_wasMaximizedBeforeFullScreen) {
            showMaximized();
        } else {
            showNormal();
        }
        menuBar()->show();
        statusBar()->show();
        ui->controlsDock->setVisible(m_dockVisibleBeforeFullScreen);
    }

    const QSignalBlocker b(ui->actionFullScreen);
    ui->actionFullScreen->setChecked(isFullScreen());
}

void MainWindow::setGridEnabled(bool enabled)
{
    ui->microscopeView->setGridEnabled(enabled);
    {
        const QSignalBlocker b(ui->gridCheck);
        ui->gridCheck->setChecked(enabled);
    }
    {
        const QSignalBlocker b(ui->actionGrid);
        ui->actionGrid->setChecked(enabled);
    }
}

void MainWindow::lockAutoCameraParameters(bool lock)
{
    if (!m_camera || !m_camera->isOpen()) {
        {
            const QSignalBlocker b(ui->lockAutoBtn);
            ui->lockAutoBtn->setChecked(false);
        }
        {
            const QSignalBlocker b(ui->actionLockAllAuto);
            ui->actionLockAllAuto->setChecked(false);
        }
        return;
    }
    if (!m_camera->lockAllAutoControls(lock)) {
        statusBar()->showMessage(QStringLiteral("Could not update all automatic camera controls."), 4000);
    }
}

void MainWindow::onControlsChanged(const QList<CameraControlInfo> &controls)
{
    rebuildHardwareControlsUi(controls);

    if (m_camera && m_camera->isOpen()) {
        m_currentExpGain = V4L2Camera::computeExposureGainSettings(controls);
    } else {
        m_currentExpGain = ExposureGainSettings{};
    }

    if (m_darkCapturing && !m_currentExpGain.matchesCalibration(m_darkCaptureStartSettings)) {
        m_darkCapturing = false;
        m_processor->cancelDarkCapture();
        m_darkStatusNote = QStringLiteral("Cancelled: exposure or gain changed during capture.");
    }

    if (m_darkFrameInfo.valid && !m_currentExpGain.matchesCalibration(m_darkFrameInfo.capturedSettings)) {
        if (m_darkEnabled) {
            m_darkEnabled = false;
            m_processor->setDarkCorrectionEnabled(false);
        }
        m_darkStatusNote = QStringLiteral(
            "Disabled: exposure/gain/ISO changed or reverted to Auto since dark capture. "
            "Restore exact calibration or recapture dark frame.");
    } else if (m_darkFrameInfo.valid) {
        m_darkStatusNote.clear();
    }

    updateDarkCorrectionUi();
    updateStatusBarText();
}

bool MainWindow::lockExposureAndGain()
{
    if (!m_camera || !m_camera->isOpen()) {
        return false;
    }
    const bool fixed = m_camera->lockExposureAndGain();
    m_currentExpGain = m_camera->exposureGainSettings();
    updateDarkCorrectionUi();
    return fixed;
}

bool MainWindow::startStabilizationPick()
{
    if (ui->microscopeView->currentFrame().isNull() || ui->microscopeView->zoom() <= 1.0) {
        {
            const QSignalBlocker b(ui->pickStabBtn);
            ui->pickStabBtn->setChecked(false);
        }
        statusBar()->showMessage(
            QStringLiteral("Image stabilization requires digital zoom (> 1.0×). Zoom in first."), 4000);
        updateStabilizationUi();
        return false;
    }

    if (m_stabilizationState.points.size() >= FeatureStabilizer::kMaxFeaturePoints) {
        statusBar()->showMessage(
            QStringLiteral("Maximum of %1 stabilization feature points reached.")
                .arg(FeatureStabilizer::kMaxFeaturePoints),
            4000);
        return false;
    }

    ui->microscopeView->setStabilizationPickMode(true);
    {
        const QSignalBlocker b(ui->pickStabBtn);
        ui->pickStabBtn->setChecked(true);
    }
    updateStabilizationUi();
    return true;
}

void MainWindow::removeLastStabilizationPoint()
{
    if (m_stabilizationState.points.size() <= 1) {
        unlockStabilization();
        return;
    }
    if (m_processor) {
        m_processor->removeLastStabilizationPoint();
    }
}

void MainWindow::setStabilizationRotationEnabled(bool enabled)
{
    {
        const QSignalBlocker b(ui->stabRotationCheck);
        ui->stabRotationCheck->setChecked(enabled);
    }
    if (m_processor) {
        m_processor->setStabilizationRotationEnabled(enabled);
    }
}

void MainWindow::unlockStabilization()
{
    ui->microscopeView->setStabilizationPickMode(false);
    ui->microscopeView->clearStabilizationOverlay(true);
    {
        const QSignalBlocker b(ui->pickStabBtn);
        ui->pickStabBtn->setChecked(false);
    }
    m_stabilizationState = StabilizationState{};
    if (m_processor) {
        m_processor->unlockStabilization();
    }
    updateStabilizationUi();
    updateStatusBarText();
}

void MainWindow::onStabilizationPointPicked(const QPointF &rawImagePoint)
{
    if (m_processor) {
        m_processor->addStabilizationPoint(rawImagePoint);
    }
    if (m_stabilizationState.points.size() + 1 >= FeatureStabilizer::kMaxFeaturePoints) {
        ui->microscopeView->setStabilizationPickMode(false);
        const QSignalBlocker b(ui->pickStabBtn);
        ui->pickStabBtn->setChecked(false);
    }
    updateStabilizationUi();
}

void MainWindow::onStabilizationPickCancelled()
{
    {
        const QSignalBlocker b(ui->pickStabBtn);
        ui->pickStabBtn->setChecked(false);
    }
    updateStabilizationUi();
}

void MainWindow::onStabilizationLockFailed(const QString &reason)
{
    if (!m_stabilizationState.active) {
        ui->microscopeView->clearStabilizationOverlay(false);
    }
    ui->stabStatusLabel->setStyleSheet(QStringLiteral("color: #e06c75; font-size: 11px;"));
    ui->stabStatusLabel->setText(reason);
    statusBar()->showMessage(reason, 4000);
    updateStabilizationUi();
    updateStatusBarText();
}

void MainWindow::onStabilizationStateChanged(const StabilizationState &state)
{
    m_stabilizationState = state;
    updateStabilizationUi();
    updateStatusBarText();
}

bool MainWindow::startDarkFrameCapture(int frameCount)
{
    if (!m_camera || !m_camera->isOpen()) {
        return false;
    }
    if (ui->freezeBtn->isChecked()) {
        m_darkStatusNote = QStringLiteral("Cannot capture dark frames while live feed is frozen.");
        updateDarkCorrectionUi();
        return false;
    }
    if (m_darkCapturing) {
        return false;
    }

    m_currentExpGain = m_camera->exposureGainSettings();
    if (!m_currentExpGain.isFixed()) {
        m_darkStatusNote = QStringLiteral(
            "Fixed exposure time and gain/ISO are required before capturing a dark frame. "
            "Click \"Lock Exposure & Gain\" first.");
        statusBar()->showMessage(m_darkStatusNote, 5000);
        updateDarkCorrectionUi();
        return false;
    }

    const int count = (frameCount > 0) ? frameCount : ui->darkFrameCountSpin->value();

    m_darkCapturing = true;
    m_darkCaptureStartSettings = m_currentExpGain;
    m_darkStatusNote.clear();

    ui->darkProgressBar->setRange(0, count);
    ui->darkProgressBar->setValue(0);

    m_processor->startDarkCapture(count, m_currentExpGain);
    updateDarkCorrectionUi();
    return true;
}

void MainWindow::cancelDarkFrameCapture()
{
    if (!m_darkCapturing) {
        return;
    }
    m_darkCapturing = false;
    m_processor->cancelDarkCapture();
    updateDarkCorrectionUi();
}

void MainWindow::setDarkCorrectionEnabled(bool enabled)
{
    if (enabled) {
        m_currentExpGain = m_camera->exposureGainSettings();
        if (!m_darkFrameInfo.valid || m_darkFrameInfo.size != m_activeResolution) {
            enabled = false;
        } else if (!m_currentExpGain.matchesCalibration(m_darkFrameInfo.capturedSettings)) {
            enabled = false;
            m_darkStatusNote = QStringLiteral(
                "Cannot enable: current exposure/gain/ISO differs from captured dark frame.");
        }
    }

    m_darkEnabled = enabled;
    if (m_processor) {
        m_processor->setDarkCorrectionEnabled(enabled);
    }
    {
        const QSignalBlocker b(ui->enableDarkCheck);
        ui->enableDarkCheck->setChecked(enabled);
    }
    updateDarkCorrectionUi();
    updateStatusBarText();
}

void MainWindow::clearDarkFrame()
{
    m_darkCapturing = false;
    m_darkEnabled = false;
    m_darkFrameInfo = DarkFrameInfo{};
    m_darkStatusNote.clear();
    if (m_processor) {
        m_processor->clearDarkFrame();
    }
    {
        const QSignalBlocker b(ui->enableDarkCheck);
        ui->enableDarkCheck->setChecked(false);
    }
    updateDarkCorrectionUi();
    updateStatusBarText();
}

void MainWindow::onDarkCaptureProgress(int captured, int target)
{
    ui->darkProgressBar->setRange(0, target);
    ui->darkProgressBar->setValue(captured);
}

void MainWindow::onDarkCaptureFinished(const DarkFrameInfo &info)
{
    m_darkCapturing = false;
    m_darkFrameInfo = info;
    // Another application can change the camera without a controlsChanged signal.
    m_currentExpGain = m_camera->exposureGainSettings();

    const bool stillMatches = info.valid &&
                              info.size == m_activeResolution &&
                              m_currentExpGain.matchesCalibration(info.capturedSettings);
    m_darkEnabled = stillMatches;
    if (!stillMatches) {
        m_processor->setDarkCorrectionEnabled(false);
        m_darkStatusNote = QStringLiteral(
            "Captured dark frame invalidated because camera settings changed.");
    } else {
        m_darkStatusNote.clear();
    }

    updateDarkCorrectionUi();
    updateStatusBarText();
}

void MainWindow::onDarkCaptureCancelled(const QString &reason)
{
    m_darkCapturing = false;
    if (!reason.isEmpty()) {
        m_darkStatusNote = reason;
    }
    updateDarkCorrectionUi();
}

void MainWindow::updateStabilizationUi()
{
    const bool hasFrame = !ui->microscopeView->currentFrame().isNull();
    const bool zoomed = ui->microscopeView->zoom() > 1.0;
    const bool picking = ui->microscopeView->isStabilizationPickMode();
    const bool locked = m_stabilizationState.active;
    const int totalPts = m_stabilizationState.points.size();
    const int inlierPts = m_stabilizationState.inlierCount;
    const bool canAddMore = totalPts < FeatureStabilizer::kMaxFeaturePoints;

    ui->pickStabBtn->setEnabled(hasFrame && zoomed && canAddMore);
    {
        const QSignalBlocker b(ui->pickStabBtn);
        ui->pickStabBtn->setChecked(picking);
    }
    ui->actionAddStabilizationPoint->setEnabled(hasFrame && zoomed && canAddMore);
    ui->removeStabPointBtn->setEnabled(locked && totalPts > 0);
    ui->actionRemoveLastStabilizationPoint->setEnabled(locked && totalPts > 0);
    ui->unlockStabBtn->setEnabled(locked);
    ui->actionUnlockAllStabilization->setEnabled(locked);

    if (!hasFrame) {
        ui->stabStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        ui->stabStatusLabel->setText(QStringLiteral("Open a camera and zoom in (> 1.0×) to stabilize."));
    } else if (picking) {
        ui->stabStatusLabel->setStyleSheet(QStringLiteral("color: #61afef; font-size: 11px;"));
        ui->stabStatusLabel->setText(
            totalPts > 0
                ? QStringLiteral("Picking (%1 locked): click additional features, or Right-click / Esc to finish.")
                      .arg(totalPts)
                : QStringLiteral("Click one or more high-contrast feature points (Right-click / Esc to finish)."));
    } else if (locked) {
        if (!zoomed) {
            ui->stabStatusLabel->setStyleSheet(QStringLiteral("color: #e5c07b; font-size: 11px;"));
            ui->stabStatusLabel->setText(
                QStringLiteral("Paused at 1.00× zoom (%1 pt). Increase digital zoom (> 1.0×) to resume.")
                    .arg(totalPts));
        } else if (m_stabilizationState.trackingLost) {
            ui->stabStatusLabel->setStyleSheet(QStringLiteral("color: #e06c75; font-size: 11px;"));
            ui->stabStatusLabel->setText(
                QStringLiteral("Tracking lost on all %1 point(s) (score %2) — holding last position.")
                    .arg(totalPts)
                    .arg(m_stabilizationState.confidence, 0, 'f', 2));
        } else {
            const bool hasOutliers = (inlierPts < totalPts);
            ui->stabStatusLabel->setStyleSheet(
                hasOutliers ? QStringLiteral("color: #e5c07b; font-size: 11px;")
                            : QStringLiteral("color: #98c379; font-size: 11px;"));
            const bool rotMode = (inlierPts >= 2 && ui->stabRotationCheck->isChecked());
            const QString modeStr = rotMode ? QStringLiteral("Rigid SE(2)") : QStringLiteral("Translation");
            QString msg = QStringLiteral("%1 (%2/%3 pts) | Δ(%4, %5) px | θ %6° | RMS %7 px | Score %8")
                              .arg(modeStr)
                              .arg(inlierPts)
                              .arg(totalPts)
                              .arg(m_stabilizationState.rawShift.x(), 0, 'f', 1)
                              .arg(m_stabilizationState.rawShift.y(), 0, 'f', 1)
                              .arg(m_stabilizationState.rawRotationDeg, 0, 'f', 2)
                              .arg(m_stabilizationState.residualRmsPx, 0, 'f', 2)
                              .arg(m_stabilizationState.confidence, 0, 'f', 2);
            if (hasOutliers) {
                msg += QStringLiteral(" (outliers/occluded ignored to prevent distortion)");
            }
            ui->stabStatusLabel->setText(msg);
        }
    } else if (!zoomed) {
        ui->stabStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        ui->stabStatusLabel->setText(QStringLiteral("Requires digital zoom > 1.0×. Zoom in, then add 1–12 points (or Shift+Click)."));
    } else {
        ui->stabStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        ui->stabStatusLabel->setText(QStringLiteral("Ready: click \"Add Feature Point\" or Shift+Click multiple features."));
    }
}

void MainWindow::updateDarkCorrectionUi()
{
    const bool camOpen = m_camera && m_camera->isOpen();
    const bool frozen = ui->freezeBtn->isChecked();
    const bool fixed = camOpen && m_currentExpGain.isFixed();
    const bool hasDark = m_darkFrameInfo.valid;
    const bool calibrationMatches = hasDark &&
                                    camOpen &&
                                    m_darkFrameInfo.size == m_activeResolution &&
                                    m_currentExpGain.matchesCalibration(m_darkFrameInfo.capturedSettings);

    if (!camOpen) {
        ui->darkExpGainLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        ui->darkExpGainLabel->setText(QStringLiteral("No camera open."));
    } else {
        ui->darkExpGainLabel->setStyleSheet(
            fixed ? QStringLiteral("color: #98c379; font-size: 11px;")
                  : QStringLiteral("color: #e5c07b; font-size: 11px;"));
        ui->darkExpGainLabel->setText(m_currentExpGain.statusSummary);
    }

    ui->lockExpGainBtn->setEnabled(camOpen && !m_darkCapturing && !fixed);
    ui->actionLockExposureGain->setEnabled(camOpen && !m_darkCapturing && !fixed);
    ui->darkFrameCountSpin->setEnabled(!m_darkCapturing);
    ui->captureDarkBtn->setEnabled(camOpen && !frozen && fixed && !m_darkCapturing);
    ui->cancelDarkBtn->setVisible(m_darkCapturing);
    ui->clearDarkBtn->setEnabled(hasDark && !m_darkCapturing);
    ui->darkProgressBar->setVisible(m_darkCapturing);
    {
        const QSignalBlocker b(ui->enableDarkCheck);
        ui->enableDarkCheck->setEnabled(calibrationMatches && !m_darkCapturing);
        ui->enableDarkCheck->setChecked(m_darkEnabled && calibrationMatches);
    }

    if (m_darkCapturing) {
        ui->darkStatusLabel->setStyleSheet(QStringLiteral("color: #61afef; font-size: 11px;"));
        ui->darkStatusLabel->setText(QStringLiteral("Cover lens/light source — averaging dark frames..."));
    } else if (!m_darkStatusNote.isEmpty()) {
        ui->darkStatusLabel->setStyleSheet(QStringLiteral("color: #e06c75; font-size: 11px;"));
        ui->darkStatusLabel->setText(m_darkStatusNote);
    } else if (hasDark && calibrationMatches) {
        ui->darkStatusLabel->setStyleSheet(
            m_darkEnabled ? QStringLiteral("color: #98c379; font-size: 11px;")
                          : QStringLiteral("color: gray; font-size: 11px;"));
        ui->darkStatusLabel->setText(
            QStringLiteral("Master dark (%1 frames, %2×%3): mean %4, max %5 — %6")
                .arg(m_darkFrameInfo.frameCount)
                .arg(m_darkFrameInfo.size.width())
                .arg(m_darkFrameInfo.size.height())
                .arg(m_darkFrameInfo.meanDarkLevel, 0, 'f', 2)
                .arg(m_darkFrameInfo.maxDarkLevel, 0, 'f', 1)
                .arg(m_darkEnabled ? QStringLiteral("Active") : QStringLiteral("Bypassed")));
    } else if (camOpen && !fixed) {
        ui->darkStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        ui->darkStatusLabel->setText(
            QStringLiteral("Lock exposure and gain/ISO first, then cover the lens and capture dark frames."));
    } else if (camOpen) {
        ui->darkStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        ui->darkStatusLabel->setText(
            QStringLiteral("Exposure & gain fixed. Cover lens/sensor and click \"Capture Dark Frame\"."));
    } else {
        ui->darkStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        ui->darkStatusLabel->setText(QStringLiteral("Open a camera to calibrate dark frames."));
    }
}

void MainWindow::applyHardwareControl(uint32_t id, int value)
{
    if (m_updatingControlsUi || !m_camera->isOpen()) {
        return;
    }
    QString error;
    if (!m_camera->setControl(id, value, &error)) {
        onControlsChanged(m_camera->enumerateControls());
        statusBar()->showMessage(error, 4000);
    }
}

void MainWindow::rebuildHardwareControlsUi(const QList<CameraControlInfo> &controls)
{
    m_updatingControlsUi = true;

    auto clearFormSafely = [](QFormLayout *form) {
        while (form->rowCount() > 0) {
            QFormLayout::TakeRowResult row = form->takeRow(0);
            if (row.labelItem) {
                if (QWidget *w = row.labelItem->widget()) {
                    w->hide();
                    w->deleteLater();
                }
                delete row.labelItem;
            }
            if (row.fieldItem) {
                if (QWidget *w = row.fieldItem->widget()) {
                    w->hide();
                    w->deleteLater();
                }
                delete row.fieldItem;
            }
        }
    };

    if (controls.isEmpty()) {
        m_hwBindings.clear();
        clearFormSafely(ui->hwAutoForm);
        clearFormSafely(ui->hwManualForm);
        ui->hwEmptyLabel->setVisible(true);
        ui->autoSummaryLabel->setText(QStringLiteral("No hardware controls available."));
        {
            const QSignalBlocker b(ui->lockAutoBtn);
            ui->lockAutoBtn->setChecked(false);
        }
        {
            const QSignalBlocker b(ui->actionLockAllAuto);
            ui->actionLockAllAuto->setChecked(false);
        }
        m_updatingControlsUi = false;
        return;
    }

    ui->hwEmptyLabel->setVisible(false);

    bool schemaMatches = (controls.size() == m_hwBindings.size());
    if (schemaMatches) {
        for (int i = 0; i < controls.size(); ++i) {
            if (controls[i].id != m_hwBindings[i].id ||
                controls[i].type != m_hwBindings[i].type ||
                controls[i].isAutoControl != m_hwBindings[i].isAutoControl) {
                schemaMatches = false;
                break;
            }
        }
    }

    if (schemaMatches) {
        for (int i = 0; i < controls.size(); ++i) {
            const auto &ctrl = controls[i];
            const auto &binding = m_hwBindings[i];
            const bool disabled = ctrl.isInactive() || ctrl.isReadOnly();
            if (binding.container) {
                binding.container->setEnabled(!disabled);
            }

            if (binding.checkBox) {
                const QSignalBlocker b(binding.checkBox);
                binding.checkBox->setChecked(ctrl.currentValue != 0);
            } else if (binding.comboBox) {
                const QSignalBlocker b(binding.comboBox);
                int curIdx = 0;
                for (int j = 0; j < binding.comboBox->count(); ++j) {
                    if (binding.comboBox->itemData(j).toInt() == ctrl.currentValue) {
                        curIdx = j;
                        break;
                    }
                }
                binding.comboBox->setCurrentIndex(curIdx);
            } else if (binding.slider && binding.spinBox) {
                const QSignalBlocker sliderBlock(binding.slider);
                const QSignalBlocker spinBlock(binding.spinBox);
                binding.slider->setRange(static_cast<int>(ctrl.minValue), static_cast<int>(ctrl.maxValue));
                binding.slider->setSingleStep(static_cast<int>(ctrl.step));
                binding.spinBox->setRange(binding.slider->minimum(), binding.slider->maximum());
                binding.spinBox->setSingleStep(binding.slider->singleStep());
                binding.slider->setValue(static_cast<int>(ctrl.currentValue));
                binding.spinBox->setValue(static_cast<int>(ctrl.currentValue));
            }
        }
    } else {
        m_hwBindings.clear();
        clearFormSafely(ui->hwAutoForm);
        clearFormSafely(ui->hwManualForm);

        for (const auto &ctrl : controls) {
            QFormLayout *targetForm = ctrl.isAutoControl ? ui->hwAutoForm : ui->hwManualForm;
            QWidget *parentWidget = ui->hwControlsContainer;
            const bool disabled = ctrl.isInactive() || ctrl.isReadOnly();

            HardwareControlBinding binding;
            binding.id = ctrl.id;
            binding.type = ctrl.type;
            binding.isAutoControl = ctrl.isAutoControl;

            if (ctrl.type == V4L2_CTRL_TYPE_BOOLEAN) {
                auto *cb = new QCheckBox(parentWidget);
                cb->setChecked(ctrl.currentValue != 0);
                cb->setEnabled(!disabled);
                targetForm->addRow(ctrl.name + QStringLiteral(":"), cb);
                binding.container = cb;
                binding.checkBox = cb;

                connect(cb, &QCheckBox::toggled, this, [this, id = ctrl.id](bool checked) {
                    applyHardwareControl(id, checked ? 1 : 0);
                });
            } else if (ctrl.type == V4L2_CTRL_TYPE_MENU || ctrl.type == V4L2_CTRL_TYPE_INTEGER_MENU) {
                auto *combo = new QComboBox(parentWidget);
                int curIdx = 0;
                for (int i = 0; i < ctrl.menuItems.size(); ++i) {
                    combo->addItem(ctrl.menuItems[i].name, ctrl.menuItems[i].index);
                    if (ctrl.menuItems[i].index == ctrl.currentValue) {
                        curIdx = i;
                    }
                }
                combo->setCurrentIndex(curIdx);
                combo->setEnabled(!disabled);
                targetForm->addRow(ctrl.name + QStringLiteral(":"), combo);
                binding.container = combo;
                binding.comboBox = combo;

                connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                        [this, combo, id = ctrl.id](int idx) {
                            if (idx >= 0) {
                                applyHardwareControl(id, combo->itemData(idx).toInt());
                            }
                        });
            } else if (ctrl.type == V4L2_CTRL_TYPE_BUTTON) {
                auto *btn = new QPushButton(ctrl.name, parentWidget);
                btn->setEnabled(!disabled);
                targetForm->addRow(QString(), btn);
                binding.container = btn;
                binding.button = btn;
                connect(btn, &QPushButton::clicked, this, [this, id = ctrl.id]() {
                    applyHardwareControl(id, 1);
                });
            } else {
                auto *rowWidget = new QWidget(parentWidget);
                auto *hl = new QHBoxLayout(rowWidget);
                hl->setContentsMargins(0, 0, 0, 0);

                auto *slider = new QSlider(Qt::Horizontal, rowWidget);
                slider->setRange(static_cast<int>(ctrl.minValue), static_cast<int>(ctrl.maxValue));
                slider->setSingleStep(static_cast<int>(ctrl.step));
                slider->setValue(static_cast<int>(ctrl.currentValue));

                auto *spin = new QSpinBox(rowWidget);
                spin->setRange(static_cast<int>(ctrl.minValue), static_cast<int>(ctrl.maxValue));
                spin->setSingleStep(static_cast<int>(ctrl.step));
                spin->setValue(static_cast<int>(ctrl.currentValue));

                rowWidget->setEnabled(!disabled);
                hl->addWidget(slider, 1);
                hl->addWidget(spin);
                targetForm->addRow(ctrl.name + QStringLiteral(":"), rowWidget);
                binding.container = rowWidget;
                binding.slider = slider;
                binding.spinBox = spin;

                connect(slider, &QSlider::valueChanged, this, [this, spin, id = ctrl.id](int val) {
                    {
                        const QSignalBlocker b(spin);
                        spin->setValue(val);
                    }
                    applyHardwareControl(id, val);
                });
                connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, slider, id = ctrl.id](int val) {
                    {
                        const QSignalBlocker b(slider);
                        slider->setValue(val);
                    }
                    applyHardwareControl(id, val);
                });
            }

            m_hwBindings.append(binding);
        }
    }

    int autoCount = 0;
    int lockedCount = 0;
    QStringList autoNames;
    for (const auto &ctrl : controls) {
        if (ctrl.isAutoControl && !ctrl.isReadOnly()) {
            ++autoCount;
            if (ctrl.hasCurrentValue && ctrl.currentValue == ctrl.manualLockValue) {
                ++lockedCount;
            }
            autoNames.append(ctrl.name);
        }
    }

    const bool allLocked = (autoCount > 0 && lockedCount == autoCount);
    {
        const QSignalBlocker b(ui->lockAutoBtn);
        ui->lockAutoBtn->setChecked(allLocked);
    }
    {
        const QSignalBlocker b(ui->actionLockAllAuto);
        ui->actionLockAllAuto->setChecked(allLocked);
    }

    if (autoCount == 0) {
        ui->autoSummaryLabel->setText(QStringLiteral("No auto-mode hardware controls exposed by driver."));
    } else {
        ui->autoSummaryLabel->setText(
            QStringLiteral("Auto controls (%1/%2 locked): %3")
                .arg(lockedCount)
                .arg(autoCount)
                .arg(autoNames.join(QStringLiteral(", "))));
    }

    m_updatingControlsUi = false;
}

void MainWindow::onFilterPresetChanged(int index)
{
    Q_UNUSED(index);
    updateFilterControlsUi();
    applyCurrentFilterCommand();

    const auto &presets = GmicFilterCatalog::presets();
    const int idx = ui->filterCombo->currentIndex();
    if (idx >= 0 && idx < presets.size()) {
        if (QAction *act = m_filterMenuActions.value(presets[idx].id, nullptr)) {
            act->setChecked(true);
        }
    }
    updateStatusBarText();
}

void MainWindow::onFilterParamChanged()
{
    applyCurrentFilterCommand();
}

void MainWindow::updateFilterControlsUi()
{
    const auto &presets = GmicFilterCatalog::presets();
    const int idx = ui->filterCombo->currentIndex();
    if (idx < 0 || idx >= presets.size()) {
        return;
    }

    const GmicFilterPreset &p = presets[idx];
    ui->filterDescLabel->setText(p.description);

    auto configureParam = [](QWidget *row, QLabel *lbl, QSlider *slider, QDoubleSpinBox *spin,
                             const GmicFilterParam &param) {
        row->setVisible(param.enabled);
        if (!param.enabled) {
            return;
        }
        const QSignalBlocker b1(slider);
        const QSignalBlocker b2(spin);
        lbl->setText(param.label + QStringLiteral(":"));
        slider->setRange(qRound(param.minValue * kParamSliderScale),
                         qRound(param.maxValue * kParamSliderScale));
        slider->setSingleStep(qMax(1, qRound(param.step * kParamSliderScale)));
        slider->setValue(qRound(param.defaultValue * kParamSliderScale));

        spin->setDecimals(param.decimals);
        spin->setRange(param.minValue, param.maxValue);
        spin->setSingleStep(param.step);
        spin->setValue(param.defaultValue);
    };

    configureParam(ui->param1Row, ui->param1Label, ui->param1Slider, ui->param1Spin, p.param1);
    configureParam(ui->param2Row, ui->param2Label, ui->param2Slider, ui->param2Spin, p.param2);
    ui->customCmdRow->setVisible(p.isCustom);
}

void MainWindow::applyCurrentFilterCommand()
{
    const auto &presets = GmicFilterCatalog::presets();
    const int idx = ui->filterCombo->currentIndex();
    if (idx < 0 || idx >= presets.size()) {
        return;
    }
    const GmicFilterPreset &p = presets[idx];
    const QString cmd = GmicFilterCatalog::buildCommand(
        p,
        ui->param1Spin->value(),
        ui->param2Spin->value(),
        ui->customCmdEdit->text());
    m_processor->setGmicCommand(cmd);
}

void MainWindow::onDigitalAdjustmentChanged()
{
    DigitalAdjustments adj;
    adj.brightness = ui->brightnessSpin->value();
    adj.contrast = ui->contrastSpin->value();
    adj.hue = ui->hueSpin->value();
    m_processor->setAdjustments(adj);
}

void MainWindow::onResetAdjustments()
{
    {
        const QSignalBlocker b1(ui->brightnessSlider);
        const QSignalBlocker b2(ui->brightnessSpin);
        ui->brightnessSlider->setValue(0);
        ui->brightnessSpin->setValue(0);
    }
    {
        const QSignalBlocker b1(ui->contrastSlider);
        const QSignalBlocker b2(ui->contrastSpin);
        ui->contrastSlider->setValue(0);
        ui->contrastSpin->setValue(0);
    }
    {
        const QSignalBlocker b1(ui->hueSlider);
        const QSignalBlocker b2(ui->hueSpin);
        ui->hueSlider->setValue(0);
        ui->hueSpin->setValue(0);
    }
    onDigitalAdjustmentChanged();
}

void MainWindow::onFreezeToggled(bool frozen)
{
    if (frozen && m_darkCapturing) {
        cancelDarkFrameCapture();
    }
    m_processor->setFrozen(frozen);
    updateDarkCorrectionUi();
    updateStatusBarText();
}

void MainWindow::onRestoreDefaults()
{
    unlockStabilization();
    setStabilizationRotationEnabled(true);
    clearDarkFrame();
    ui->microscopeView->resetView();
    setGridEnabled(false);
    ui->gridModeCombo->setCurrentIndex(0);
    ui->gridSpacingSpin->setValue(64);
    ui->gridCrosshairCheck->setChecked(true);
    onResetAdjustments();
    ui->filterCombo->setCurrentIndex(0);
    if (ui->freezeBtn->isChecked()) {
        ui->freezeBtn->setChecked(false);
    }
    if (m_camera && m_camera->isOpen()) {
        m_camera->resetControlsToDefault();
    }
}

void MainWindow::updateStatusBarText()
{
    if (m_activeDevicePath.isEmpty()) {
        m_statusCameraLabel->setText(QStringLiteral("No camera active"));
        m_statusPerfLabel->setText(QStringLiteral("0.0 fps"));
    } else {
        const QString fmtStr = CameraEnumerator::fourccToString(m_activeFourcc);
        QString camText = QStringLiteral("%1 | %2 %3×%4")
                              .arg(m_activeDevicePath, fmtStr)
                              .arg(m_activeResolution.width())
                              .arg(m_activeResolution.height());
        if (ui->freezeBtn->isChecked()) {
            camText += QStringLiteral(" [FROZEN]");
        }
        if (m_stabilizationState.active && ui->microscopeView->zoom() > 1.0) {
            const int totalPts = m_stabilizationState.points.size();
            const int inlierPts = m_stabilizationState.inlierCount;
            if (totalPts > 0 && inlierPts < totalPts) {
                camText += QStringLiteral(" [STAB %1/%2pt]").arg(inlierPts).arg(totalPts);
            } else {
                camText += QStringLiteral(" [STAB %1pt]").arg(std::max(1, totalPts));
            }
        }
        if (m_darkEnabled && m_darkFrameInfo.valid) {
            camText += QStringLiteral(" [DARK]");
        }
        m_statusCameraLabel->setText(camText);
        m_statusPerfLabel->setText(QStringLiteral("%1 fps | %2 ms")
                                       .arg(m_lastCaptureFps, 0, 'f', 1)
                                       .arg(m_lastProcessMs, 0, 'f', 1));
    }

    QString flipStr;
    if (ui->microscopeView->flipHorizontal() || ui->microscopeView->flipVertical()) {
        flipStr = QStringLiteral(" %1%2")
                      .arg(ui->microscopeView->flipHorizontal() ? QStringLiteral("H") : QString())
                      .arg(ui->microscopeView->flipVertical() ? QStringLiteral("V") : QString());
    }
    m_statusViewLabel->setText(QStringLiteral("Zoom %1× | Rot %2°%3")
                                   .arg(ui->microscopeView->zoom(), 0, 'f', 2)
                                   .arg(ui->microscopeView->rotationDegrees(), 0, 'f', 1)
                                   .arg(flipStr));

    const auto &presets = GmicFilterCatalog::presets();
    const int idx = ui->filterCombo->currentIndex();
    const QString filterName = (idx >= 0 && idx < presets.size()) ? presets[idx].name : QStringLiteral("None");
    m_statusFilterLabel->setText(QStringLiteral("Filter: %1").arg(filterName));
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    const QEvent::Type t = event->type();
    if (t == QEvent::WindowDeactivate && watched == this) {
        ui->microscopeView->stopKeyboardPan();
    }
    if (t == QEvent::KeyPress || t == QEvent::KeyRelease) {
        auto *target = qobject_cast<QWidget *>(watched);
        if (!target || target->window() != this || QApplication::activePopupWidget()) {
            return false;
        }
        auto *ke = static_cast<QKeyEvent *>(event);
        // A key may be released over an editor or with a modifier held.
        if (t == QEvent::KeyRelease) {
            return ui->microscopeView->handleNavigationKeyRelease(ke->key(), ke->isAutoRepeat());
        }
        if (ke->key() == Qt::Key_Escape) {
            if (ui->microscopeView->isStabilizationPickMode()) {
                ui->microscopeView->setStabilizationPickMode(false);
                onStabilizationPickCancelled();
                return true;
            }
            if (isFullScreen()) {
                setFullScreenMode(false);
                return true;
            }
        }

        // Forward navigation from controls, but leave editors and dialogs alone.
        if (target != ui->microscopeView && !isTextInputWidget(target) &&
            !isTextInputWidget(QApplication::focusWidget()) && ke->modifiers() == Qt::NoModifier) {
            return ui->microscopeView->handleNavigationKeyPress(ke->key(), ke->isAutoRepeat());
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_camera) {
        m_camera->close();
    }
    if (m_processor) {
        m_processor->stop();
    }
    QMainWindow::closeEvent(event);
}
