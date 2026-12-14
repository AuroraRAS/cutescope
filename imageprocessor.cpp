#include "imageprocessor.h"

#include <QElapsedTimer>
#include <QLineF>
#include <QLocale>
#include <QMutexLocker>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <gmic.h>
#include <utility>

namespace {

inline uint8_t clampByte(int val)
{
    return static_cast<uint8_t>(val < 0 ? 0 : (val > 255 ? 255 : val));
}

inline uint8_t clampFloatToByte(float val)
{
    if (!(val > 0.0f)) { // Includes NaN from custom filter expressions.
        return 0;
    }
    if (val >= 255.0f) {
        return 255;
    }
    return static_cast<uint8_t>(val + 0.5f);
}

inline QPointF rotateVec(const QPointF &v, double rad)
{
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    return QPointF(c * v.x() - s * v.y(), s * v.x() + c * v.y());
}

inline QPointF computeImageCenterShift(const QPointF &anchorPivot,
                                       const QPointF &trackedPivot,
                                       double rotRad,
                                       const QSize &frameSize)
{
    const QPointF center(static_cast<double>(frameSize.width()) * 0.5,
                         static_cast<double>(frameSize.height()) * 0.5);
    return rotateVec(trackedPivot - center, -rotRad) - (anchorPivot - center);
}

void imageToGrayscale(const QImage &img, std::vector<uint8_t> &gray)
{
    const QImage rgb = (img.format() == QImage::Format_RGB888)
                           ? img
                           : img.convertToFormat(QImage::Format_RGB888);
    const int w = rgb.width();
    const int h = rgb.height();
    gray.resize(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        const uint8_t *src = rgb.constScanLine(y);
        uint8_t *dst = gray.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            dst[x] = static_cast<uint8_t>((77 * src[0] + 150 * src[1] + 29 * src[2]) >> 8);
            src += 3;
        }
    }
}

} // namespace

const QList<GmicFilterPreset> &GmicFilterCatalog::presets()
{
    static const QList<GmicFilterPreset> list = {
        {
            QStringLiteral("none"),
            QStringLiteral("None (Raw)"),
            QStringLiteral("None"),
            QStringLiteral("Bypass G'MIC filtering and display the raw camera feed."),
            QString(),
            {}, {}, false
        },
        {
            QStringLiteral("unsharp"),
            QStringLiteral("Edge Enhancement (Unsharp Mask)"),
            QStringLiteral("Sharpen"),
            QStringLiteral("Enhances fine specimen edges and micro-textures via unsharp masking."),
            QStringLiteral("unsharp %1,%2,0 cut 0,255"),
            {true, QStringLiteral("Radius"), 0.5, 6.0, 0.25, 2.0, 2},
            {true, QStringLiteral("Amount"), 0.5, 5.0, 0.25, 2.0, 2},
            false
        },
        {
            QStringLiteral("shock"),
            QStringLiteral("Shock Filter Sharpening (PDE)"),
            QStringLiteral("Sharpen"),
            QStringLiteral("Non-linear PDE shock sharpening that crisps edges without ringing."),
            QStringLiteral("sharpen %1,1,0.5,1 cut 0,255"),
            {true, QStringLiteral("Amplitude"), 20.0, 300.0, 10.0, 120.0, 0},
            {},
            false
        },
        {
            QStringLiteral("laplacian"),
            QStringLiteral("Laplacian Detail Boost"),
            QStringLiteral("Sharpen"),
            QStringLiteral("Adds negative discrete Laplacian response to accentuate fine boundaries."),
            QStringLiteral("+laplacian mul. -%1 add cut 0,255"),
            {true, QStringLiteral("Strength"), 0.1, 1.5, 0.05, 0.35, 2},
            {},
            false
        },
        {
            QStringLiteral("deconv_rl"),
            QStringLiteral("Richardson-Lucy Deconvolution"),
            QStringLiteral("Deconvolution"),
            QStringLiteral("Iterative optical PSF deblurring for slightly out-of-focus specimens."),
            QStringLiteral("deblur_richardsonlucy %1,%2,0 cut 0,255"),
            {true, QStringLiteral("PSF Sigma"), 0.5, 3.0, 0.1, 1.2, 1},
            {true, QStringLiteral("Iterations"), 2.0, 20.0, 1.0, 6.0, 0},
            false
        },
        {
            QStringLiteral("local_contrast"),
            QStringLiteral("Local Adaptive Contrast (CLAHE-like)"),
            QStringLiteral("Contrast"),
            QStringLiteral("Normalizes contrast locally to reveal low-contrast cellular or surface details."),
            QStringLiteral("normalize_local %1,%2,4%,2%,1,0,255"),
            {true, QStringLiteral("Amplitude"), 1.0, 10.0, 0.5, 3.0, 1},
            {true, QStringLiteral("Radius"), 8.0, 64.0, 2.0, 16.0, 0},
            false
        },
        {
            QStringLiteral("hist_eq"),
            QStringLiteral("Histogram Equalization (Luminance)"),
            QStringLiteral("Contrast"),
            QStringLiteral("Equalizes luminance histogram in YCbCr while preserving sample hue."),
            QStringLiteral("rgb2ycbcr sh 0 equalize. 256,0,255 rm. ycbcr2rgb cut 0,255"),
            {}, {}, false
        },
        {
            QStringLiteral("flat_field"),
            QStringLiteral("Illumination Flattening (Shading Correction)"),
            QStringLiteral("Illumination"),
            QStringLiteral("Divides out slow uneven vignetting/illumination gradients across the field."),
            QStringLiteral("+blur %1 max. 1 div mul 128 cut 0,255"),
            {true, QStringLiteral("Bg Radius"), 10.0, 100.0, 5.0, 30.0, 0},
            {},
            false
        },
        {
            QStringLiteral("retinex"),
            QStringLiteral("Multi-Scale Retinex"),
            QStringLiteral("Illumination"),
            QStringLiteral("Compresses dynamic range and improves color consistency under uneven lighting."),
            QStringLiteral("retinex 1,hsv,1,1,2,10,50 n 0,255"),
            {}, {}, false
        },
        {
            QStringLiteral("guided"),
            QStringLiteral("Guided Edge-Preserving Denoise"),
            QStringLiteral("Denoise"),
            QStringLiteral("Suppresses sensor noise while keeping specimen edges sharp."),
            QStringLiteral("guided %1,%2 cut 0,255"),
            {true, QStringLiteral("Radius"), 1.0, 10.0, 1.0, 3.0, 0},
            {true, QStringLiteral("Smoothness"), 50.0, 2000.0, 50.0, 400.0, 0},
            false
        },
        {
            QStringLiteral("bilateral"),
            QStringLiteral("Bilateral Denoise"),
            QStringLiteral("Denoise"),
            QStringLiteral("Anisotropic spatial + range smoothing for low-light microscopy frames."),
            QStringLiteral("bilateral %1,%2 cut 0,255"),
            {true, QStringLiteral("Spatial Sigma"), 1.0, 10.0, 0.5, 4.0, 1},
            {true, QStringLiteral("Range Sigma"), 5.0, 50.0, 1.0, 15.0, 0},
            false
        },
        {
            QStringLiteral("median"),
            QStringLiteral("Median Filter (Hot-Pixel Removal)"),
            QStringLiteral("Denoise"),
            QStringLiteral("Removes impulse/hot-pixel speckle noise without blurring step edges."),
            QStringLiteral("median %1 cut 0,255"),
            {true, QStringLiteral("Kernel Size"), 3.0, 9.0, 2.0, 3.0, 0},
            {},
            false
        },
        {
            QStringLiteral("gradient_norm"),
            QStringLiteral("Sobel Gradient Magnitude"),
            QStringLiteral("Edges"),
            QStringLiteral("Highlights structural boundaries and phase transitions via Sobel gradient norm."),
            QStringLiteral("luminance gradient_norm 2 n 0,255 to_rgb"),
            {}, {}, false
        },
        {
            QStringLiteral("canny"),
            QStringLiteral("Canny Edge Detector"),
            QStringLiteral("Edges"),
            QStringLiteral("Extracts thin clean contours for geometric inspection and metrology."),
            QStringLiteral("luminance canny %1,0.05,0.15 mul 255 cut 0,255 to_rgb"),
            {true, QStringLiteral("Sigma"), 0.5, 4.0, 0.25, 1.0, 2},
            {},
            false
        },
        {
            QStringLiteral("dog"),
            QStringLiteral("Difference of Gaussians (DoG)"),
            QStringLiteral("Features"),
            QStringLiteral("Band-pass feature detector isolating organelles, grains, or pores at target scale."),
            // G'MIC 4.0.3 leaks per-thread interpreters in the parallel dog
            // command. Perform the same two blurs sequentially.
            QStringLiteral("luminance +blur %2 blur[0] %1 sub abs n 0,255 to_rgb"),
            {true, QStringLiteral("Sigma 1"), 0.5, 5.0, 0.25, 1.0, 2},
            {true, QStringLiteral("Sigma 2"), 1.0, 12.0, 0.5, 3.0, 1},
            false
        },
        {
            QStringLiteral("dic_relief"),
            QStringLiteral("DIC Directional Relief Shading"),
            QStringLiteral("Relief"),
            QStringLiteral("Simulates differential interference contrast (embossed slope relief)."),
            QStringLiteral("luminance gradient xy,2 add n 0,255 to_rgb"),
            {}, {}, false
        },
        {
            QStringLiteral("white_tophat"),
            QStringLiteral("White Top-Hat (Bright Particles)"),
            QStringLiteral("Morphology"),
            QStringLiteral("Extracts small bright features on uneven bright/dark backgrounds."),
            QStringLiteral("+opening_circ %1 sub n 0,255"),
            {true, QStringLiteral("Disk Size"), 3.0, 25.0, 2.0, 9.0, 0},
            {},
            false
        },
        {
            QStringLiteral("black_tophat"),
            QStringLiteral("Black Top-Hat (Dark Pores/Cracks)"),
            QStringLiteral("Morphology"),
            QStringLiteral("Isolates dark pits, fissures, and stained structures on bright backgrounds."),
            QStringLiteral("+closing_circ %1 rv sub n 0,255"),
            {true, QStringLiteral("Disk Size"), 3.0, 25.0, 2.0, 9.0, 0},
            {},
            false
        },
        {
            QStringLiteral("otsu"),
            QStringLiteral("Otsu Auto-Threshold Segmentation"),
            QStringLiteral("Segmentation"),
            QStringLiteral("Binarizes foreground specimens from background using optimal Otsu thresholding."),
            QStringLiteral("luminance otsu 256 n 0,255 to_rgb"),
            {}, {}, false
        },
        {
            QStringLiteral("false_thermal"),
            QStringLiteral("False Color: Thermal LUT"),
            QStringLiteral("False Color"),
            QStringLiteral("Maps specimen intensity to a high-visibility Thermal colormap."),
            QStringLiteral("luminance n 0,255 map thermal"),
            {}, {}, false
        },
        {
            QStringLiteral("false_parula"),
            QStringLiteral("False Color: Parula Scientific LUT"),
            QStringLiteral("False Color"),
            QStringLiteral("Maps intensity to the perceptually uniform Parula scientific LUT."),
            QStringLiteral("luminance n 0,255 map parula"),
            {}, {}, false
        },
        {
            QStringLiteral("false_jet"),
            QStringLiteral("False Color: Jet LUT"),
            QStringLiteral("False Color"),
            QStringLiteral("Maps intensity to classic high-contrast Jet pseudo-color."),
            QStringLiteral("luminance n 0,255 map jet"),
            {}, {}, false
        },
        {
            QStringLiteral("invert"),
            QStringLiteral("Negative / Polarity Invert"),
            QStringLiteral("Polarity"),
            QStringLiteral("Inverts image intensities (brightfield <-> darkfield polarity view)."),
            QStringLiteral("negate 255 cut 0,255"),
            {}, {}, false
        },
        {
            QStringLiteral("custom"),
            QStringLiteral("Custom G'MIC Pipeline..."),
            QStringLiteral("Custom"),
            QStringLiteral("Execute any custom G'MIC filter expression on the live stream."),
            QString(),
            {}, {}, true
        }
    };
    return list;
}

