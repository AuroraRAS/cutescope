#ifndef IMAGEPROCESSOR_H
#define IMAGEPROCESSOR_H

#include "camerainfo.h"

#include <QImage>
#include <QList>
#include <QMetaType>
#include <QMutex>
#include <QObject>
#include <QPointF>
#include <QSize>
#include <QString>
#include <QWaitCondition>
#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

struct DigitalAdjustments
{
    int brightness = 0; // -100 to +100
    int contrast = 0;   // -100 to +100
    int hue = 0;        // -180 to +180 degrees

    bool isIdentity() const
    {
        return brightness == 0 && contrast == 0 && hue == 0;
    }

    bool operator==(const DigitalAdjustments &other) const
    {
        return brightness == other.brightness &&
               contrast == other.contrast &&
               hue == other.hue;
    }

    bool operator!=(const DigitalAdjustments &other) const
    {
        return !(*this == other);
    }
};

struct TrackedFeaturePoint
{
    int id = 0;
    QPointF anchorPoint;
    QPointF trackedPoint;
    double confidence = 0.0;
    bool trackingLost = false;
    bool geometricInlier = true;
    int patchRadius = 16;
};

struct StabilizationState
{
    bool active = false;
    bool trackingLost = false;
    QPointF anchorPoint;
    QPointF trackedPoint;
    QPointF rawShift;
    QPointF imageCenterShift;
    double rawRotationDeg = 0.0;
    double residualRmsPx = 0.0;
    double confidence = 0.0;
    int inlierCount = 0;
    int patchRadius = 16;
    QList<TrackedFeaturePoint> points;
};

struct DarkFrameInfo
{
    bool valid = false;
    QSize size;
    int frameCount = 0;
    double meanDarkLevel = 0.0;
    double maxDarkLevel = 0.0;
    ExposureGainSettings capturedSettings;
};

Q_DECLARE_METATYPE(TrackedFeaturePoint)
Q_DECLARE_METATYPE(StabilizationState)
Q_DECLARE_METATYPE(DarkFrameInfo)

struct GmicFilterParam
{
    bool enabled = false;
    QString label;
    double minValue = 0.0;
    double maxValue = 10.0;
    double step = 0.1;
    double defaultValue = 1.0;
    int decimals = 1;
};

struct GmicFilterPreset
{
    QString id;
    QString name;
    QString category;
    QString description;
    QString commandTemplate;
    GmicFilterParam param1;
    GmicFilterParam param2;
    bool isCustom = false;
};

class GmicFilterCatalog
{
public:
    static const QList<GmicFilterPreset> &presets();
    static int indexOfId(const QString &id);
    static QString buildCommand(const GmicFilterPreset &preset,
                                double p1,
                                double p2,
                                const QString &customCommand = QString());
};

void applyDigitalAdjustments(QImage &img, const DigitalAdjustments &adj);

class FeatureStabilizer
{
public:
    static constexpr int kMaxFeaturePoints = 12;

    bool addPoint(const QImage &frame,
                  const QPointF &point,
                  QString *errorOut = nullptr,
                  int patchRadius = 16);
    bool lockPoint(const QImage &frame,
                   const QPointF &point,
                   QString *errorOut = nullptr,
                   int patchRadius = 16);
    bool removeLastPoint();
    void setRotationStabilizationEnabled(bool enabled);
    bool isRotationStabilizationEnabled() const { return m_rotationEnabled; }
    int pointCount() const { return static_cast<int>(m_features.size()); }

    StabilizationState track(const QImage &frame);
    void unlock();

    bool isActive() const { return m_state.active; }
    StabilizationState state() const { return m_state; }

private:
    struct FeatureTemplate
    {
        TrackedFeaturePoint info;
        std::vector<float> tmplFull;
        double tmplFullNorm = 0.0;
        std::vector<float> tmplCoarse;
        double tmplCoarseNorm = 0.0;
    };

    static double znccFull(const FeatureTemplate &feat, const std::vector<uint8_t> &gray, int w, int cx, int cy);
    static double znccCoarse(const FeatureTemplate &feat, const std::vector<uint8_t> &gray, int w, int cx, int cy);
    static bool searchWindow(const FeatureTemplate &feat,
                             const std::vector<uint8_t> &gray,
                             int w,
                             int h,
                             int centerX,
                             int centerY,
                             int searchRadius,
                             QPointF &outPoint,
                             double &outScore);
    bool solveWeightedKabsch(const std::vector<int> &indices,
                             bool allowRotation,
                             QPointF &outAnchorPivot,
                             QPointF &outTrackedPivot,
                             double &outRotRad,
                             double &outRmsPx) const;
    void recomputeRigidConsensus();

