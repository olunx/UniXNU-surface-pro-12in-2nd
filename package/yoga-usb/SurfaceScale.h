// SPDX-License-Identifier: MIT
#pragma once
// macOS draws a scaled resolution into a surface of another size and leaves the fitting to the display hardware. This port shows frames
// by copying them, so the copy fits them: bilinear, sampled at pixel centres, which averages four pixels at half size (the largest
// reduction advertised). Integer arithmetic on packed 8-bit channels; the vertical pass is plain enough for the compiler to vectorise.
#include <stdint.h>

namespace surfaceScale {
constexpr uint32_t kMost = 8192;

// The part of an output position's source position left of (or above) it, in 1/256 pixels.
inline uint32_t position(uint32_t at, uint32_t from, uint32_t to)
{
    const uint64_t middle = (uint64_t(2 * at + 1) * from * 128) / to;
    const uint64_t last = uint64_t(from - 1) * 256;
    const uint64_t p = middle < 128 ? 0 : middle - 128;
    return uint32_t(p > last ? last : p);
}

inline uint32_t blend(uint32_t p, uint32_t q, uint32_t f)
{
    const uint32_t even = ((p & 0xff00ffu) * (256 - f) + (q & 0xff00ffu) * f) >> 8;
    const uint32_t odd = ((p >> 8) & 0xff00ffu) * (256 - f) + ((q >> 8) & 0xff00ffu) * f;
    return (even & 0xff00ffu) | (odd & 0xff00ff00u);
}

// 10-bit channels of the XR10 plane to 8-bit BGRA.
inline uint32_t fromTen(uint32_t p) { return 0xff000000u | ((p >> 6) & 0xff0000u) | ((p >> 4) & 0xff00u) | ((p >> 2) & 0xffu); }

// `convert(from, to, width)` turns one source row (bytesPerPixel each) into 8-bit BGRA and returns false if it cannot. A row is
// converted once: neighbouring output rows mostly need the same two. Serialised by the caller (the display's own gate).
template<class Convert>
inline bool rows(volatile void *dst, uint64_t dstLength, uint64_t dstStride, uint32_t width, uint32_t height,
                 const void *src, uint64_t srcLength, uint64_t srcStride, uint32_t srcWidth, uint32_t srcHeight, uint32_t bytesPerPixel, Convert convert)
{
    static uint32_t line[kMost], kept[2][kMost], column[kMost], columnsFrom, columnsTo;
    if (!width || !height || !srcWidth || !srcHeight || width > kMost || srcWidth > kMost || height > kMost || srcHeight > kMost ||
        dstStride < uint64_t(width) * 4 || srcStride < uint64_t(srcWidth) * bytesPerPixel || ((dstStride | srcStride) & 3) ||
        dstStride * (height - 1) + uint64_t(width) * 4 > dstLength || srcStride * (srcHeight - 1) + uint64_t(srcWidth) * bytesPerPixel > srcLength)
        return false;
    if (columnsFrom != srcWidth || columnsTo != width) {
        for (uint32_t x = 0; x < width; ++x) column[x] = position(x, srcWidth, width);
        columnsFrom = srcWidth;
        columnsTo = width;
    }
    uint32_t holds[2] = {UINT32_MAX, UINT32_MAX};
    auto row = [&](uint32_t y) -> const uint32_t * {
        if (holds[y & 1] != y) {
            if (!convert(static_cast<const uint8_t *>(src) + srcStride * y, kept[y & 1], srcWidth)) return nullptr;
            holds[y & 1] = y;
        }
        return kept[y & 1];
    };
    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t at = position(y, srcHeight, height), top = at >> 8, f = at & 255, bottom = f ? top + 1 : top;
        const uint32_t *p = row(top), *q = row(bottom);
        if (!p || !q) return false;
        for (uint32_t x = 0; x < srcWidth; ++x) line[x] = blend(p[x], q[x], f);
        volatile uint32_t *out = reinterpret_cast<volatile uint32_t *>(static_cast<volatile uint8_t *>(dst) + dstStride * y);
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t left = column[x] >> 8, g = column[x] & 255;
            out[x] = 0xff000000u | (g ? blend(line[left], line[left + 1], g) : line[left]);
        }
    }
    return true;
}

// One of the request's two rectangles is the whole panel and the other the whole picture, both from the corner. 0 when they are not.
inline bool picture(const uint32_t first[4], const uint32_t second[4], uint32_t width, uint32_t height, uint32_t *w, uint32_t *h)
{
    if (first[0] || first[1] || second[0] || second[1]) return false;
    const bool one = first[2] == width && first[3] == height, two = second[2] == width && second[3] == height;
    if (!one && !two) return false;
    *w = one ? second[2] : first[2];
    *h = one ? second[3] : first[3];
    return *w && *h && *w <= kMost && *h <= kMost && *w <= 2 * width && *h <= 2 * height && *w * 4 >= width && *h * 4 >= height;
}
}