int GmicFilterCatalog::indexOfId(const QString &id)
{
    const auto &list = presets();
    for (int i = 0; i < list.size(); ++i) {
        if (list[i].id == id) {
            return i;
        }
    }
    return 0;
}

QString GmicFilterCatalog::buildCommand(const GmicFilterPreset &preset,
                                        double p1,
                                        double p2,
                                        const QString &customCommand)
{
    if (preset.isCustom) {
        return customCommand.trimmed();
    }
    if (preset.commandTemplate.isEmpty()) {
        return QString();
    }

    const QLocale cLoc = QLocale::c();
    auto fmt = [&](double v, int decimals) -> QString {
        return cLoc.toString(v, 'f', decimals);
    };

    if (preset.param1.enabled && preset.param2.enabled) {
        return preset.commandTemplate.arg(fmt(p1, preset.param1.decimals),
                                          fmt(p2, preset.param2.decimals));
    }
    if (preset.param1.enabled) {
        return preset.commandTemplate.arg(fmt(p1, preset.param1.decimals));
    }
    return preset.commandTemplate;
}

void applyDigitalAdjustments(QImage &img, const DigitalAdjustments &adj)
{
    if (img.isNull() || adj.isIdentity()) {
        return;
    }

    if (img.format() != QImage::Format_RGB888) {
        img = img.convertToFormat(QImage::Format_RGB888);
    }

    const double contrastFactor = (adj.contrast >= 0)
                                      ? (1.0 + static_cast<double>(adj.contrast) * 0.03)
                                      : (1.0 + static_cast<double>(adj.contrast) * 0.01);
    const double brightnessOffset = static_cast<double>(adj.brightness) * 2.55;

    const double phi = qDegreesToRadians(static_cast<double>(adj.hue));
    const double u = std::cos(phi);
    const double w = std::sin(phi);
    const double k = (1.0 - u) / 3.0;
    const double s = w / std::sqrt(3.0);

    // Rodrigues rotation matrix around the RGB luminance axis (1/sqrt(3), 1/sqrt(3), 1/sqrt(3))
    const double r00 = (u + k) * contrastFactor;
    const double r01 = (k - s) * contrastFactor;
    const double r02 = (k + s) * contrastFactor;

    const double r10 = (k + s) * contrastFactor;
    const double r11 = (u + k) * contrastFactor;
    const double r12 = (k - s) * contrastFactor;

    const double r20 = (k - s) * contrastFactor;
    const double r21 = (k + s) * contrastFactor;
    const double r22 = (u + k) * contrastFactor;

    constexpr int kShift = 10;
    constexpr double kScale = static_cast<double>(1 << kShift);

    const int m00 = qRound(r00 * kScale);
    const int m01 = qRound(r01 * kScale);
    const int m02 = qRound(r02 * kScale);

    const int m10 = qRound(r10 * kScale);
    const int m11 = qRound(r11 * kScale);
    const int m12 = qRound(r12 * kScale);

    const int m20 = qRound(r20 * kScale);
    const int m21 = qRound(r21 * kScale);
    const int m22 = qRound(r22 * kScale);

    const int bias = qRound((128.0 * (1.0 - contrastFactor) + brightnessOffset) * kScale) + (1 << (kShift - 1));

    const int width = img.width();
    const int height = img.height();

    for (int y = 0; y < height; ++y) {
        uint8_t *row = img.scanLine(y);
        for (int x = 0; x < width; ++x) {
            const int r = row[0];
            const int g = row[1];
            const int b = row[2];

            const int nr = (m00 * r + m01 * g + m02 * b + bias) >> kShift;
            const int ng = (m10 * r + m11 * g + m12 * b + bias) >> kShift;
            const int nb = (m20 * r + m21 * g + m22 * b + bias) >> kShift;

            row[0] = clampByte(nr);
            row[1] = clampByte(ng);
            row[2] = clampByte(nb);
            row += 3;
        }
    }
}

