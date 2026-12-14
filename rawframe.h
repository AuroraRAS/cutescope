#ifndef RAWFRAME_H
#define RAWFRAME_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

extern "C" {
#include <libavutil/imgutils.h>
}

// Single-buffer V4L2 layouts. Validate the complete buffer before forming
// chroma pointers. FFmpeg rounds subsampled dimensions up for odd sizes.
struct RawFrameLayout
{
    int stride[4]{};
    size_t offset[4]{};
    size_t bytes = 0;

    bool configure(AVPixelFormat format, int width, int height, uint32_t bytesPerLine)
    {
        bytes = 0;
        if (width <= 0 || height <= 0 || bytesPerLine > std::numeric_limits<int>::max() ||
            av_image_fill_linesizes(stride, format, width) < 0) {
            return false;
        }
        if (bytesPerLine) {
            const int pitch = static_cast<int>(bytesPerLine);
            if (pitch < stride[0]) {
                return false;
            }
            stride[0] = pitch;
            if (format == AV_PIX_FMT_NV12 || format == AV_PIX_FMT_NV21) {
                if (pitch < stride[1]) {
                    return false;
                }
                stride[1] = pitch;
            } else if (format == AV_PIX_FMT_YUV420P) {
                if (pitch % 2 != 0) {
                    return false;
                }
                stride[1] = stride[2] = pitch / 2;
            }
        }
        const ptrdiff_t pitches[4] = {stride[0], stride[1], stride[2], stride[3]};
        size_t sizes[4]{};
        if (av_image_fill_plane_sizes(sizes, format, height, pitches) < 0) {
            return false;
        }
        size_t total = 0;
        for (int i = 0; i < 4; ++i) {
            if (sizes[i] > std::numeric_limits<size_t>::max() - total) {
                return false;
            }
            offset[i] = total;
            total += sizes[i];
        }
        bytes = total;
        return bytes > 0;
    }

    bool planes(const uint8_t *data, size_t size, const uint8_t *out[4], bool swapUV) const
    {
        if (!data || !bytes || size < bytes) {
            return false;
        }
        for (int i = 0; i < 4; ++i) {
            out[i] = stride[i] ? data + offset[i] : nullptr;
        }
        if (swapUV) {
            std::swap(out[1], out[2]);
        }
        return true;
    }
};

#endif // RAWFRAME_H
