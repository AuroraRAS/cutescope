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
#include <QDial>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStatusBar>
#include <QTabWidget>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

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
    setWindowTitle(QStringLiteral("CuteScope Microscope"));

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

    if (m_autoStartCamera) {
        QTimer::singleShot(0, this, &MainWindow::onStartupInit);
    }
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

void MainWindow::setupUiLayout()
{
    m_view = new MicroscopeView(this);
    setCentralWidget(m_view);

    connect(m_view, &MicroscopeView::doubleClicked,
            this, &MainWindow::toggleFullScreen);
    connect(m_view, &MicroscopeView::stabilizationPointPicked,
            this, &MainWindow::onStabilizationPointPicked);
    connect(m_view, &MicroscopeView::stabilizationPickCancelled,
            this, &MainWindow::onStabilizationPickCancelled);
    connect(m_view, &MicroscopeView::zoomChanged, this, [this](double z) {
        if (m_zoomSlider && m_zoomSpin) {
            const QSignalBlocker b1(m_zoomSlider);
            const QSignalBlocker b2(m_zoomSpin);
            m_zoomSlider->setValue(qRound(z * kZoomScaleFactor));
            m_zoomSpin->setValue(z);
        }
        updateStabilizationUi();
        updateStatusBarText();
    });
    connect(m_view, &MicroscopeView::rotationChanged, this, [this](double deg) {
        if (m_rotationDial && m_rotationSpin) {
            const QSignalBlocker b1(m_rotationDial);
            const QSignalBlocker b2(m_rotationSpin);
            m_rotationDial->setValue(qRound(deg) % 360);
            m_rotationSpin->setValue(deg);
        }
        updateStatusBarText();
    });
    connect(m_view, &MicroscopeView::flipChanged, this, [this](bool fh, bool fv) {
        if (m_flipHCheck && m_flipVCheck) {
            const QSignalBlocker b1(m_flipHCheck);
            const QSignalBlocker b2(m_flipVCheck);
            m_flipHCheck->setChecked(fh);
            m_flipVCheck->setChecked(fv);
        }
        updateStatusBarText();
    });
    connect(m_view, &MicroscopeView::gridChanged, this, [this](bool enabled) {
        if (m_gridCheck) {
            const QSignalBlocker b1(m_gridCheck);
            m_gridCheck->setChecked(enabled);
        }
        if (m_gridAction) {
            const QSignalBlocker b2(m_gridAction);
            m_gridAction->setChecked(enabled);
        }
    });
}

void MainWindow::setupMenus()
{
    QMenuBar *mb = menuBar();
    mb->clear();

    // File menu
    QMenu *fileMenu = mb->addMenu(QStringLiteral("&File"));
    m_openCameraMenu = fileMenu->addMenu(QStringLiteral("&Open Camera"));
    m_cameraMenuGroup = new QActionGroup(this);
    m_cameraMenuGroup->setExclusive(true);

    m_disconnectAction = fileMenu->addAction(QStringLiteral("&Disconnect Camera"));
    m_disconnectAction->setEnabled(false);
    connect(m_disconnectAction, &QAction::triggered, this, &MainWindow::disconnectCamera);

    fileMenu->addSeparator();
    QAction *snapshotAct = fileMenu->addAction(QStringLiteral("&Save Snapshot..."));
    snapshotAct->setShortcut(QKeySequence::Save);
    connect(snapshotAct, &QAction::triggered, this, &MainWindow::onSaveSnapshot);

    fileMenu->addSeparator();
    QAction *exitAct = fileMenu->addAction(QStringLiteral("E&xit"));
    exitAct->setShortcut(QKeySequence::Quit);
    connect(exitAct, &QAction::triggered, this, &QWidget::close);

    // Camera menu
    QMenu *camMenu = mb->addMenu(QStringLiteral("&Camera"));
    QAction *formatsAct = camMenu->addAction(QStringLiteral("Output &Formats && Resolutions..."));
    connect(formatsAct, &QAction::triggered, this, &MainWindow::onShowFormatDialog);

    m_lockAutoAction = camMenu->addAction(QStringLiteral("&Lock All Auto Parameters"));
    m_lockAutoAction->setCheckable(true);
    m_lockAutoAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+L")));
    connect(m_lockAutoAction, &QAction::toggled, this, &MainWindow::lockAutoCameraParameters);

    m_lockExpGainAction = camMenu->addAction(QStringLiteral("Lock &Exposure && Gain"));
    connect(m_lockExpGainAction, &QAction::triggered, this, &MainWindow::lockExposureAndGain);

    QAction *refreshCamAct = camMenu->addAction(QStringLiteral("&Refresh Cameras"));
    refreshCamAct->setShortcut(QKeySequence(Qt::Key_F5));
    connect(refreshCamAct, &QAction::triggered, m_hotplug, &CameraHotplugMonitor::refreshNow);

    // Filters menu (categorized from GmicFilterCatalog)
    QMenu *filtersMenu = mb->addMenu(QStringLiteral("Fi&lters"));
    m_pickStabAction = filtersMenu->addAction(QStringLiteral("Add &Stabilization Point..."));
    m_pickStabAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+T")));
    connect(m_pickStabAction, &QAction::triggered, this, &MainWindow::startStabilizationPick);

    m_removeStabPointAction = filtersMenu->addAction(QStringLiteral("Remove &Last Stabilization Point"));
    connect(m_removeStabPointAction, &QAction::triggered, this, &MainWindow::removeLastStabilizationPoint);

    m_unlockStabAction = filtersMenu->addAction(QStringLiteral("&Unlock All Stabilization Points"));
    connect(m_unlockStabAction, &QAction::triggered, this, &MainWindow::unlockStabilization);
    filtersMenu->addSeparator();

    auto *filterGroup = new QActionGroup(this);
    filterGroup->setExclusive(true);

    QMap<QString, QMenu *> categoryMenus;
    const auto &presets = GmicFilterCatalog::presets();
    for (int i = 0; i < presets.size(); ++i) {
        const auto &p = presets[i];
        QMenu *targetMenu = filtersMenu;
        if (p.id != QStringLiteral("none") && p.id != QStringLiteral("custom")) {
            if (!categoryMenus.contains(p.category)) {
                categoryMenus.insert(p.category, filtersMenu->addMenu(p.category));
            }
            targetMenu = categoryMenus.value(p.category);
        } else if (p.id == QStringLiteral("custom")) {
            filtersMenu->addSeparator();
        }
        QAction *act = targetMenu->addAction(p.name);
        act->setCheckable(true);
        if (i == 0) {
            act->setChecked(true);
        }
        filterGroup->addAction(act);
        m_filterMenuActions.insert(p.id, act);
        connect(act, &QAction::triggered, this, [this, i]() {
            if (m_filterCombo) {
                m_filterCombo->setCurrentIndex(i);
            }
        });
    }

    // Window menu
    QMenu *winMenu = mb->addMenu(QStringLiteral("&Window"));
    m_gridAction = winMenu->addAction(QStringLiteral("&Grid"));
    m_gridAction->setCheckable(true);
    m_gridAction->setShortcut(QKeySequence(Qt::Key_G));
    connect(m_gridAction, &QAction::toggled, this, &MainWindow::setGridEnabled);

    m_autoResizeAction = winMenu->addAction(QStringLiteral("&Auto-Resize to Native Resolution"));
    m_autoResizeAction->setCheckable(true);
    m_autoResizeAction->setChecked(true);

    QAction *nativeResizeAct = winMenu->addAction(QStringLiteral("Resize to &Native Resolution (1:1)"));
    nativeResizeAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+1")));
    connect(nativeResizeAct, &QAction::triggered, this, [this]() {
        if (m_activeResolution.isValid()) {
            resizeToNativeResolution(m_activeResolution);
        }
    });

    winMenu->addSeparator();
    m_fullScreenAction = winMenu->addAction(QStringLiteral("&Full Screen"));
    m_fullScreenAction->setCheckable(true);
    m_fullScreenAction->setShortcut(QKeySequence(Qt::Key_F11));
    connect(m_fullScreenAction, &QAction::toggled, this, &MainWindow::setFullScreenMode);

    m_showPanelAction = winMenu->addAction(QStringLiteral("Show &Controls Panel"));
    m_showPanelAction->setCheckable(true);
    m_showPanelAction->setChecked(true);

    winMenu->addSeparator();
    QAction *restoreAct = winMenu->addAction(QStringLiteral("&Restore Defaults"));
    connect(restoreAct, &QAction::triggered, this, &MainWindow::onRestoreDefaults);
}