struct GmicEngine::Impl
{
    std::unique_ptr<gmic> interpreter;
    bool abortFlag = false;
    QMutex mutex;

    void ensureInitialized()
    {
        if (!interpreter) {
            interpreter = std::make_unique<gmic>("", nullptr, true, nullptr, &abortFlag, 0.0f);
        }
    }
};

GmicEngine::GmicEngine()
    : m_impl(std::make_unique<Impl>())
{
}

GmicEngine::~GmicEngine() = default;

void GmicEngine::requestAbort(bool abort)
{
    // libgmic requires a bool* for cooperative cancellation.
    __atomic_store_n(&m_impl->abortFlag, abort, __ATOMIC_RELAXED);
}

void GmicEngine::reset()
{
    QMutexLocker locker(&m_impl->mutex);
    m_impl->interpreter.reset();
    requestAbort(false);
}

bool GmicEngine::applyFilter(const QImage &input,
                             const QString &command,
                             QImage &output,
                             QString *errorOut)
{
    if (input.isNull()) {
        if (errorOut) {
            *errorOut = QStringLiteral("Input image is null.");
        }
        return false;
    }

    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty()) {
        output = (input.format() == QImage::Format_RGB888)
                     ? input
                     : input.convertToFormat(QImage::Format_RGB888);
        return true;
    }

    const QImage rgb = (input.format() == QImage::Format_RGB888)
                           ? input
                           : input.convertToFormat(QImage::Format_RGB888);

    const unsigned int w = static_cast<unsigned int>(rgb.width());
    const unsigned int h = static_cast<unsigned int>(rgb.height());
    const size_t planeSize = static_cast<size_t>(w) * h;

    QMutexLocker locker(&m_impl->mutex);

    try {
        m_impl->ensureInitialized();

        gmic_list<float> images;
        gmic_list<char> names;
        images.assign(1);
        names.assign(1);
        names(0)._width = 6;
        names(0)._height = 1;
        names(0)._depth = 1;
        names(0)._spectrum = 1;
        names(0)._is_shared = false;
        names(0)._data = new char[6];
        std::strcpy(names(0)._data, "frame");

        gmic_image<float> &gImg = images(0);
        gImg.assign(w, h, 1, 3);
        float *dstR = gImg._data;
        float *dstG = dstR + planeSize;
        float *dstB = dstG + planeSize;

        for (unsigned int y = 0; y < h; ++y) {
            const uint8_t *src = rgb.constScanLine(static_cast<int>(y));
            const size_t rowOff = static_cast<size_t>(y) * w;
            for (unsigned int x = 0; x < w; ++x) {
                dstR[rowOff + x] = static_cast<float>(src[0]);
                dstG[rowOff + x] = static_cast<float>(src[1]);
                dstB[rowOff + x] = static_cast<float>(src[2]);
                src += 3;
            }
        }

        const QByteArray cmdBytes = trimmed.toUtf8();
        if (__atomic_load_n(&m_impl->abortFlag, __ATOMIC_RELAXED)) {
            if (errorOut) {
                *errorOut = QStringLiteral("G'MIC processing cancelled.");
            }
            return false;
        }
        m_impl->interpreter->run(cmdBytes.constData(), images, names);

        if (images._width == 0 || images(0)._width == 0 || images(0)._height == 0 || !images(0)._data) {
            if (errorOut) {
                *errorOut = QStringLiteral("G'MIC command produced no output image.");
            }
            return false;
        }

        const gmic_image<float> &res = images(0);
        const unsigned int ow = res._width;
        const unsigned int oh = res._height;
        const unsigned int oc = res._spectrum;
        const size_t outPlane = static_cast<size_t>(ow) * oh * res._depth;

        const float *srcR = res._data;
        const float *srcG = (oc >= 3) ? (srcR + outPlane) : srcR;
        const float *srcB = (oc >= 3) ? (srcR + 2 * outPlane) : srcR;

        QImage outImg(static_cast<int>(ow), static_cast<int>(oh), QImage::Format_RGB888);
        if (outImg.isNull()) {
            if (errorOut) {
                *errorOut = QStringLiteral("Cannot allocate G'MIC output image.");
            }
            return false;
        }
        for (unsigned int y = 0; y < oh; ++y) {
            uint8_t *dst = outImg.scanLine(static_cast<int>(y));
            const size_t rowOff = static_cast<size_t>(y) * ow;
            for (unsigned int x = 0; x < ow; ++x) {
                dst[0] = clampFloatToByte(srcR[rowOff + x]);
                dst[1] = clampFloatToByte(srcG[rowOff + x]);
                dst[2] = clampFloatToByte(srcB[rowOff + x]);
                dst += 3;
            }
        }

        output = std::move(outImg);
        return true;
    } catch (const gmic_exception &ex) {
        if (errorOut) {
            *errorOut = QString::fromUtf8(ex.what());
        }
        m_impl->interpreter.reset();
        return false;
    } catch (const std::exception &ex) {
        if (errorOut) {
            *errorOut = QString::fromUtf8(ex.what());
        }
        m_impl->interpreter.reset();
        return false;
    }
}

bool FeatureStabilizer::lockPoint(const QImage &frame,
                                  const QPointF &point,
                                  QString *errorOut,
                                  int patchRadius)
{
    unlock();
    return addPoint(frame, point, errorOut, patchRadius);
}