    StabilizationState m_state;
    QSize m_frameSize;
    std::vector<FeatureTemplate> m_features;
    int m_nextId = 1;
    bool m_rotationEnabled = true;
    bool m_hasValidTransform = false;
};

class DarkFrameCorrector
{
public:
    void beginCapture(int targetFrames, const ExposureGainSettings &settings);
    void cancelCapture();
    bool isCapturing() const { return m_capturing; }
    int capturedCount() const { return m_capturedFrames; }
    int targetCount() const { return m_targetFrames; }

    bool accumulateFrame(const QImage &rawFrame,
                         bool *finishedOut = nullptr,
                         QString *errorOut = nullptr);
    bool apply(QImage &frame) const;

    void setEnabled(bool enabled) { m_enabled = enabled; }
    bool isEnabled() const { return m_enabled; }
    void clear();

    bool hasMasterDark() const { return m_info.valid; }
    DarkFrameInfo info() const { return m_info; }
    const std::vector<float> &masterDarkData() const { return m_masterDarkFloat; }

private:
    bool m_capturing = false;
    bool m_enabled = false;
    int m_targetFrames = 30;
    int m_capturedFrames = 0;
    QSize m_captureSize;
    ExposureGainSettings m_captureSettings;
    std::vector<uint32_t> m_accum;

    DarkFrameInfo m_info;
    std::vector<float> m_masterDarkFloat;
    std::vector<uint8_t> m_masterDarkByte;
};

class GmicEngine
{
public:
    GmicEngine();
    ~GmicEngine();

    GmicEngine(const GmicEngine &) = delete;
    GmicEngine &operator=(const GmicEngine &) = delete;

    bool applyFilter(const QImage &input,
                     const QString &command,
                     QImage &output,
                     QString *errorOut = nullptr);
    void requestAbort(bool abort = true);
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

class FrameProcessorWorker : public QObject
{
    Q_OBJECT

public:
    explicit FrameProcessorWorker(QObject *parent = nullptr);
    ~FrameProcessorWorker() override;

    void start();
    void stop();

public slots:
    void submitFrame(const QImage &rawFrame);
    void setAdjustments(const DigitalAdjustments &adjustments);
    void setGmicCommand(const QString &command);
    void setFrozen(bool frozen);
    void clearFrame();

    void startDarkCapture(int targetFrames, const ExposureGainSettings &settings);
    void cancelDarkCapture();
    void setDarkCorrectionEnabled(bool enabled);
    void clearDarkFrame();

    void lockStabilizationPoint(const QPointF &rawImagePoint);
    void addStabilizationPoint(const QPointF &rawImagePoint);
    void removeLastStabilizationPoint();
    void setStabilizationRotationEnabled(bool enabled);
    void unlockStabilization();

signals:
    void frameReady(const QImage &processed,
                    double processMs,
                    const QString &errorMsg,
                    const StabilizationState &stabilization);
    void darkCaptureProgress(int captured, int target);
    void darkCaptureFinished(const DarkFrameInfo &info);
    void darkCaptureCancelled(const QString &reason);
    void stabilizationLockFailed(const QString &reason);
    void stabilizationStateChanged(const StabilizationState &state);

private:
    void workerLoop();

    GmicEngine m_gmic;
    FeatureStabilizer m_stabilizer;
    DarkFrameCorrector m_darkCorrector;

    QMutex m_mutex;
    QWaitCondition m_cond;
    std::thread m_thread;
    bool m_running = false;
    bool m_stopRequested = false;

    std::atomic<uint64_t> m_generation{0};
    QImage m_pendingRawFrame;
    QImage m_lastRawFrame;
    bool m_hasPendingFrame = false;
    bool m_reprocessRequested = false;
    bool m_frozen = false;

    QList<QPointF> m_pendingAddPoints;
    int m_pendingRemovals = 0;
    bool m_pendingUnlock = false;
    bool m_rotationStabEnabled = true;

    DigitalAdjustments m_adjustments;
    QString m_gmicCommand;
};

#endif // IMAGEPROCESSOR_H