void MainWindow::setupControlsDock()
{
    m_controlsDock = new QDockWidget(QStringLiteral("Microscope Controls"), this);
    m_controlsDock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    m_controlsDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetClosable);
    m_controlsDock->setMinimumWidth(330);

    connect(m_controlsDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (m_showPanelAction && !isFullScreen()) {
            const QSignalBlocker b(m_showPanelAction);
            m_showPanelAction->setChecked(visible);
        }
    });
    connect(m_showPanelAction, &QAction::toggled, m_controlsDock, &QWidget::setVisible);

    m_tabWidget = new QTabWidget(m_controlsDock);

    // ================= TAB 1: View & Camera =================
    auto *viewScroll = new QScrollArea(m_tabWidget);
    viewScroll->setWidgetResizable(true);
    viewScroll->setFrameShape(QFrame::NoFrame);
    auto *viewContent = new QWidget(viewScroll);
    auto *viewLayout = new QVBoxLayout(viewContent);
    viewLayout->setSpacing(10);

    // Camera source group
    auto *camGroup = new QGroupBox(QStringLiteral("Camera Source & Format"), viewContent);
    auto *camForm = new QFormLayout(camGroup);

    auto *camRow = new QHBoxLayout();
    m_cameraCombo = new QComboBox(camGroup);
    m_cameraCombo->setPlaceholderText(QStringLiteral("Select a camera"));
    m_cameraCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_cameraCombo->setMinimumContentsLength(16);
    auto *refreshBtn = new QPushButton(QStringLiteral("Refresh"), camGroup);
    camRow->addWidget(m_cameraCombo, 1);
    camRow->addWidget(refreshBtn);
    camForm->addRow(QStringLiteral("Camera:"), camRow);

    m_formatCombo = new QComboBox(camGroup);
    camForm->addRow(QStringLiteral("Format:"), m_formatCombo);

    m_resolutionCombo = new QComboBox(camGroup);
    camForm->addRow(QStringLiteral("Resolution:"), m_resolutionCombo);

    auto *camBtnsRow = new QHBoxLayout();
    auto *nativeBtn = new QPushButton(QStringLiteral("Native 1:1"), camGroup);
    auto *allFormatsBtn = new QPushButton(QStringLiteral("All Formats..."), camGroup);
    m_freezeBtn = new QPushButton(QStringLiteral("Freeze"), camGroup);
    m_freezeBtn->setCheckable(true);
    auto *freezeShortcut = new QShortcut(QKeySequence(Qt::Key_Space), this);
    freezeShortcut->setAutoRepeat(false);
    connect(freezeShortcut, &QShortcut::activated, m_freezeBtn, &QPushButton::click);
    camBtnsRow->addWidget(nativeBtn);
    camBtnsRow->addWidget(allFormatsBtn);
    camBtnsRow->addWidget(m_freezeBtn);
    camForm->addRow(camBtnsRow);

    viewLayout->addWidget(camGroup);

    connect(m_cameraCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onCameraComboChanged);
    connect(refreshBtn, &QPushButton::clicked, m_hotplug, &CameraHotplugMonitor::refreshNow);
    connect(m_formatCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onFormatComboChanged);
    connect(m_resolutionCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onResolutionComboChanged);
    connect(nativeBtn, &QPushButton::clicked, this, [this]() {
        if (m_activeResolution.isValid()) {
            resizeToNativeResolution(m_activeResolution);
        }
    });
    connect(allFormatsBtn, &QPushButton::clicked, this, &MainWindow::onShowFormatDialog);
    connect(m_freezeBtn, &QPushButton::toggled, this, &MainWindow::onFreezeToggled);

    // Digital Zoom group
    auto *zoomGroup = new QGroupBox(QStringLiteral("Digital Zoom & Pan"), viewContent);
    auto *zoomLayout = new QVBoxLayout(zoomGroup);

    auto *zoomRow = new QHBoxLayout();
    m_zoomSlider = new QSlider(Qt::Horizontal, zoomGroup);
    m_zoomSlider->setRange(100, 2000);
    m_zoomSlider->setValue(100);
    m_zoomSpin = new QDoubleSpinBox(zoomGroup);
    m_zoomSpin->setRange(1.0, 20.0);
    m_zoomSpin->setSingleStep(0.25);
    m_zoomSpin->setDecimals(2);
    m_zoomSpin->setSuffix(QStringLiteral("×"));
    m_zoomSpin->setValue(1.0);
    zoomRow->addWidget(m_zoomSlider, 1);
    zoomRow->addWidget(m_zoomSpin);
    zoomLayout->addLayout(zoomRow);

    auto *zoomHint = new QLabel(
        QStringLiteral("Wheel: pointer zoom  |  ↑/↓: center zoom\nWASD / Drag: pan  |  Double-click: fullscreen"),
        zoomGroup);
    zoomHint->setWordWrap(true);
    zoomHint->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    zoomLayout->addWidget(zoomHint);

    auto *resetViewBtn = new QPushButton(QStringLiteral("Reset Zoom, Pan, Rotation & Flip"), zoomGroup);
    zoomLayout->addWidget(resetViewBtn);
    viewLayout->addWidget(zoomGroup);

    connect(m_zoomSlider, &QSlider::valueChanged, this, [this](int val) {
        m_view->setZoomCentered(static_cast<double>(val) / kZoomScaleFactor);
    });
    connect(m_zoomSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            m_view, &MicroscopeView::setZoomCentered);
    connect(resetViewBtn, &QPushButton::clicked, m_view, &MicroscopeView::resetView);

    // Rotation & Flip group
    auto *rotGroup = new QGroupBox(QStringLiteral("Rotation & Flip"), viewContent);
    auto *rotLayout = new QVBoxLayout(rotGroup);

    auto *rotTop = new QHBoxLayout();
    m_rotationDial = new QDial(rotGroup);
    m_rotationDial->setRange(0, 359);
    m_rotationDial->setWrapping(true);
    m_rotationDial->setNotchesVisible(true);
    m_rotationDial->setMaximumSize(84, 84);

    auto *rotRight = new QVBoxLayout();
    m_rotationSpin = new QDoubleSpinBox(rotGroup);
    m_rotationSpin->setRange(0.0, 359.9);
    m_rotationSpin->setWrapping(true);
    m_rotationSpin->setDecimals(1);
    m_rotationSpin->setSuffix(QStringLiteral("°"));
    rotRight->addWidget(m_rotationSpin);

    auto *rotQuickRow = new QHBoxLayout();
    auto *rotM90 = new QPushButton(QStringLiteral("-90°"), rotGroup);
    auto *rotP90 = new QPushButton(QStringLiteral("+90°"), rotGroup);
    auto *rot180 = new QPushButton(QStringLiteral("180°"), rotGroup);
    auto *rot0 = new QPushButton(QStringLiteral("0°"), rotGroup);
    rotQuickRow->addWidget(rotM90);
    rotQuickRow->addWidget(rotP90);
    rotQuickRow->addWidget(rot180);
    rotQuickRow->addWidget(rot0);
    rotRight->addLayout(rotQuickRow);

    rotTop->addWidget(m_rotationDial);
    rotTop->addLayout(rotRight, 1);
    rotLayout->addLayout(rotTop);

    auto *flipRow = new QHBoxLayout();
    m_flipHCheck = new QCheckBox(QStringLiteral("Flip Horizontal"), rotGroup);
    m_flipVCheck = new QCheckBox(QStringLiteral("Flip Vertical"), rotGroup);
    flipRow->addWidget(m_flipHCheck);
    flipRow->addWidget(m_flipVCheck);
    rotLayout->addLayout(flipRow);
    viewLayout->addWidget(rotGroup);

    connect(m_rotationDial, &QDial::valueChanged, this, [this](int val) {
        m_view->setRotationDegrees(static_cast<double>(val));
    });
    connect(m_rotationSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            m_view, &MicroscopeView::setRotationDegrees);
    connect(rotM90, &QPushButton::clicked, this, [this]() {
        m_view->setRotationDegrees(m_view->rotationDegrees() - 90.0);
    });
    connect(rotP90, &QPushButton::clicked, this, [this]() {
        m_view->setRotationDegrees(m_view->rotationDegrees() + 90.0);
    });
    connect(rot180, &QPushButton::clicked, this, [this]() {
        m_view->setRotationDegrees(m_view->rotationDegrees() + 180.0);
    });
    connect(rot0, &QPushButton::clicked, this, [this]() {
        m_view->setRotationDegrees(0.0);
    });
    connect(m_flipHCheck, &QCheckBox::toggled, m_view, &MicroscopeView::setFlipHorizontal);
    connect(m_flipVCheck, &QCheckBox::toggled, m_view, &MicroscopeView::setFlipVertical);

    // On-screen Grid group
    auto *gridGroup = new QGroupBox(QStringLiteral("On-Screen Grid"), viewContent);
    auto *gridForm = new QFormLayout(gridGroup);

    auto *gridChecks = new QHBoxLayout();
    m_gridCheck = new QCheckBox(QStringLiteral("Show Grid (G)"), gridGroup);
    m_gridCrosshairCheck = new QCheckBox(QStringLiteral("Crosshair"), gridGroup);
    m_gridCrosshairCheck->setChecked(true);
    gridChecks->addWidget(m_gridCheck);
    gridChecks->addWidget(m_gridCrosshairCheck);
    gridForm->addRow(gridChecks);

    m_gridModeCombo = new QComboBox(gridGroup);
    m_gridModeCombo->addItem(QStringLiteral("Screen Reticle"), static_cast<int>(MicroscopeView::GridMode::ScreenReticle));
    m_gridModeCombo->addItem(QStringLiteral("Image Pixel Grid"), static_cast<int>(MicroscopeView::GridMode::ImageGrid));
    gridForm->addRow(QStringLiteral("Mode:"), m_gridModeCombo);

    m_gridSpacingSpin = new QSpinBox(gridGroup);
    m_gridSpacingSpin->setRange(8, 512);
    m_gridSpacingSpin->setSingleStep(8);
    m_gridSpacingSpin->setSuffix(QStringLiteral(" px"));
    m_gridSpacingSpin->setValue(64);
    gridForm->addRow(QStringLiteral("Spacing:"), m_gridSpacingSpin);

    viewLayout->addWidget(gridGroup);

    // Image Stabilization group (used in conjunction with digital zoom)
    auto *stabGroup = new QGroupBox(QStringLiteral("Image Stabilization (Digital Zoom)"), viewContent);
    auto *stabLayout = new QVBoxLayout(stabGroup);

    auto *stabBtnRow = new QHBoxLayout();
    m_pickStabBtn = new QPushButton(QStringLiteral("Add Feature Point"), stabGroup);
    m_pickStabBtn->setCheckable(true);
    m_removeStabPointBtn = new QPushButton(QStringLiteral("Remove Last"), stabGroup);
    m_unlockStabBtn = new QPushButton(QStringLiteral("Unlock All"), stabGroup);
    stabBtnRow->addWidget(m_pickStabBtn, 1);
    stabBtnRow->addWidget(m_removeStabPointBtn);
    stabBtnRow->addWidget(m_unlockStabBtn);
    stabLayout->addLayout(stabBtnRow);

    auto *stabChecksRow = new QHBoxLayout();
    m_showStabMarkerCheck = new QCheckBox(QStringLiteral("Show Markers"), stabGroup);
    m_showStabMarkerCheck->setChecked(true);
    m_stabRotationCheck = new QCheckBox(QStringLiteral("Stabilize Rotation"), stabGroup);
    m_stabRotationCheck->setChecked(true);
    stabChecksRow->addWidget(m_showStabMarkerCheck);
    stabChecksRow->addWidget(m_stabRotationCheck);
    stabLayout->addLayout(stabChecksRow);

    m_stabStatusLabel = new QLabel(stabGroup);
    m_stabStatusLabel->setWordWrap(true);
    m_stabStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    stabLayout->addWidget(m_stabStatusLabel);

    viewLayout->addWidget(stabGroup);
    viewLayout->addStretch(1);

    connect(m_pickStabBtn, &QPushButton::clicked, this, [this](bool checked) {
        if (checked) {
            if (!startStabilizationPick()) {
                const QSignalBlocker b(m_pickStabBtn);
                m_pickStabBtn->setChecked(false);
            }
        } else {
            m_view->setStabilizationPickMode(false);
            updateStabilizationUi();
        }
    });
    connect(m_removeStabPointBtn, &QPushButton::clicked,
            this, &MainWindow::removeLastStabilizationPoint);
    connect(m_unlockStabBtn, &QPushButton::clicked, this, &MainWindow::unlockStabilization);
    connect(m_showStabMarkerCheck, &QCheckBox::toggled,
            m_view, &MicroscopeView::setShowStabilizationMarker);
    connect(m_stabRotationCheck, &QCheckBox::toggled,
            this, &MainWindow::setStabilizationRotationEnabled);

    connect(m_gridCheck, &QCheckBox::toggled, this, &MainWindow::setGridEnabled);
    connect(m_gridCrosshairCheck, &QCheckBox::toggled, m_view, &MicroscopeView::setGridCrosshair);
    connect(m_gridModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        const auto mode = static_cast<MicroscopeView::GridMode>(m_gridModeCombo->itemData(idx).toInt());
        m_view->setGridMode(mode);
    });
    connect(m_gridSpacingSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            m_view, &MicroscopeView::setGridSpacing);

    viewScroll->setWidget(viewContent);
    m_tabWidget->addTab(viewScroll, QStringLiteral("View && Camera"));

    // ================= TAB 2: Adjust & Filters =================
    auto *adjScroll = new QScrollArea(m_tabWidget);
    adjScroll->setWidgetResizable(true);
    adjScroll->setFrameShape(QFrame::NoFrame);
    auto *adjContent = new QWidget(adjScroll);
    auto *adjLayout = new QVBoxLayout(adjContent);
    adjLayout->setSpacing(10);

    // Dark Correction (multi-frame averaging with fixed exposure & gain/ISO)
    auto *darkGroup = new QGroupBox(QStringLiteral("Dark Correction"), adjContent);
    auto *darkLayout = new QVBoxLayout(darkGroup);

    m_darkExpGainLabel = new QLabel(darkGroup);
    m_darkExpGainLabel->setWordWrap(true);
    m_darkExpGainLabel->setStyleSheet(QStringLiteral("font-size: 11px;"));
    darkLayout->addWidget(m_darkExpGainLabel);

    auto *darkRow1 = new QHBoxLayout();
    m_lockExpGainBtn = new QPushButton(QStringLiteral("Lock Exposure && Gain"), darkGroup);
    m_darkFrameCountSpin = new QSpinBox(darkGroup);
    m_darkFrameCountSpin->setRange(4, 200);
    m_darkFrameCountSpin->setValue(30);
    m_darkFrameCountSpin->setSuffix(QStringLiteral(" frames"));
    darkRow1->addWidget(m_lockExpGainBtn, 1);
    darkRow1->addWidget(m_darkFrameCountSpin);
    darkLayout->addLayout(darkRow1);

    auto *darkRow2 = new QHBoxLayout();
    m_captureDarkBtn = new QPushButton(QStringLiteral("Capture Dark Frame"), darkGroup);
    m_cancelDarkBtn = new QPushButton(QStringLiteral("Cancel"), darkGroup);
    m_clearDarkBtn = new QPushButton(QStringLiteral("Clear"), darkGroup);
    darkRow2->addWidget(m_captureDarkBtn, 1);
    darkRow2->addWidget(m_cancelDarkBtn);
    darkRow2->addWidget(m_clearDarkBtn);
    darkLayout->addLayout(darkRow2);

    m_darkProgressBar = new QProgressBar(darkGroup);
    m_darkProgressBar->setRange(0, 30);
    m_darkProgressBar->setValue(0);
    m_darkProgressBar->setVisible(false);
    darkLayout->addWidget(m_darkProgressBar);

    m_enableDarkCheck = new QCheckBox(QStringLiteral("Enable Dark Correction"), darkGroup);
    darkLayout->addWidget(m_enableDarkCheck);

    m_darkStatusLabel = new QLabel(darkGroup);
    m_darkStatusLabel->setWordWrap(true);
    m_darkStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    darkLayout->addWidget(m_darkStatusLabel);

    adjLayout->addWidget(darkGroup);

    connect(m_lockExpGainBtn, &QPushButton::clicked, this, &MainWindow::lockExposureAndGain);
    connect(m_captureDarkBtn, &QPushButton::clicked, this, [this]() {
        startDarkFrameCapture(-1);
    });
    connect(m_cancelDarkBtn, &QPushButton::clicked, this, &MainWindow::cancelDarkFrameCapture);
    connect(m_clearDarkBtn, &QPushButton::clicked, this, &MainWindow::clearDarkFrame);
    connect(m_enableDarkCheck, &QCheckBox::toggled, this, &MainWindow::setDarkCorrectionEnabled);

    // Digital Adjustments
    auto *colorGroup = new QGroupBox(QStringLiteral("Digital Color Adjustments"), adjContent);
    auto *colorForm = new QFormLayout(colorGroup);

    auto makeAdjRow = [&](const QString &label, int minV, int maxV, const QString &suffix,
                          QSlider *&outSlider, QSpinBox *&outSpin) {
        auto *row = new QHBoxLayout();
        outSlider = new QSlider(Qt::Horizontal, colorGroup);
        outSlider->setRange(minV, maxV);
        outSlider->setValue(0);
        outSpin = new QSpinBox(colorGroup);
        outSpin->setRange(minV, maxV);
        outSpin->setValue(0);
        if (!suffix.isEmpty()) {
            outSpin->setSuffix(suffix);
        }
        row->addWidget(outSlider, 1);
        row->addWidget(outSpin);
        colorForm->addRow(label, row);

        connect(outSlider, &QSlider::valueChanged, this, [this, outSpin](int val) {
            const QSignalBlocker b(outSpin);
            outSpin->setValue(val);
            onDigitalAdjustmentChanged();
        });
        connect(outSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, outSlider](int val) {
            const QSignalBlocker b(outSlider);
            outSlider->setValue(val);
            onDigitalAdjustmentChanged();
        });
    };

    makeAdjRow(QStringLiteral("Brightness:"), -100, 100, QString(), m_brightnessSlider, m_brightnessSpin);
    makeAdjRow(QStringLiteral("Contrast:"), -100, 100, QString(), m_contrastSlider, m_contrastSpin);
    makeAdjRow(QStringLiteral("Hue:"), -180, 180, QStringLiteral("°"), m_hueSlider, m_hueSpin);

    auto *resetAdjBtn = new QPushButton(QStringLiteral("Reset Adjustments"), colorGroup);
    colorForm->addRow(resetAdjBtn);
    connect(resetAdjBtn, &QPushButton::clicked, this, &MainWindow::onResetAdjustments);
    adjLayout->addWidget(colorGroup);

    // libgmic Filters
    auto *gmicGroup = new QGroupBox(QStringLiteral("libgmic Microscopy Filters"), adjContent);
    auto *gmicLayout = new QVBoxLayout(gmicGroup);

    m_filterCombo = new QComboBox(gmicGroup);
    for (const auto &preset : GmicFilterCatalog::presets()) {
        m_filterCombo->addItem(preset.name, preset.id);
    }
    gmicLayout->addWidget(m_filterCombo);

    m_filterDescLabel = new QLabel(gmicGroup);
    m_filterDescLabel->setWordWrap(true);
    m_filterDescLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    gmicLayout->addWidget(m_filterDescLabel);

    auto makeParamRow = [&](QWidget *&rowWidget, QLabel *&lbl, QSlider *&slider, QDoubleSpinBox *&spin) {
        rowWidget = new QWidget(gmicGroup);
        auto *hl = new QHBoxLayout(rowWidget);
        hl->setContentsMargins(0, 0, 0, 0);
        lbl = new QLabel(rowWidget);
        lbl->setMinimumWidth(85);
        slider = new QSlider(Qt::Horizontal, rowWidget);
        spin = new QDoubleSpinBox(rowWidget);
        hl->addWidget(lbl);
        hl->addWidget(slider, 1);
        hl->addWidget(spin);
        gmicLayout->addWidget(rowWidget);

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

    makeParamRow(m_param1Row, m_param1Label, m_param1Slider, m_param1Spin);
    makeParamRow(m_param2Row, m_param2Label, m_param2Slider, m_param2Spin);

    m_customCmdRow = new QWidget(gmicGroup);
    auto *customLayout = new QHBoxLayout(m_customCmdRow);
    customLayout->setContentsMargins(0, 0, 0, 0);
    m_customCmdEdit = new QLineEdit(m_customCmdRow);
    m_customCmdEdit->setPlaceholderText(QStringLiteral("e.g. unsharp 2,2,0 cut 0,255"));
    auto *applyCustomBtn = new QPushButton(QStringLiteral("Apply"), m_customCmdRow);
    customLayout->addWidget(m_customCmdEdit, 1);
    customLayout->addWidget(applyCustomBtn);
    gmicLayout->addWidget(m_customCmdRow);

    m_filterStatusLabel = new QLabel(gmicGroup);
    m_filterStatusLabel->setWordWrap(true);
    m_filterStatusLabel->setStyleSheet(QStringLiteral("font-size: 11px;"));
    gmicLayout->addWidget(m_filterStatusLabel);

    adjLayout->addWidget(gmicGroup);
    adjLayout->addStretch(1);

    connect(m_filterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onFilterPresetChanged);
    connect(applyCustomBtn, &QPushButton::clicked, this, &MainWindow::applyCurrentFilterCommand);
    connect(m_customCmdEdit, &QLineEdit::returnPressed, this, &MainWindow::applyCurrentFilterCommand);

    adjScroll->setWidget(adjContent);
    m_tabWidget->addTab(adjScroll, QStringLiteral("Adjust && Filters"));

    // ================= TAB 3: Camera Controls (Hardware) =================
    auto *hwScroll = new QScrollArea(m_tabWidget);
    hwScroll->setWidgetResizable(true);
    hwScroll->setFrameShape(QFrame::NoFrame);
    auto *hwRoot = new QWidget(hwScroll);
    auto *hwLayout = new QVBoxLayout(hwRoot);
    hwLayout->setSpacing(10);

    auto *lockRow = new QHBoxLayout();
    m_lockAutoBtn = new QPushButton(QStringLiteral("Lock All Auto Parameters"), hwRoot);
    m_lockAutoBtn->setCheckable(true);
    m_resetHwBtn = new QPushButton(QStringLiteral("Reset Defaults"), hwRoot);
    lockRow->addWidget(m_lockAutoBtn, 1);
    lockRow->addWidget(m_resetHwBtn);
    hwLayout->addLayout(lockRow);

    m_autoSummaryLabel = new QLabel(QStringLiteral("No camera open."), hwRoot);
    m_autoSummaryLabel->setWordWrap(true);
    m_autoSummaryLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    hwLayout->addWidget(m_autoSummaryLabel);

    connect(m_lockAutoBtn, &QPushButton::toggled, this, &MainWindow::lockAutoCameraParameters);
    connect(m_resetHwBtn, &QPushButton::clicked, this, [this]() {
        if (m_camera && m_camera->isOpen()) {
            m_camera->resetControlsToDefault();
        }
    });

    m_hwControlsContainer = new QWidget(hwRoot);
    auto *hwContainerLayout = new QVBoxLayout(m_hwControlsContainer);
    hwContainerLayout->setContentsMargins(0, 0, 0, 0);

    auto *autoGroup = new QGroupBox(QStringLiteral("Auto Controls (Lock / Manual Override)"), m_hwControlsContainer);
    m_hwAutoForm = new QFormLayout(autoGroup);
    hwContainerLayout->addWidget(autoGroup);

    auto *manualGroup = new QGroupBox(QStringLiteral("Manual Hardware Controls"), m_hwControlsContainer);
    m_hwManualForm = new QFormLayout(manualGroup);
    hwContainerLayout->addWidget(manualGroup);

    m_hwEmptyLabel = new QLabel(QStringLiteral("Open a camera to inspect hardware V4L2 controls."), m_hwControlsContainer);
    m_hwEmptyLabel->setWordWrap(true);
    hwContainerLayout->addWidget(m_hwEmptyLabel);

    hwLayout->addWidget(m_hwControlsContainer);
    hwLayout->addStretch(1);

    hwScroll->setWidget(hwRoot);
    m_tabWidget->addTab(hwScroll, QStringLiteral("Camera Controls"));

    m_controlsDock->setWidget(m_tabWidget);
    addDockWidget(Qt::RightDockWidgetArea, m_controlsDock);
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
    if (m_openCameraMenu && m_cameraMenuGroup) {
        for (QAction *oldAct : m_cameraMenuGroup->actions()) {
            m_cameraMenuGroup->removeAction(oldAct);
        }
        m_openCameraMenu->clear();

        if (devices.isEmpty()) {
            QAction *noneAct = m_openCameraMenu->addAction(QStringLiteral("(No cameras detected)"));
            noneAct->setEnabled(false);
        } else {
            for (const auto &cam : devices) {
                QAction *act = m_openCameraMenu->addAction(cam.displayName);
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
    if (m_cameraCombo) {
        m_cameraCombo->clear();
        if (devices.isEmpty()) {
            m_cameraCombo->addItem(QStringLiteral("(No cameras detected)"), QString());
            m_cameraCombo->setEnabled(false);
        } else {
            m_cameraCombo->setEnabled(true);
            int activeIdx = -1;
            for (int i = 0; i < devices.size(); ++i) {
                m_cameraCombo->addItem(devices[i].displayName, devices[i].devicePath);
                if (devices[i].devicePath == m_activeDevicePath) {
                    activeIdx = i;
                }
            }
            m_cameraCombo->setCurrentIndex(activeIdx);
            if (activeIdx >= 0) {
                populateFormatsForCamera(devices[activeIdx]);
            } else {
                m_formatCombo->clear();
                m_resolutionCombo->clear();
            }
        }
    }

    if (devices.isEmpty()) {
        if (m_formatCombo) {
            m_formatCombo->clear();
        }
        if (m_resolutionCombo) {
            m_resolutionCombo->clear();
        }
    }

    m_updatingCombos = false;
}

void MainWindow::populateFormatsForCamera(const CameraDeviceInfo &cam)
{
    if (!m_formatCombo) {
        return;
    }
    const QSignalBlocker b(m_formatCombo);
    m_formatCombo->clear();

    int selectedIdx = 0;
    for (int i = 0; i < cam.formats.size(); ++i) {
        const auto &fmt = cam.formats[i];
        const QString label = QStringLiteral("%1 — %2").arg(fmt.fourccString, fmt.description);
        m_formatCombo->addItem(label, QVariant::fromValue(fmt.fourcc));
        if (fmt.fourcc == m_activeFourcc) {
            selectedIdx = i;
        }
    }
    if (!cam.formats.isEmpty()) {
        m_formatCombo->setCurrentIndex(selectedIdx);
        populateResolutionsForFormat(cam.formats[selectedIdx]);
    } else if (m_resolutionCombo) {
        m_resolutionCombo->clear();
    }
}

void MainWindow::populateResolutionsForFormat(const PixelFormatInfo &fmt)
{
    if (!m_resolutionCombo) {
        return;
    }
    const QSignalBlocker b(m_resolutionCombo);
    m_resolutionCombo->clear();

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
        m_resolutionCombo->addItem(label, meta);

        if (static_cast<int>(res.width) == m_activeResolution.width() &&
            static_cast<int>(res.height) == m_activeResolution.height()) {
            selectedIdx = i;
        }
    }
    if (!fmt.resolutions.isEmpty()) {
        m_resolutionCombo->setCurrentIndex(selectedIdx);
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
        m_view->setPlaceholderText(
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
    const QString devPath = m_cameraCombo->itemData(index).toString();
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
    if (m_updatingCombos || index < 0 || !m_cameraCombo) {
        return;
    }
    const QString devPath = m_cameraCombo->currentData().toString();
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
    if (m_updatingCombos || index < 0 || !m_cameraCombo || !m_formatCombo) {
        return;
    }
    const QString devPath = m_cameraCombo->currentData().toString();
    const uint32_t fourcc = m_formatCombo->currentData().toUInt();
    const QVariantMap meta = m_resolutionCombo->itemData(index).toMap();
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
        m_view->setPlaceholderText(QStringLiteral("Failed to open %1\n%2").arg(devicePath, errMsg));
        rebuildCameraSelectors(m_devices);
        return;
    }

    m_activeDevicePath = m_camera->devicePath();
    m_activeFourcc = m_camera->currentFourcc();
    m_activeResolution = m_camera->currentResolution();
    m_activeFps = m_camera->currentFps();
    m_lastCaptureFps = 0.0;
    m_currentExpGain = m_camera->exposureGainSettings();

    if (m_disconnectAction) {
        m_disconnectAction->setEnabled(true);
    }
    m_view->setPlaceholderText(QStringLiteral("Waiting for camera frames..."));
    rebuildCameraSelectors(m_devices);

    if (m_autoResizeAction && m_autoResizeAction->isChecked() && m_activeResolution.isValid()) {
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
    m_view->setFrame(QImage());
    m_view->setPlaceholderText(QStringLiteral("No camera active. Select a camera to start."));
    m_freezeBtn->setChecked(false);
    m_filterStatusLabel->clear();
    m_lastProcessMs = 0.0;
    m_lastGmicError.clear();

    m_activeDevicePath.clear();
    m_activeFourcc = 0;
    m_activeResolution = QSize();
    m_activeFps = 0.0;
    m_lastCaptureFps = 0.0;
    m_currentExpGain = ExposureGainSettings{};

    if (m_disconnectAction) {
        m_disconnectAction->setEnabled(false);
    }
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
    m_view->setFrameAndStabilization(processed, stabilization);

    if (m_filterStatusLabel) {
        if (!errorMsg.isEmpty()) {
            m_filterStatusLabel->setStyleSheet(QStringLiteral("color: #e06c75; font-size: 11px;"));
            m_filterStatusLabel->setText(QStringLiteral("G'MIC error: %1").arg(errorMsg));
        } else {
            m_filterStatusLabel->setStyleSheet(QStringLiteral("color: #98c379; font-size: 11px;"));
            m_filterStatusLabel->setText(QStringLiteral("Processing time: %1 ms").arg(processMs, 0, 'f', 1));
        }
    }
    updateStabilizationUi();
    updateStatusBarText();
}

void MainWindow::onCameraDisconnected(const QString &reason)
{
    resetCameraStream();
    m_view->setPlaceholderText(reason);
    m_hotplug->refreshNow();
}

void MainWindow::onCameraError(const QString &message)
{
    if (!m_camera->isOpen()) {
        resetCameraStream();
        rebuildCameraSelectors(m_devices);
        m_view->setPlaceholderText(message);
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
    const QImage frame = m_view->currentFrame();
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
    if (isVisible() && m_view && m_view->width() > 0 && m_view->height() > 0) {
        chrome = size() - m_view->size();
        chrome.setWidth(qMax(0, chrome.width()));
        chrome.setHeight(qMax(0, chrome.height()));
    } else if (m_controlsDock && m_controlsDock->isVisible()) {
        chrome = QSize(m_controlsDock->sizeHint().width() + 12, 56);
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
        m_dockVisibleBeforeFullScreen = m_controlsDock ? m_controlsDock->isVisible() : false;
        if (m_controlsDock) {
            m_controlsDock->hide();
        }
        menuBar()->hide();
        statusBar()->hide();
        showFullScreen();
        if (m_view) {
            m_view->setFocus();
        }
    } else {
        if (m_wasMaximizedBeforeFullScreen) {
            showMaximized();
        } else {
            showNormal();
        }
        menuBar()->show();
        statusBar()->show();
        if (m_controlsDock) {
            m_controlsDock->setVisible(m_dockVisibleBeforeFullScreen);
        }
    }

    if (m_fullScreenAction) {
        const QSignalBlocker b(m_fullScreenAction);
        m_fullScreenAction->setChecked(isFullScreen());
    }
}

void MainWindow::setGridEnabled(bool enabled)
{
    if (m_view) {
        m_view->setGridEnabled(enabled);
    }
    if (m_gridCheck) {
        const QSignalBlocker b(m_gridCheck);
        m_gridCheck->setChecked(enabled);
    }
    if (m_gridAction) {
        const QSignalBlocker b(m_gridAction);
        m_gridAction->setChecked(enabled);
    }
}

void MainWindow::lockAutoCameraParameters(bool lock)
{
    if (!m_camera || !m_camera->isOpen()) {
        if (m_lockAutoBtn) {
            const QSignalBlocker b(m_lockAutoBtn);
            m_lockAutoBtn->setChecked(false);
        }
        if (m_lockAutoAction) {
            const QSignalBlocker b(m_lockAutoAction);
            m_lockAutoAction->setChecked(false);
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
    if (!m_view || m_view->currentFrame().isNull() || m_view->zoom() <= 1.0) {
        if (m_pickStabBtn) {
            const QSignalBlocker b(m_pickStabBtn);
            m_pickStabBtn->setChecked(false);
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

    m_view->setStabilizationPickMode(true);
    if (m_pickStabBtn) {
        const QSignalBlocker b(m_pickStabBtn);
        m_pickStabBtn->setChecked(true);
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
    if (m_stabRotationCheck) {
        const QSignalBlocker b(m_stabRotationCheck);
        m_stabRotationCheck->setChecked(enabled);
    }
    if (m_processor) {
        m_processor->setStabilizationRotationEnabled(enabled);
    }
}

void MainWindow::unlockStabilization()
{
    if (m_view) {
        m_view->setStabilizationPickMode(false);
        m_view->clearStabilizationOverlay(true);
    }
    if (m_pickStabBtn) {
        const QSignalBlocker b(m_pickStabBtn);
        m_pickStabBtn->setChecked(false);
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
        if (m_view) {
            m_view->setStabilizationPickMode(false);
        }
        if (m_pickStabBtn) {
            const QSignalBlocker b(m_pickStabBtn);
            m_pickStabBtn->setChecked(false);
        }
    }
    updateStabilizationUi();
}

void MainWindow::onStabilizationPickCancelled()
{
    if (m_pickStabBtn) {
        const QSignalBlocker b(m_pickStabBtn);
        m_pickStabBtn->setChecked(false);
    }
    updateStabilizationUi();
}

void MainWindow::onStabilizationLockFailed(const QString &reason)
{
    if (!m_stabilizationState.active && m_view) {
        m_view->clearStabilizationOverlay(false);
    }
    if (m_stabStatusLabel) {
        m_stabStatusLabel->setStyleSheet(QStringLiteral("color: #e06c75; font-size: 11px;"));
        m_stabStatusLabel->setText(reason);
    }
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
    if (m_freezeBtn && m_freezeBtn->isChecked()) {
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

    const int count = (frameCount > 0)
                          ? frameCount
                          : (m_darkFrameCountSpin ? m_darkFrameCountSpin->value() : 30);

    m_darkCapturing = true;
    m_darkCaptureStartSettings = m_currentExpGain;
    m_darkStatusNote.clear();

    if (m_darkProgressBar) {
        m_darkProgressBar->setRange(0, count);
        m_darkProgressBar->setValue(0);
    }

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
    if (m_enableDarkCheck) {
        const QSignalBlocker b(m_enableDarkCheck);
        m_enableDarkCheck->setChecked(enabled);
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
    if (m_enableDarkCheck) {
        const QSignalBlocker b(m_enableDarkCheck);
        m_enableDarkCheck->setChecked(false);
    }
    updateDarkCorrectionUi();
    updateStatusBarText();
}

void MainWindow::onDarkCaptureProgress(int captured, int target)
{
    if (m_darkProgressBar) {
        m_darkProgressBar->setRange(0, target);
        m_darkProgressBar->setValue(captured);
    }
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
    const bool hasFrame = m_view && !m_view->currentFrame().isNull();
    const bool zoomed = m_view && (m_view->zoom() > 1.0);
    const bool picking = m_view && m_view->isStabilizationPickMode();
    const bool locked = m_stabilizationState.active;
    const int totalPts = m_stabilizationState.points.size();
    const int inlierPts = m_stabilizationState.inlierCount;
    const bool canAddMore = totalPts < FeatureStabilizer::kMaxFeaturePoints;

    if (m_pickStabBtn) {
        m_pickStabBtn->setEnabled(hasFrame && zoomed && canAddMore);
        const QSignalBlocker b(m_pickStabBtn);
        m_pickStabBtn->setChecked(picking);
    }
    if (m_pickStabAction) {
        m_pickStabAction->setEnabled(hasFrame && zoomed && canAddMore);
    }
    if (m_removeStabPointBtn) {
        m_removeStabPointBtn->setEnabled(locked && totalPts > 0);
    }
    if (m_removeStabPointAction) {
        m_removeStabPointAction->setEnabled(locked && totalPts > 0);
    }
    if (m_unlockStabBtn) {
        m_unlockStabBtn->setEnabled(locked);
    }
    if (m_unlockStabAction) {
        m_unlockStabAction->setEnabled(locked);
    }

    if (!m_stabStatusLabel) {
        return;
    }

    if (!hasFrame) {
        m_stabStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        m_stabStatusLabel->setText(QStringLiteral("Open a camera and zoom in (> 1.0×) to stabilize."));
    } else if (picking) {
        m_stabStatusLabel->setStyleSheet(QStringLiteral("color: #61afef; font-size: 11px;"));
        m_stabStatusLabel->setText(
            totalPts > 0
                ? QStringLiteral("Picking (%1 locked): click additional features, or Right-click / Esc to finish.")
                      .arg(totalPts)
                : QStringLiteral("Click one or more high-contrast feature points (Right-click / Esc to finish)."));
    } else if (locked) {
        if (!zoomed) {
            m_stabStatusLabel->setStyleSheet(QStringLiteral("color: #e5c07b; font-size: 11px;"));
            m_stabStatusLabel->setText(
                QStringLiteral("Paused at 1.00× zoom (%1 pt). Increase digital zoom (> 1.0×) to resume.")
                    .arg(totalPts));
        } else if (m_stabilizationState.trackingLost) {
            m_stabStatusLabel->setStyleSheet(QStringLiteral("color: #e06c75; font-size: 11px;"));
            m_stabStatusLabel->setText(
                QStringLiteral("Tracking lost on all %1 point(s) (score %2) — holding last position.")
                    .arg(totalPts)
                    .arg(m_stabilizationState.confidence, 0, 'f', 2));
        } else {
            const bool hasOutliers = (inlierPts < totalPts);
            m_stabStatusLabel->setStyleSheet(
                hasOutliers ? QStringLiteral("color: #e5c07b; font-size: 11px;")
                            : QStringLiteral("color: #98c379; font-size: 11px;"));
            const bool rotMode = (inlierPts >= 2 && m_stabRotationCheck && m_stabRotationCheck->isChecked());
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
            m_stabStatusLabel->setText(msg);
        }
    } else if (!zoomed) {
        m_stabStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        m_stabStatusLabel->setText(QStringLiteral("Requires digital zoom > 1.0×. Zoom in, then add 1–12 points (or Shift+Click)."));
    } else {
        m_stabStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        m_stabStatusLabel->setText(QStringLiteral("Ready: click \"Add Feature Point\" or Shift+Click multiple features."));
    }
}

void MainWindow::updateDarkCorrectionUi()
{
    const bool camOpen = m_camera && m_camera->isOpen();
    const bool frozen = m_freezeBtn && m_freezeBtn->isChecked();
    const bool fixed = camOpen && m_currentExpGain.isFixed();
    const bool hasDark = m_darkFrameInfo.valid;
    const bool calibrationMatches = hasDark &&
                                    camOpen &&
                                    m_darkFrameInfo.size == m_activeResolution &&
                                    m_currentExpGain.matchesCalibration(m_darkFrameInfo.capturedSettings);

    if (m_darkExpGainLabel) {
        if (!camOpen) {
            m_darkExpGainLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
            m_darkExpGainLabel->setText(QStringLiteral("No camera open."));
        } else {
            m_darkExpGainLabel->setStyleSheet(
                fixed ? QStringLiteral("color: #98c379; font-size: 11px;")
                      : QStringLiteral("color: #e5c07b; font-size: 11px;"));
            m_darkExpGainLabel->setText(m_currentExpGain.statusSummary);
        }
    }

    if (m_lockExpGainBtn) {
        m_lockExpGainBtn->setEnabled(camOpen && !m_darkCapturing && !fixed);
    }
    if (m_lockExpGainAction) {
        m_lockExpGainAction->setEnabled(camOpen && !m_darkCapturing && !fixed);
    }
    if (m_darkFrameCountSpin) {
        m_darkFrameCountSpin->setEnabled(!m_darkCapturing);
    }
    if (m_captureDarkBtn) {
        m_captureDarkBtn->setEnabled(camOpen && !frozen && fixed && !m_darkCapturing);
    }
    if (m_cancelDarkBtn) {
        m_cancelDarkBtn->setVisible(m_darkCapturing);
    }
    if (m_clearDarkBtn) {
        m_clearDarkBtn->setEnabled(hasDark && !m_darkCapturing);
    }
    if (m_darkProgressBar) {
        m_darkProgressBar->setVisible(m_darkCapturing);
    }
    if (m_enableDarkCheck) {
        const QSignalBlocker b(m_enableDarkCheck);
        m_enableDarkCheck->setEnabled(calibrationMatches && !m_darkCapturing);
        m_enableDarkCheck->setChecked(m_darkEnabled && calibrationMatches);
    }

    if (!m_darkStatusLabel) {
        return;
    }

    if (m_darkCapturing) {
        m_darkStatusLabel->setStyleSheet(QStringLiteral("color: #61afef; font-size: 11px;"));
        m_darkStatusLabel->setText(QStringLiteral("Cover lens/light source — averaging dark frames..."));
    } else if (!m_darkStatusNote.isEmpty()) {
        m_darkStatusLabel->setStyleSheet(QStringLiteral("color: #e06c75; font-size: 11px;"));
        m_darkStatusLabel->setText(m_darkStatusNote);
    } else if (hasDark && calibrationMatches) {
        m_darkStatusLabel->setStyleSheet(
            m_darkEnabled ? QStringLiteral("color: #98c379; font-size: 11px;")
                          : QStringLiteral("color: gray; font-size: 11px;"));
        m_darkStatusLabel->setText(
            QStringLiteral("Master dark (%1 frames, %2×%3): mean %4, max %5 — %6")
                .arg(m_darkFrameInfo.frameCount)
                .arg(m_darkFrameInfo.size.width())
                .arg(m_darkFrameInfo.size.height())
                .arg(m_darkFrameInfo.meanDarkLevel, 0, 'f', 2)
                .arg(m_darkFrameInfo.maxDarkLevel, 0, 'f', 1)
                .arg(m_darkEnabled ? QStringLiteral("Active") : QStringLiteral("Bypassed")));
    } else if (camOpen && !fixed) {
        m_darkStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        m_darkStatusLabel->setText(
            QStringLiteral("Lock exposure and gain/ISO first, then cover the lens and capture dark frames."));
    } else if (camOpen) {
        m_darkStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        m_darkStatusLabel->setText(
            QStringLiteral("Exposure & gain fixed. Cover lens/sensor and click \"Capture Dark Frame\"."));
    } else {
        m_darkStatusLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
        m_darkStatusLabel->setText(QStringLiteral("Open a camera to calibrate dark frames."));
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
    if (!m_hwAutoForm || !m_hwManualForm) {
        return;
    }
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
        clearFormSafely(m_hwAutoForm);
        clearFormSafely(m_hwManualForm);
        m_hwEmptyLabel->setVisible(true);
        m_autoSummaryLabel->setText(QStringLiteral("No hardware controls available."));
        if (m_lockAutoBtn) {
            const QSignalBlocker b(m_lockAutoBtn);
            m_lockAutoBtn->setChecked(false);
        }
        if (m_lockAutoAction) {
            const QSignalBlocker b(m_lockAutoAction);
            m_lockAutoAction->setChecked(false);
        }
        m_updatingControlsUi = false;
        return;
    }

    m_hwEmptyLabel->setVisible(false);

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
        clearFormSafely(m_hwAutoForm);
        clearFormSafely(m_hwManualForm);

        for (const auto &ctrl : controls) {
            QFormLayout *targetForm = ctrl.isAutoControl ? m_hwAutoForm : m_hwManualForm;
            QWidget *parentWidget = m_hwControlsContainer;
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
    if (m_lockAutoBtn) {
        const QSignalBlocker b(m_lockAutoBtn);
        m_lockAutoBtn->setChecked(allLocked);
    }
    if (m_lockAutoAction) {
        const QSignalBlocker b(m_lockAutoAction);
        m_lockAutoAction->setChecked(allLocked);
    }

    if (autoCount == 0) {
        m_autoSummaryLabel->setText(QStringLiteral("No auto-mode hardware controls exposed by driver."));
    } else {
        m_autoSummaryLabel->setText(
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
    const int idx = m_filterCombo ? m_filterCombo->currentIndex() : 0;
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
    const int idx = m_filterCombo ? m_filterCombo->currentIndex() : 0;
    if (idx < 0 || idx >= presets.size()) {
        return;
    }

    const GmicFilterPreset &p = presets[idx];
    m_filterDescLabel->setText(p.description);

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

    configureParam(m_param1Row, m_param1Label, m_param1Slider, m_param1Spin, p.param1);
    configureParam(m_param2Row, m_param2Label, m_param2Slider, m_param2Spin, p.param2);
    m_customCmdRow->setVisible(p.isCustom);
}

void MainWindow::applyCurrentFilterCommand()
{
    const auto &presets = GmicFilterCatalog::presets();
    const int idx = m_filterCombo ? m_filterCombo->currentIndex() : 0;
    if (idx < 0 || idx >= presets.size()) {
        return;
    }
    const GmicFilterPreset &p = presets[idx];
    const QString cmd = GmicFilterCatalog::buildCommand(
        p,
        m_param1Spin ? m_param1Spin->value() : p.param1.defaultValue,
        m_param2Spin ? m_param2Spin->value() : p.param2.defaultValue,
        m_customCmdEdit ? m_customCmdEdit->text() : QString());
    m_processor->setGmicCommand(cmd);
}

void MainWindow::onDigitalAdjustmentChanged()
{
    DigitalAdjustments adj;
    adj.brightness = m_brightnessSpin ? m_brightnessSpin->value() : 0;
    adj.contrast = m_contrastSpin ? m_contrastSpin->value() : 0;
    adj.hue = m_hueSpin ? m_hueSpin->value() : 0;
    m_processor->setAdjustments(adj);
}

void MainWindow::onResetAdjustments()
{
    if (m_brightnessSlider && m_brightnessSpin) {
        const QSignalBlocker b1(m_brightnessSlider);
        const QSignalBlocker b2(m_brightnessSpin);
        m_brightnessSlider->setValue(0);
        m_brightnessSpin->setValue(0);
    }
    if (m_contrastSlider && m_contrastSpin) {
        const QSignalBlocker b1(m_contrastSlider);
        const QSignalBlocker b2(m_contrastSpin);
        m_contrastSlider->setValue(0);
        m_contrastSpin->setValue(0);
    }
    if (m_hueSlider && m_hueSpin) {
        const QSignalBlocker b1(m_hueSlider);
        const QSignalBlocker b2(m_hueSpin);
        m_hueSlider->setValue(0);
        m_hueSpin->setValue(0);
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
    if (m_view) {
        m_view->resetView();
    }
    setGridEnabled(false);
    if (m_gridModeCombo) {
        m_gridModeCombo->setCurrentIndex(0);
    }
    if (m_gridSpacingSpin) {
        m_gridSpacingSpin->setValue(64);
    }
    if (m_gridCrosshairCheck) {
        m_gridCrosshairCheck->setChecked(true);
    }
    onResetAdjustments();
    if (m_filterCombo) {
        m_filterCombo->setCurrentIndex(0);
    }
    if (m_freezeBtn && m_freezeBtn->isChecked()) {
        m_freezeBtn->setChecked(false);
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
        if (m_freezeBtn && m_freezeBtn->isChecked()) {
            camText += QStringLiteral(" [FROZEN]");
        }
        if (m_stabilizationState.active && m_view && m_view->zoom() > 1.0) {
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
    if (m_view->flipHorizontal() || m_view->flipVertical()) {
        flipStr = QStringLiteral(" %1%2")
                      .arg(m_view->flipHorizontal() ? QStringLiteral("H") : QString())
                      .arg(m_view->flipVertical() ? QStringLiteral("V") : QString());
    }
    m_statusViewLabel->setText(QStringLiteral("Zoom %1× | Rot %2°%3")
                                   .arg(m_view->zoom(), 0, 'f', 2)
                                   .arg(m_view->rotationDegrees(), 0, 'f', 1)
                                   .arg(flipStr));

    const auto &presets = GmicFilterCatalog::presets();
    const int idx = m_filterCombo ? m_filterCombo->currentIndex() : 0;
    const QString filterName = (idx >= 0 && idx < presets.size()) ? presets[idx].name : QStringLiteral("None");
    m_statusFilterLabel->setText(QStringLiteral("Filter: %1").arg(filterName));
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    const QEvent::Type t = event->type();
    if (t == QEvent::WindowDeactivate && watched == this) {
        m_view->stopKeyboardPan();
    }
    if (t == QEvent::KeyPress || t == QEvent::KeyRelease) {
        auto *target = qobject_cast<QWidget *>(watched);
        if (!target || target->window() != this || QApplication::activePopupWidget()) {
            return false;
        }
        auto *ke = static_cast<QKeyEvent *>(event);
        // A key may be released over an editor or with a modifier held.
        if (t == QEvent::KeyRelease) {
            return m_view->handleNavigationKeyRelease(ke->key(), ke->isAutoRepeat());
        }
        if (ke->key() == Qt::Key_Escape) {
            if (m_view && m_view->isStabilizationPickMode()) {
                m_view->setStabilizationPickMode(false);
                onStabilizationPickCancelled();
                return true;
            }
            if (isFullScreen()) {
                setFullScreenMode(false);
                return true;
            }
        }

        // Forward navigation from controls, but leave editors and dialogs alone.
        if (target != m_view && !isTextInputWidget(target) &&
            !isTextInputWidget(QApplication::focusWidget()) && ke->modifiers() == Qt::NoModifier) {
            return m_view->handleNavigationKeyPress(ke->key(), ke->isAutoRepeat());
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