bool FeatureStabilizer::addPoint(const QImage &frame,
                                 const QPointF &point,
                                 QString *errorOut,
                                 int patchRadius)
{
    if (frame.isNull() || frame.width() < 24 || frame.height() < 24) {
        if (errorOut) {
            *errorOut = QStringLiteral("Frame is too small to select a stabilization feature.");
        }
        return false;
    }

    if (static_cast<int>(m_features.size()) >= kMaxFeaturePoints) {
        if (errorOut) {
            *errorOut = QStringLiteral("Maximum of %1 stabilization feature points reached.")
                            .arg(kMaxFeaturePoints);
        }
        return false;
    }

    if (!m_features.empty() && frame.size() != m_frameSize) {
        if (errorOut) {
            *errorOut = QStringLiteral("Frame resolution changed; unlock stabilization before adding points.");
        }
        return false;
    }

    const int w = frame.width();
    const int h = frame.height();
    const int r = std::min(patchRadius, std::min(w, h) / 6);
    if (r < 4) {
        if (errorOut) {
            *errorOut = QStringLiteral("Frame resolution is too small for feature tracking.");
        }
        return false;
    }

    const int cx = std::clamp(qRound(point.x()), r, w - 1 - r);
    const int cy = std::clamp(qRound(point.y()), r, h - 1 - r);
    const QPointF currentPt(cx, cy);

    for (const auto &existing : m_features) {
        if (QLineF(existing.info.trackedPoint, currentPt).length() < 12.0) {
            if (errorOut) {
                *errorOut = QStringLiteral("Select a distinct feature at least 12 px away from existing points.");
            }
            return false;
        }
    }

    std::vector<uint8_t> gray;
    imageToGrayscale(frame, gray);

    const int side = 2 * r + 1;
    const size_t fullCount = static_cast<size_t>(side) * side;

    std::vector<float> tmplFull(fullCount);
    double sumFull = 0.0;
    size_t idx = 0;
    for (int dy = -r; dy <= r; ++dy) {
        const uint8_t *row = gray.data() + static_cast<size_t>(cy + dy) * w;
        for (int dx = -r; dx <= r; ++dx) {
            const float val = static_cast<float>(row[cx + dx]);
            tmplFull[idx++] = val;
            sumFull += val;
        }
    }

    const float meanFull = static_cast<float>(sumFull / static_cast<double>(fullCount));
    double normSqFull = 0.0;
    for (float &v : tmplFull) {
        v -= meanFull;
        normSqFull += static_cast<double>(v) * v;
    }
    const double normFull = std::sqrt(normSqFull);
    if (normFull < 1e-3) {
        if (errorOut) {
            *errorOut = QStringLiteral("Selected region has too little contrast/texture to track. Choose a sharper feature.");
        }
        return false;
    }

    std::vector<float> tmplCoarse;
    tmplCoarse.reserve((side / 2 + 1) * (side / 2 + 1));
    double sumCoarse = 0.0;
    for (int dy = -r; dy <= r; dy += 2) {
        const uint8_t *row = gray.data() + static_cast<size_t>(cy + dy) * w;
        for (int dx = -r; dx <= r; dx += 2) {
            const float val = static_cast<float>(row[cx + dx]);
            tmplCoarse.push_back(val);
            sumCoarse += val;
        }
    }
    const float meanCoarse = static_cast<float>(sumCoarse / static_cast<double>(tmplCoarse.size()));
    double normSqCoarse = 0.0;
    for (float &v : tmplCoarse) {
        v -= meanCoarse;
        normSqCoarse += static_cast<double>(v) * v;
    }
    const double normCoarse = std::sqrt(normSqCoarse);
    if (normCoarse < 1e-3) {
        if (errorOut) {
            *errorOut = QStringLiteral("Selected region has too little contrast/texture to track. Choose a sharper feature.");
        }
        return false;
    }

    // Map newly selected point into the existing anchor coordinate frame so adding
    // additional points never introduces a visual jump or alters existing geometry.
    QPointF anchorPt = currentPt;
    if (m_hasValidTransform && !m_features.empty()) {
        const double curRotRad = qDegreesToRadians(m_state.rawRotationDeg);
        anchorPt = m_state.anchorPoint + rotateVec(currentPt - m_state.trackedPoint, -curRotRad);
    }

    FeatureTemplate feat;
    feat.info.id = m_nextId++;
    feat.info.anchorPoint = anchorPt;
    feat.info.trackedPoint = currentPt;
    feat.info.confidence = 1.0;
    feat.info.trackingLost = false;
    feat.info.geometricInlier = true;
    feat.info.patchRadius = r;
    feat.tmplFull = std::move(tmplFull);
    feat.tmplFullNorm = normFull;
    feat.tmplCoarse = std::move(tmplCoarse);
    feat.tmplCoarseNorm = normCoarse;

    m_frameSize = frame.size();
    m_features.push_back(std::move(feat));
    recomputeRigidConsensus();
    return true;
}

bool FeatureStabilizer::removeLastPoint()
{
    if (m_features.empty()) {
        return false;
    }
    m_features.pop_back();
    if (m_features.empty()) {
        unlock();
        return true;
    }
    recomputeRigidConsensus();
    return true;
}

void FeatureStabilizer::setRotationStabilizationEnabled(bool enabled)
{
    if (m_rotationEnabled == enabled) {
        return;
    }
    m_rotationEnabled = enabled;
    if (!m_features.empty()) {
        recomputeRigidConsensus();
    }
}

double FeatureStabilizer::znccFull(const FeatureTemplate &feat, const std::vector<uint8_t> &gray, int w, int cx, int cy)
{
    const int r = feat.info.patchRadius;
    double dot = 0.0;
    double sumP = 0.0;
    double sumP2 = 0.0;
    size_t idx = 0;

    for (int dy = -r; dy <= r; ++dy) {
        const uint8_t *row = gray.data() + static_cast<size_t>(cy + dy) * w;
        for (int dx = -r; dx <= r; ++dx) {
            const double p = static_cast<double>(row[cx + dx]);
            dot += p * static_cast<double>(feat.tmplFull[idx++]);
            sumP += p;
            sumP2 += p * p;
        }
    }

    const double n = static_cast<double>(feat.tmplFull.size());
    const double varP = sumP2 - (sumP * sumP) / n;
    if (varP <= 1e-6) {
        return 0.0;
    }
    return dot / (feat.tmplFullNorm * std::sqrt(varP));
}

double FeatureStabilizer::znccCoarse(const FeatureTemplate &feat, const std::vector<uint8_t> &gray, int w, int cx, int cy)
{
    const int r = feat.info.patchRadius;
    double dot = 0.0;
    double sumP = 0.0;
    double sumP2 = 0.0;
    size_t idx = 0;

    for (int dy = -r; dy <= r; dy += 2) {
        const uint8_t *row = gray.data() + static_cast<size_t>(cy + dy) * w;
        for (int dx = -r; dx <= r; dx += 2) {
            const double p = static_cast<double>(row[cx + dx]);
            dot += p * static_cast<double>(feat.tmplCoarse[idx++]);
            sumP += p;
            sumP2 += p * p;
        }
    }

    const double n = static_cast<double>(feat.tmplCoarse.size());
    const double varP = sumP2 - (sumP * sumP) / n;
    if (varP <= 1e-6) {
        return 0.0;
    }
    return dot / (feat.tmplCoarseNorm * std::sqrt(varP));
}

