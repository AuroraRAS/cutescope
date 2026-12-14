#ifndef CAMERAINFO_H
#define CAMERAINFO_H

#include <QList>
#include <QMetaType>
#include <QString>
#include <cstdint>
#include <linux/videodev2.h>

struct ResolutionInfo
{
    uint32_t width = 0;
    uint32_t height = 0;
    QList<double> fpsList;
};

struct PixelFormatInfo
{
    uint32_t fourcc = 0;
    QString fourccString;
    QString description;
    bool compressed = false;
    QList<ResolutionInfo> resolutions;
};

struct CameraControlMenuItem
{
    int32_t index = 0;
    QString name;
};

struct CameraControlInfo
{
    uint32_t id = 0;
    QString name;
    uint32_t type = 0;
    int64_t minValue = 0;
    int64_t maxValue = 0;
    int64_t step = 1;
    int64_t defaultValue = 0;
    int64_t currentValue = 0;
    uint32_t flags = 0;
    QList<CameraControlMenuItem> menuItems;
    bool isAutoControl = false;
    int32_t manualLockValue = 0;
    bool hasCurrentValue = true;

    bool isInactive() const
    {
        return (flags & V4L2_CTRL_FLAG_INACTIVE) != 0;
    }

    bool isReadOnly() const
    {
        return (flags & V4L2_CTRL_FLAG_READ_ONLY) != 0;
    }
};

struct CameraDeviceInfo
{
    QString devicePath;
    QString cardName;
    QString driverName;
    QString busInfo;
    QString vendorId;
    QString productId;
    QString serial;
    QString displayName;
    QList<PixelFormatInfo> formats;
};

struct ExposureGainSettings
{
    bool exposureFixed = false;
    bool gainIsoFixed = false;
    bool hasExposureControl = false;
    bool hasGainControl = false;
    bool hasIsoControl = false;
    bool hasAnalogueGainControl = false;
    bool hasDigitalGainControl = false;
    int64_t exposureValue = 0;
    int64_t gainValue = 0;
    int64_t isoValue = 0;
    int64_t analogueGainValue = 0;
    int64_t digitalGainValue = 0;
    QString statusSummary;

    bool isFixed() const
    {
        return exposureFixed && gainIsoFixed;
    }

    bool matchesCalibration(const ExposureGainSettings &other) const
    {
        if (!isFixed() || !other.isFixed()) {
            return false;
        }
        if (hasExposureControl != other.hasExposureControl ||
            (hasExposureControl && exposureValue != other.exposureValue)) {
            return false;
        }
        if (hasGainControl != other.hasGainControl ||
            (hasGainControl && gainValue != other.gainValue)) {
            return false;
        }
        if (hasIsoControl != other.hasIsoControl ||
            (hasIsoControl && isoValue != other.isoValue)) {
            return false;
        }
        if (hasAnalogueGainControl != other.hasAnalogueGainControl ||
            (hasAnalogueGainControl && analogueGainValue != other.analogueGainValue)) {
            return false;
        }
        if (hasDigitalGainControl != other.hasDigitalGainControl ||
            (hasDigitalGainControl && digitalGainValue != other.digitalGainValue)) {
            return false;
        }
        return true;
    }
};

Q_DECLARE_METATYPE(ResolutionInfo)
Q_DECLARE_METATYPE(PixelFormatInfo)
Q_DECLARE_METATYPE(CameraControlMenuItem)
Q_DECLARE_METATYPE(CameraControlInfo)
Q_DECLARE_METATYPE(CameraDeviceInfo)
Q_DECLARE_METATYPE(ExposureGainSettings)

#endif // CAMERAINFO_H