bool FeatureStabilizer::searchWindow(const FeatureTemplate &feat,
                                     const std::vector<uint8_t> &gray,
                                     int w,
                                     int h,
                                     int centerX,
                                     int centerY,
                                     int searchRadius,
                                     QPointF &outPoint,
                                     double &outScore)
{
    const int r = feat.info.patchRadius;
    const int minX = r;
    const int maxX = w - 1 - r;
    const int minY = r;
    const int maxY = h - 1 - r;
    if (minX > maxX || minY > maxY) {
        return false;
    }

    const int startX = std::max(minX, centerX - searchRadius);
    const int endX = std::min(maxX, centerX + searchRadius);
    const int startY = std::max(minY, centerY - searchRadius);
    const int endY = std::min(maxY, centerY + searchRadius);
    if (startX > endX || startY > endY) {
        return false;
    }

    int coarseBestX = std::clamp(centerX, minX, maxX);
    int coarseBestY = std::clamp(centerY, minY, maxY);
    double coarseBestScore = -2.0;

    for (int y = startY; y <= endY; y += 2) {
        for (int x = startX; x <= endX; x += 2) {
            const double s = znccCoarse(feat, gray, w, x, y);
            if (s > coarseBestScore) {
                coarseBestScore = s;
                coarseBestX = x;
                coarseBestY = y;
            }
        }
    }

    const int fineStartX = std::max(minX, coarseBestX - 3);
    const int fineEndX = std::min(maxX, coarseBestX + 3);
    const int fineStartY = std::max(minY, coarseBestY - 3);
    const int fineEndY = std::min(maxY, coarseBestY + 3);

    int bestX = coarseBestX;
    int bestY = coarseBestY;
    double bestScore = -2.0;

    for (int y = fineStartY; y <= fineEndY; ++y) {
        for (int x = fineStartX; x <= fineEndX; ++x) {
            const double s = znccFull(feat, gray, w, x, y);
            if (s > bestScore) {
                bestScore = s;
                bestX = x;
                bestY = y;
            }
        }
    }

    double subX = static_cast<double>(bestX);
    double subY = static_cast<double>(bestY);
    if (bestX > minX && bestX < maxX) {
        const double sL = znccFull(feat, gray, w, bestX - 1, bestY);
        const double sR = znccFull(feat, gray, w, bestX + 1, bestY);
        const double denom = sL - 2.0 * bestScore + sR;
        if (denom < -1e-6) {
            subX += std::clamp(0.5 * (sL - sR) / denom, -0.5, 0.5);
        }
    }
    if (bestY > minY && bestY < maxY) {
        const double sU = znccFull(feat, gray, w, bestX, bestY - 1);
        const double sD = znccFull(feat, gray, w, bestX, bestY + 1);
        const double denom = sU - 2.0 * bestScore + sD;
        if (denom < -1e-6) {
            subY += std::clamp(0.5 * (sU - sD) / denom, -0.5, 0.5);
        }
    }

    outPoint = QPointF(subX, subY);
    outScore = bestScore;
    return true;
}

bool FeatureStabilizer::solveWeightedKabsch(const std::vector<int> &indices,
                                            bool allowRotation,
                                            QPointF &outAnchorPivot,
                                            QPointF &outTrackedPivot,
                                            double &outRotRad,
                                            double &outRmsPx) const
{
    if (indices.empty()) {
        return false;
    }

    double sumW = 0.0;
    QPointF sumA(0.0, 0.0);
    QPointF sumP(0.0, 0.0);
    for (int idx : indices) {
        const auto &info = m_features[static_cast<size_t>(idx)].info;
        const double w = std::max(0.1, info.confidence);
        sumW += w;
        sumA += info.anchorPoint * w;
        sumP += info.trackedPoint * w;
    }
    if (sumW <= 0.0) {
        return false;
    }

    outAnchorPivot = sumA / sumW;
    outTrackedPivot = sumP / sumW;
    outRotRad = 0.0;

    if (allowRotation && indices.size() >= 2) {
        double cSum = 0.0;
        double sSum = 0.0;
        for (int idx : indices) {
            const auto &info = m_features[static_cast<size_t>(idx)].info;
            const double w = std::max(0.1, info.confidence);
            const QPointF a = info.anchorPoint - outAnchorPivot;
            const QPointF p = info.trackedPoint - outTrackedPivot;
            cSum += w * (a.x() * p.x() + a.y() * p.y());
            sSum += w * (a.x() * p.y() - a.y() * p.x());
        }
        if (std::hypot(cSum, sSum) > 1e-6) {
            outRotRad = std::atan2(sSum, cSum);
        }
    }

    double sqErrSum = 0.0;
    for (int idx : indices) {
        const auto &info = m_features[static_cast<size_t>(idx)].info;
        const QPointF pred = outTrackedPivot + rotateVec(info.anchorPoint - outAnchorPivot, outRotRad);
        const QPointF diff = pred - info.trackedPoint;
        sqErrSum += diff.x() * diff.x() + diff.y() * diff.y();
    }
    outRmsPx = std::sqrt(sqErrSum / static_cast<double>(indices.size()));
    return true;
}

void FeatureStabilizer::recomputeRigidConsensus()
{
    if (m_features.empty()) {
        unlock();
        return;
    }

    for (auto &feat : m_features) {
        feat.info.geometricInlier = false;
    }

    std::vector<int> trackedIndices;
    trackedIndices.reserve(m_features.size());
    for (int i = 0; i < static_cast<int>(m_features.size()); ++i) {
        if (!m_features[static_cast<size_t>(i)].info.trackingLost) {
            trackedIndices.push_back(i);
        }
    }

    std::vector<int> bestInliers;
    bool holdPriorRotation = false;

    if (trackedIndices.empty()) {
        // Keep the last translation, but respect turning rotation off while lost.
        if (!m_rotationEnabled) {
            m_state.rawRotationDeg = 0.0;
            m_state.imageCenterShift = m_state.rawShift;
        }
        m_state.active = true;
        m_state.trackingLost = true;
        m_state.inlierCount = 0;
        m_state.confidence = 0.0;
        m_state.points.clear();
        for (const auto &feat : m_features) {
            m_state.points.append(feat.info);
            m_state.confidence = std::max(m_state.confidence, feat.info.confidence);
        }
        return;
    }

    if (trackedIndices.size() == 1) {
        bestInliers = trackedIndices;
        if (m_features.size() >= 2 && m_hasValidTransform) {
            holdPriorRotation = true;
        }
    } else if (trackedIndices.size() == 2) {
        const auto &a0 = m_features[static_cast<size_t>(trackedIndices[0])].info;
        const auto &a1 = m_features[static_cast<size_t>(trackedIndices[1])].info;
        const double dA = QLineF(a0.anchorPoint, a1.anchorPoint).length();
        const double dP = QLineF(a0.trackedPoint, a1.trackedPoint).length();
        const double tol = std::max(4.0, 0.08 * dA);
        if (std::abs(dP - dA) <= tol) {
            bestInliers = trackedIndices;
        } else {
            // Distance distortion detected: keep the higher-confidence point as rigid inlier
            const int bestSingle = (a0.confidence >= a1.confidence) ? trackedIndices[0] : trackedIndices[1];
            bestInliers = {bestSingle};
            if (m_hasValidTransform) {
                holdPriorRotation = true;
            }
        }
    } else {
        // 3+ tracked points: pair-based SE(2) consensus (RANSAC) preserving exact rigid geometry
        constexpr double kInlierResidualPx = 3.5;
        double bestScore = -1.0;

        for (size_t i = 0; i < trackedIndices.size(); ++i) {
            for (size_t j = i + 1; j < trackedIndices.size(); ++j) {
                const int idxA = trackedIndices[i];
                const int idxB = trackedIndices[j];
                const auto &fA = m_features[static_cast<size_t>(idxA)].info;
                const auto &fB = m_features[static_cast<size_t>(idxB)].info;

                const double dA = QLineF(fA.anchorPoint, fB.anchorPoint).length();
                if (dA < 8.0) {
                    continue;
                }
                const double dP = QLineF(fA.trackedPoint, fB.trackedPoint).length();
                if (std::abs(dP - dA) > std::max(4.5, 0.10 * dA)) {
                    continue;
                }

                QPointF pA, pP;
                double rotRad = 0.0;
                double dummyRms = 0.0;
                if (!solveWeightedKabsch({idxA, idxB}, m_rotationEnabled, pA, pP, rotRad, dummyRms)) {
                    continue;
                }

                std::vector<int> consensus;
                double score = 0.0;
                for (int k : trackedIndices) {
                    const auto &fk = m_features[static_cast<size_t>(k)].info;
                    const QPointF pred = pP + rotateVec(fk.anchorPoint - pA, rotRad);
                    const double err = QLineF(pred, fk.trackedPoint).length();
                    if (err <= kInlierResidualPx) {
                        consensus.push_back(k);
                        score += fk.confidence * (1.0 - 0.1 * err);
                    }
                }

                if (consensus.size() > bestInliers.size() ||
                    (consensus.size() == bestInliers.size() && score > bestScore)) {
                    bestInliers = std::move(consensus);
                    bestScore = score;
                }
            }
        }

        if (bestInliers.size() >= 2) {
            // One refit + inlier expansion pass
            QPointF pA, pP;
            double rotRad = 0.0;
            double rms = 0.0;
            if (solveWeightedKabsch(bestInliers, m_rotationEnabled, pA, pP, rotRad, rms)) {
                std::vector<int> expanded;
                for (int k : trackedIndices) {
                    const auto &fk = m_features[static_cast<size_t>(k)].info;
                    const QPointF pred = pP + rotateVec(fk.anchorPoint - pA, rotRad);
                    if (QLineF(pred, fk.trackedPoint).length() <= kInlierResidualPx) {
                        expanded.push_back(k);
                    }
                }
                if (expanded.size() >= bestInliers.size()) {
                    bestInliers = std::move(expanded);
                }
            }
        } else {
            // Fallback to highest-confidence single point
            int bestSingle = trackedIndices.front();
            for (int k : trackedIndices) {
                if (m_features[static_cast<size_t>(k)].info.confidence >
                    m_features[static_cast<size_t>(bestSingle)].info.confidence) {
                    bestSingle = k;
                }
            }
            bestInliers = {bestSingle};
            if (m_hasValidTransform) {
                holdPriorRotation = true;
            }
        }
    }

    for (int idx : bestInliers) {
        m_features[static_cast<size_t>(idx)].info.geometricInlier = true;
    }

    QPointF anchorPivot;
    QPointF trackedPivot;
    double rotRad = 0.0;
    double rmsPx = 0.0;
    solveWeightedKabsch(bestInliers, m_rotationEnabled && !holdPriorRotation,
                        anchorPivot, trackedPivot, rotRad, rmsPx);

    if (holdPriorRotation && m_rotationEnabled) {
        rotRad = qDegreesToRadians(m_state.rawRotationDeg);
    }

    double confSum = 0.0;
    for (int idx : bestInliers) {
        confSum += m_features[static_cast<size_t>(idx)].info.confidence;
    }

    m_hasValidTransform = true;
    m_state.active = true;
    m_state.trackingLost = false;
    m_state.anchorPoint = anchorPivot;
    m_state.trackedPoint = trackedPivot;
    m_state.rawShift = trackedPivot - anchorPivot;
    m_state.rawRotationDeg = qRadiansToDegrees(rotRad);
    m_state.imageCenterShift = computeImageCenterShift(anchorPivot, trackedPivot, rotRad, m_frameSize);
    m_state.residualRmsPx = rmsPx;
    m_state.inlierCount = static_cast<int>(bestInliers.size());
    m_state.confidence = confSum / static_cast<double>(bestInliers.size());
    m_state.patchRadius = m_features[static_cast<size_t>(bestInliers.front())].info.patchRadius;
    m_state.points.clear();
    m_state.points.reserve(static_cast<int>(m_features.size()));
    for (const auto &feat : m_features) {
        m_state.points.append(feat.info);
    }
}

StabilizationState FeatureStabilizer::track(const QImage &frame)
{
    if (!m_state.active || m_features.empty() || frame.isNull()) {
        return m_state;
    }
    if (frame.size() != m_frameSize) {
        unlock();
        return m_state;
    }

    const int w = frame.width();
    const int h = frame.height();
    std::vector<uint8_t> gray;
    imageToGrayscale(frame, gray);

    const int searchRadius = std::clamp(std::min(w, h) / 10, 48, 80);
    const double prevRotRad = qDegreesToRadians(m_state.rawRotationDeg);

    for (auto &feat : m_features) {
        QPointF seed = feat.info.trackedPoint;
        if ((feat.info.trackingLost || !feat.info.geometricInlier) && m_hasValidTransform) {
            seed = m_state.trackedPoint + rotateVec(feat.info.anchorPoint - m_state.anchorPoint, prevRotRad);
        }

        QPointF bestPoint = seed;
        double bestScore = 0.0;
        searchWindow(feat, gray, w, h, qRound(seed.x()), qRound(seed.y()),
                     searchRadius, bestPoint, bestScore);

        if (bestScore < 0.45 && QLineF(seed, feat.info.anchorPoint).length() > 16.0) {
            QPointF anchorBestPoint;
            double anchorScore = 0.0;
            if (searchWindow(feat, gray, w, h,
                             qRound(feat.info.anchorPoint.x()),
                             qRound(feat.info.anchorPoint.y()),
                             searchRadius, anchorBestPoint, anchorScore) &&
                anchorScore > bestScore) {
                bestPoint = anchorBestPoint;
                bestScore = anchorScore;
            }
        }

        if (bestScore >= 0.45) {
            feat.info.trackedPoint = bestPoint;
            feat.info.confidence = bestScore;
            feat.info.trackingLost = false;
        } else {
            feat.info.trackingLost = true;
            feat.info.confidence = std::max(0.0, bestScore);
        }
    }

    recomputeRigidConsensus();
    return m_state;
}

void FeatureStabilizer::unlock()
{
    m_state = StabilizationState{};
    m_frameSize = QSize();
    m_features.clear();
    m_hasValidTransform = false;
}

void DarkFrameCorrector::beginCapture(int targetFrames, const ExposureGainSettings &settings)
{
    m_capturing = true;
    m_targetFrames = std::max(1, targetFrames);
    m_capturedFrames = 0;
    m_captureSize = QSize();
    m_captureSettings = settings;
    m_accum.clear();
}

void DarkFrameCorrector::cancelCapture()
{
    m_capturing = false;
    m_capturedFrames = 0;
    m_captureSize = QSize();
    m_accum.clear();
}

bool DarkFrameCorrector::accumulateFrame(const QImage &rawFrame,
                                         bool *finishedOut,
                                         QString *errorOut)
{
    if (finishedOut) {
        *finishedOut = false;
    }
    if (!m_capturing || rawFrame.isNull()) {
        return false;
    }

    const QImage rgb = (rawFrame.format() == QImage::Format_RGB888)
                           ? rawFrame
                           : rawFrame.convertToFormat(QImage::Format_RGB888);

    const int w = rgb.width();
    const int h = rgb.height();
    const size_t totalBytes = static_cast<size_t>(w) * h * 3;

    if (m_capturedFrames == 0) {
        m_captureSize = rgb.size();
        m_accum.assign(totalBytes, 0);
    } else if (rgb.size() != m_captureSize) {
        cancelCapture();
        if (errorOut) {
            *errorOut = QStringLiteral("Frame resolution changed during dark frame capture.");
        }
        return false;
    }

    const int rowBytes = w * 3;
    for (int y = 0; y < h; ++y) {
        const uint8_t *src = rgb.constScanLine(y);
        uint32_t *dst = m_accum.data() + static_cast<size_t>(y) * rowBytes;
        for (int i = 0; i < rowBytes; ++i) {
            dst[i] += src[i];
        }
    }

    ++m_capturedFrames;
    if (m_capturedFrames >= m_targetFrames) {
        m_masterDarkFloat.resize(totalBytes);
        m_masterDarkByte.resize(totalBytes);
        const float invN = 1.0f / static_cast<float>(m_capturedFrames);
        double sumLevels = 0.0;
        double maxLevel = 0.0;

        for (size_t i = 0; i < totalBytes; ++i) {
            const float meanVal = static_cast<float>(m_accum[i]) * invN;
            m_masterDarkFloat[i] = meanVal;
            const long rounded = std::lround(meanVal);
            m_masterDarkByte[i] = static_cast<uint8_t>(std::clamp(rounded, 0L, 255L));
            sumLevels += static_cast<double>(meanVal);
            if (static_cast<double>(meanVal) > maxLevel) {
                maxLevel = static_cast<double>(meanVal);
            }
        }

        m_info.valid = true;
        m_info.size = m_captureSize;
        m_info.frameCount = m_capturedFrames;
        m_info.meanDarkLevel = totalBytes > 0 ? (sumLevels / static_cast<double>(totalBytes)) : 0.0;
        m_info.maxDarkLevel = maxLevel;
        m_info.capturedSettings = m_captureSettings;

        m_enabled = true;
        m_capturing = false;
        m_accum.clear();
        if (finishedOut) {
            *finishedOut = true;
        }
    }

    return true;
}

bool DarkFrameCorrector::apply(QImage &frame) const
{
    if (!m_enabled || !m_info.valid || frame.isNull() || frame.size() != m_info.size) {
        return false;
    }

    if (frame.format() != QImage::Format_RGB888) {
        frame = frame.convertToFormat(QImage::Format_RGB888);
    }

    const int w = frame.width();
    const int h = frame.height();
    const int rowBytes = w * 3;
    for (int y = 0; y < h; ++y) {
        uint8_t *dst = frame.scanLine(y);
        const uint8_t *dark = m_masterDarkByte.data() + static_cast<size_t>(y) * rowBytes;
        for (int i = 0; i < rowBytes; ++i) {
            const int v = static_cast<int>(dst[i]) - static_cast<int>(dark[i]);
            dst[i] = v > 0 ? static_cast<uint8_t>(v) : 0;
        }
    }
    return true;
}

void DarkFrameCorrector::clear()
{
    cancelCapture();
    m_enabled = false;
    m_info = DarkFrameInfo{};
    m_masterDarkFloat.clear();
    m_masterDarkByte.clear();
}

FrameProcessorWorker::FrameProcessorWorker(QObject *parent)
    : QObject(parent)
{
}

FrameProcessorWorker::~FrameProcessorWorker()
{
    stop();
}

void FrameProcessorWorker::start()
{
    QMutexLocker locker(&m_mutex);
    if (m_running) {
        return;
    }
    m_stopRequested = false;
    m_gmic.requestAbort(false);
    m_running = true;
    m_thread = std::thread(&FrameProcessorWorker::workerLoop, this);
}

void FrameProcessorWorker::stop()
{
    {
        QMutexLocker locker(&m_mutex);
        if (!m_running) {
            return;
        }
        m_stopRequested = true;
        ++m_generation;
        m_gmic.requestAbort(true);
        m_cond.wakeAll();
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    QMutexLocker locker(&m_mutex);
    m_running = false;
}

void FrameProcessorWorker::submitFrame(const QImage &rawFrame)
{
    bool emitProgress = false;
    bool emitFinished = false;
    bool emitCancelled = false;
    int capCount = 0;
    int capTarget = 0;
    DarkFrameInfo finishedInfo;
    QString cancelReason;

    {
        QMutexLocker locker(&m_mutex);
        if (m_frozen || rawFrame.isNull()) {
            return;
        }

        if (m_darkCorrector.isCapturing()) {
            bool finished = false;
            QString accErr;
            if (m_darkCorrector.accumulateFrame(rawFrame, &finished, &accErr)) {
                capCount = m_darkCorrector.capturedCount();
                capTarget = m_darkCorrector.targetCount();
                emitProgress = true;
                if (finished) {
                    emitFinished = true;
                    finishedInfo = m_darkCorrector.info();
                }
            } else if (!accErr.isEmpty()) {
                emitCancelled = true;
                cancelReason = accErr;
            }
        }

        m_pendingRawFrame = rawFrame;
        m_hasPendingFrame = true;
        m_cond.wakeOne();
    }

    if (emitProgress) {
        emit darkCaptureProgress(capCount, capTarget);
    }
    if (emitFinished) {
        emit darkCaptureFinished(finishedInfo);
    } else if (emitCancelled) {
        emit darkCaptureCancelled(cancelReason);
    }
}

void FrameProcessorWorker::setAdjustments(const DigitalAdjustments &adjustments)
{
    QMutexLocker locker(&m_mutex);
    if (m_adjustments == adjustments) {
        return;
    }
    m_adjustments = adjustments;
    if (!m_lastRawFrame.isNull() || m_hasPendingFrame) {
        m_reprocessRequested = true;
        m_cond.wakeOne();
    }
}

void FrameProcessorWorker::setGmicCommand(const QString &command)
{
    QMutexLocker locker(&m_mutex);
    if (m_gmicCommand == command) {
        return;
    }
    m_gmicCommand = command;
    if (!m_lastRawFrame.isNull() || m_hasPendingFrame) {
        m_reprocessRequested = true;
        m_cond.wakeOne();
    }
}

void FrameProcessorWorker::setFrozen(bool frozen)
{
    QMutexLocker locker(&m_mutex);
    m_frozen = frozen;
    if (!frozen && !m_lastRawFrame.isNull()) {
        m_reprocessRequested = true;
        m_cond.wakeOne();
    }
}

void FrameProcessorWorker::clearFrame()
{
    QMutexLocker locker(&m_mutex);
    ++m_generation;
    m_pendingRawFrame = QImage();
    m_lastRawFrame = QImage();
    m_hasPendingFrame = false;
    m_reprocessRequested = false;
    m_pendingAddPoints.clear();
    m_pendingRemovals = 0;
    m_pendingUnlock = true;
    m_cond.wakeOne();
}

void FrameProcessorWorker::startDarkCapture(int targetFrames, const ExposureGainSettings &settings)
{
    {
        QMutexLocker locker(&m_mutex);
        m_darkCorrector.beginCapture(targetFrames, settings);
    }
    emit darkCaptureProgress(0, std::max(1, targetFrames));
}

void FrameProcessorWorker::cancelDarkCapture()
{
    bool wasCapturing = false;
    {
        QMutexLocker locker(&m_mutex);
        wasCapturing = m_darkCorrector.isCapturing();
        m_darkCorrector.cancelCapture();
    }
    if (wasCapturing) {
        emit darkCaptureCancelled(QStringLiteral("Dark frame capture cancelled."));
    }
}

void FrameProcessorWorker::setDarkCorrectionEnabled(bool enabled)
{
    QMutexLocker locker(&m_mutex);
    if (m_darkCorrector.isEnabled() == enabled) {
        return;
    }
    m_darkCorrector.setEnabled(enabled);
    if (!m_lastRawFrame.isNull() || m_hasPendingFrame) {
        m_reprocessRequested = true;
        m_cond.wakeOne();
    }
}

void FrameProcessorWorker::clearDarkFrame()
{
    QMutexLocker locker(&m_mutex);
    m_darkCorrector.clear();
    if (!m_lastRawFrame.isNull() || m_hasPendingFrame) {
        m_reprocessRequested = true;
        m_cond.wakeOne();
    }
}

void FrameProcessorWorker::lockStabilizationPoint(const QPointF &rawImagePoint)
{
    QMutexLocker locker(&m_mutex);
    m_pendingAddPoints.clear();
    m_pendingAddPoints.append(rawImagePoint);
    m_pendingRemovals = 0;
    m_pendingUnlock = true;
    m_reprocessRequested = true;
    m_cond.wakeOne();
}

void FrameProcessorWorker::addStabilizationPoint(const QPointF &rawImagePoint)
{
    QMutexLocker locker(&m_mutex);
    m_pendingAddPoints.append(rawImagePoint);
    m_reprocessRequested = true;
    m_cond.wakeOne();
}

void FrameProcessorWorker::removeLastStabilizationPoint()
{
    QMutexLocker locker(&m_mutex);
    if (!m_pendingAddPoints.isEmpty()) {
        m_pendingAddPoints.removeLast();
    } else if (!m_pendingUnlock && m_pendingRemovals < FeatureStabilizer::kMaxFeaturePoints) {
        ++m_pendingRemovals;
    }
    if (!m_lastRawFrame.isNull() || m_hasPendingFrame) {
        m_reprocessRequested = true;
    }
    m_cond.wakeOne();
}

void FrameProcessorWorker::setStabilizationRotationEnabled(bool enabled)
{
    QMutexLocker locker(&m_mutex);
    if (m_rotationStabEnabled == enabled) {
        return;
    }
    m_rotationStabEnabled = enabled;
    if (!m_lastRawFrame.isNull() || m_hasPendingFrame) {
        m_reprocessRequested = true;
    }
    m_cond.wakeOne();
}

void FrameProcessorWorker::unlockStabilization()
{
    QMutexLocker locker(&m_mutex);
    m_pendingAddPoints.clear();
    m_pendingRemovals = 0;
    m_pendingUnlock = true;
    if (!m_lastRawFrame.isNull() || m_hasPendingFrame) {
        m_reprocessRequested = true;
    }
    m_cond.wakeOne();
}

void FrameProcessorWorker::workerLoop()
{
    while (true) {
        QImage frameToProcess;
        DigitalAdjustments adj;
        QString cmd;
        bool isNewFrame = false;
        QList<QPointF> addPts;
        uint64_t generation;
        int removals;
        bool doUnlock = false;
        bool rotEnabled = true;

        {
            QMutexLocker locker(&m_mutex);
            while (!m_stopRequested && !m_hasPendingFrame && !m_reprocessRequested &&
                   m_pendingAddPoints.isEmpty() && m_pendingRemovals == 0 && !m_pendingUnlock) {
                m_cond.wait(&m_mutex);
            }
            if (m_stopRequested) {
                break;
            }

            if (m_hasPendingFrame) {
                frameToProcess = m_pendingRawFrame;
                m_lastRawFrame = m_pendingRawFrame;
                m_pendingRawFrame = QImage();
                m_hasPendingFrame = false;
                isNewFrame = true;
            } else if (m_reprocessRequested) {
                frameToProcess = m_lastRawFrame;
            }
            m_reprocessRequested = false;

            generation = m_generation.load();
            doUnlock = m_pendingUnlock;
            m_pendingUnlock = false;
            removals = m_pendingRemovals;
            m_pendingRemovals = 0;
            addPts.swap(m_pendingAddPoints);

            rotEnabled = m_rotationStabEnabled;
            adj = m_adjustments;
            cmd = m_gmicCommand;
        }

        // Check again on the receiver thread: clearFrame() can run while a
        // filter is computing or after its result has already been queued.
        auto post = [this, generation](auto notify) {
            QMetaObject::invokeMethod(this, [this, generation, notify = std::move(notify)] {
                if (generation == m_generation.load()) {
                    notify();
                }
            }, Qt::QueuedConnection);
        };

        bool stateChanged = doUnlock || removals > 0 ||
                            (m_stabilizer.isActive() && m_stabilizer.isRotationStabilizationEnabled() != rotEnabled);
        if (doUnlock) {
            m_stabilizer.unlock();
        }
        while (removals-- > 0) {
            m_stabilizer.removeLastPoint();
        }
        m_stabilizer.setRotationStabilizationEnabled(rotEnabled);
        if (frameToProcess.isNull()) {
            if (stateChanged) {
                post([this, state = m_stabilizer.state()] { emit stabilizationStateChanged(state); });
            }
            continue;
        }

        QElapsedTimer timer;
        timer.start();

        QImage cleanFrame = (frameToProcess.format() == QImage::Format_RGB888)
                                ? frameToProcess.copy()
                                : frameToProcess.convertToFormat(QImage::Format_RGB888);

        {
            QMutexLocker locker(&m_mutex);
            if (generation != m_generation.load()) {
                continue;
            }
            m_darkCorrector.apply(cleanFrame);
        }

        if (isNewFrame && m_stabilizer.isActive()) {
            m_stabilizer.track(cleanFrame);
        }

        for (const QPointF &pt : std::as_const(addPts)) {
            QString lockErr;
            if (!m_stabilizer.addPoint(cleanFrame, pt, &lockErr)) {
                post([this, lockErr] { emit stabilizationLockFailed(lockErr); });
            } else {
                stateChanged = true;
            }
        }

        const StabilizationState stabState = m_stabilizer.state();
        if (stateChanged) {
            post([this, stabState] { emit stabilizationStateChanged(stabState); });
        }

        QImage result;
        QString errMsg;
        if (!cmd.trimmed().isEmpty()) {
            if (!m_gmic.applyFilter(cleanFrame, cmd, result, &errMsg)) {
                // Fallback to dark-corrected frame while reporting the G'MIC error.
                result = std::move(cleanFrame);
            }
        } else {
            result = std::move(cleanFrame);
        }

        applyDigitalAdjustments(result, adj);
        const double elapsedMs = static_cast<double>(timer.nsecsElapsed()) / 1e6;

        post([this, result = std::move(result), elapsedMs, errMsg, stabState] {
            emit frameReady(result, elapsedMs, errMsg, stabState);
        });
    }
}
