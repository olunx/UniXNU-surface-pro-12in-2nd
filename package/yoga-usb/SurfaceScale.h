// SPDX-License-Identifier: MIT
#pragma once
// macOS draws a scaled resolution into a surface of another size and leaves the fitting to the display hardware. This port shows frames
// by copying them, so the copy fits them: bilinear, sampled at pixel centres, which averages four pixels at half size (the largest
// reduction advertised). Integer arithmetic on packed 8-bit channels; the vertical pass is plain enough for the compiler to vectorise.
#include <stdint.h>

namespace surfaceScale {
constexpr uint32_t kMost = 8192;

// Working lines, 128 KiB, zeroed by whoever allocates them. Not static: the kernel's own data has to fit the room the original kernel's
// left between the kexts' (XnuPrelink's layout), and there is none to spare.
struct Lines { uint32_t line[kMost], kept[2][kMost], column[kMost], columnsFrom, columnsTo; };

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
inline bool rows(Lines &work, volatile void *dst, uint64_t dstLength, uint64_t dstStride, uint32_t width, uint32_t height,
                 const void *src, uint64_t srcLength, uint64_t srcStride, uint32_t srcWidth, uint32_t srcHeight, uint32_t bytesPerPixel, Convert convert)
{
    if (!width || !height || !srcWidth || !srcHeight || width > kMost || srcWidth > kMost || height > kMost || srcHeight > kMost ||
        dstStride < uint64_t(width) * 4 || srcStride < uint64_t(srcWidth) * bytesPerPixel || ((dstStride | srcStride) & 3) ||
        dstStride * (height - 1) + uint64_t(width) * 4 > dstLength || srcStride * (srcHeight - 1) + uint64_t(srcWidth) * bytesPerPixel > srcLength)
        return false;
    uint32_t *const line = work.line, *const column = work.column;
    if (work.columnsFrom != srcWidth || work.columnsTo != width) {
        for (uint32_t x = 0; x < width; ++x) column[x] = position(x, srcWidth, width);
        work.columnsFrom = srcWidth;
        work.columnsTo = width;
    }
    uint32_t holds[2] = {UINT32_MAX, UINT32_MAX};
    auto row = [&](uint32_t y) -> const uint32_t * {
        if (holds[y & 1] != y) {
            if (!convert(static_cast<const uint8_t *>(src) + srcStride * y, work.kept[y & 1], srcWidth)) return nullptr;
            holds[y & 1] = y;
        }
        return work.kept[y & 1];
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

// ---- An upright picture on the lying panel (2026-12-27, switch turn; not run on the machine yet) ---------------------------------------------
// macOS can be offered a size that is taller than wide. It then draws an upright picture, and the copy turns it by a quarter as it
// fits it: the panel itself never turns. `way` 0: the picture's top is at the panel's left edge (the tablet is held with that edge
// up); 1: at its right edge. One output row of the panel reads along one column of the picture, so neighbouring rows read the same
// cache lines of it; four pixels are blended for each, as `rows` does (the two columns first, then along the row). `one` turns one
// source pixel into 8-bit BGRA.
inline bool upright(uint32_t toldWidth, uint32_t toldHeight, uint32_t panelWidth, uint32_t panelHeight)
{
    return toldWidth && toldHeight > toldWidth && panelWidth > panelHeight;
}

template<class One>
inline bool turned(Lines &work, volatile void *dst, uint64_t dstLength, uint64_t dstStride, uint32_t panelWidth, uint32_t panelHeight,
                   const void *src, uint64_t srcLength, uint64_t srcStride, uint32_t srcWidth, uint32_t srcHeight, uint32_t bytesPerPixel, unsigned way, One one)
{
    if (!panelWidth || !panelHeight || !srcWidth || !srcHeight || panelWidth > kMost || panelHeight > kMost || srcWidth > kMost || srcHeight > kMost ||
        dstStride < uint64_t(panelWidth) * 4 || srcStride < uint64_t(srcWidth) * bytesPerPixel || ((dstStride | srcStride) & 3) ||
        dstStride * (panelHeight - 1) + uint64_t(panelWidth) * 4 > dstLength || srcStride * (srcHeight - 1) + uint64_t(srcWidth) * bytesPerPixel > srcLength)
        return false;
    // Along a panel row the picture's rows change: where each panel column reads, once for all rows. Not the table `rows` keeps.
    uint32_t *const down = work.kept[0], *const column = work.kept[1], *const line = work.line;
    for (uint32_t x = 0; x < panelWidth; ++x) down[x] = position(way ? panelWidth - 1 - x : x, srcHeight, panelWidth);
    work.columnsFrom = work.columnsTo = 0;
    const uint8_t *const base = static_cast<const uint8_t *>(src);
    for (uint32_t y = 0; y < panelHeight; ++y) {
        const uint32_t across = position(way ? y : panelHeight - 1 - y, srcWidth, panelHeight), left = across >> 8, g = across & 255;
        // The picture's column this panel row lies on (two of them blended), read once from top to bottom; then the row is made from it.
        const uint8_t *p = base + uint64_t(left) * bytesPerPixel;
        if (g) for (uint32_t r = 0; r < srcHeight; ++r, p += srcStride) column[r] = blend(one(p), one(p + bytesPerPixel), g);
        else for (uint32_t r = 0; r < srcHeight; ++r, p += srcStride) column[r] = one(p);
        for (uint32_t x = 0; x < panelWidth; ++x) {
            const uint32_t top = down[x] >> 8, f = down[x] & 255;
            line[x] = 0xff000000u | (f ? blend(column[top], column[top + 1], f) : column[top]);
        }
        volatile uint32_t *out = reinterpret_cast<volatile uint32_t *>(static_cast<volatile uint8_t *>(dst) + dstStride * y);
        for (uint32_t x = 0; x < panelWidth; ++x) out[x] = line[x];
    }
    return true;
}

// A point of the touch screen, each way 0 to `most`, as the point of the upright picture it lies on.
inline void turnedPoint(unsigned way, uint32_t most, uint32_t *x, uint32_t *y)
{
    const uint32_t px = *x > most ? most : *x, py = *y > most ? most : *y;
    *x = way ? py : most - py;
    *y = way ? most - px : px;
}

// What a swap asks for: `width` x `height` of the surface, from its corner, onto a rectangle of the panel.
struct Fit {
    uint32_t width, height, x, y, toWidth, toHeight;
    bool whole(uint32_t panelWidth, uint32_t panelHeight) const {
        return width == panelWidth && height == panelHeight && !x && !y && toWidth == panelWidth && toHeight == panelHeight;
    }
};

inline bool fits(const uint32_t from[4], const uint32_t to[4], uint32_t panelWidth, uint32_t panelHeight, uint64_t surfaceWidth,
                 uint64_t surfaceHeight, Fit *out)
{
    if (from[0] || from[1] || !from[2] || !from[3] || !to[2] || !to[3] || from[2] > kMost || from[3] > kMost ||
        from[2] > surfaceWidth || from[3] > surfaceHeight || to[0] >= panelWidth || to[1] >= panelHeight ||
        to[2] > panelWidth - to[0] || to[3] > panelHeight - to[1] || from[2] > 4 * to[2] || from[3] > 4 * to[3]) return false;
    *out = {from[2], from[3], to[0], to[1], to[2], to[3]};
    return true;
}

// The request carries two rectangles; source and destination in that order, by the order of the family's own call. The other order is
// taken if only that one makes sense.
inline bool picture(const uint32_t first[4], const uint32_t second[4], uint32_t panelWidth, uint32_t panelHeight, uint64_t surfaceWidth,
                    uint64_t surfaceHeight, Fit *out)
{
    return fits(first, second, panelWidth, panelHeight, surfaceWidth, surfaceHeight, out) ||
           fits(second, first, panelWidth, panelHeight, surfaceWidth, surfaceHeight, out);
}

// ---- A panel that looks like another size -----------------------------------------------------------------------------------------------
// macOS draws sharp ("HiDPI") only at twice the points of the size it takes for the panel's own. At 2196 x 1464 that is 1098 x 732
// points, which the owner found sharp but too large (2026-12-22, boot 32); the other sizes it offered here were drawn at their own
// size and stretched, which is the blur he saw. So macOS can be told a larger panel: twice the points wanted. It then draws every
// frame at that size, two pixels a point, and the copy above reduces it to the real panel, as a Mac's own "scaled" sizes are made.

// What macOS is told for `points` across: false if that is not above the panel's own half and within its full width.
inline bool looks(uint32_t panelWidth, uint32_t panelHeight, uint32_t points, uint32_t *width, uint32_t *height)
{
    if (!panelWidth || !panelHeight || (points & 1) || points > panelWidth || 2 * uint64_t(points) <= panelWidth) return false;
    const uint32_t tall = uint32_t((uint64_t(points) * panelHeight + panelWidth / 2) / panelWidth);
    if (!tall || 2 * points > 4095 || 2 * tall > 4095) return false;   // a display's description holds twelve bits of each
    *width = 2 * points;
    *height = 2 * tall;
    return true;
}

// Without the argument: 1464 points across on the Surface's panel. That is Windows's own choice for it, 150 percent, which its
// settings mark "Recommended" and the owner finds comfortable (his photographs of 2026-12-23). 1280 points was sharp on the machine
// (build 81d2cbc, entry looks) and stays on offer. surface-looks=0 is the panel's own size. No other panel is changed.
inline uint32_t looksUsual(uint32_t panelWidth, uint32_t panelHeight) { return panelWidth == 2196 && panelHeight == 1464 ? 1464 : 0; }
// What macOS is told at the start when no argument says otherwise, since round 74: 1756 points across (Windows's 125 percent), the
// largest size on offer, because a size above the start's cannot be switched to; the others stay on offer below it and macOS keeps
// the one the owner chose. On the machine (build 0450821, boot 49): started so, 100, 125, 150 and 175 percent all switched to and
// sharp. surface-most=1464 is the start of rounds 60 to 73.
inline uint32_t mostUsual(uint32_t panelWidth, uint32_t panelHeight) { return looksUsual(panelWidth, panelHeight) ? 1756 : 0; }

// The sizes macOS may choose between while it runs, as what it is told for each; the first is `first` (the one from the start), the
// rest are the panel's own and the steps Windows scales this panel by: 175 and 150 percent (1254 and 1464 points across;
// 200 percent is the panel's own at two pixels a point; its 100 and 225 percent have no sharp form here), and 1280. Only for the Surface's panel; any other gets the one size. Returns how many.
// With `tall` one upright size more, last: 780 x 1170 points, the largest two-pixel size whose height is within the start's (a
// size above the start's cannot be switched to), drawn at 1560 x 2340 and fitted to the panel's 1464 x 2196 turned by a quarter.
inline unsigned sizes(uint32_t panelWidth, uint32_t panelHeight, uint32_t firstWidth, uint32_t firstHeight, uint32_t out[][2], unsigned room, bool tall = false)
{
    unsigned count = 0;
    auto offer = [&](uint32_t w, uint32_t h) {
        for (unsigned i = 0; i < count; ++i) if (out[i][0] == w && out[i][1] == h) return;
        if (count < room) { out[count][0] = w; out[count][1] = h; ++count; }
    };
    offer(firstWidth, firstHeight);
    if (!looksUsual(panelWidth, panelHeight)) return count;
    offer(panelWidth, panelHeight);
    // Not 1756 (Windows's 125 percent, 3512 x 2342): chosen while running it lost part of the picture (the owner, 2026-12-23, boot 36:
    // 'macOS chose size 5 of 5: it draws at 3512x2342', then 'scaling 2928x1952 to 1831x1221'). macOS went on drawing at the size it
    // started with, so a size above that one cannot be switched to. It is on offer when it is the size of the start: as the one size
    // (surface-looks=1756), or with the others below it (surface-most=1756, round 72: `first` is then 3512 x 2342).
    static const uint32_t points[] = {1254, 1280, 1464};
    for (uint32_t p : points) { uint32_t w = 0, h = 0; if (looks(panelWidth, panelHeight, p, &w, &h)) offer(w, h); }
    if (tall && firstHeight >= 2340 && firstWidth >= 1560) offer(1560, 2340);
    return count;
}

// Whether the naming of a size is the display family's own as the display comes back on, and so not to be followed (round 77).
// After a sleep the family names the first size again while macOS goes on drawing at the size the owner chose (boots 53, 56 and 58
// of 2026-12-23); following it left the picture in a part of the panel. It is told from a choice made at the screen by the display
// having been dark: the last swap had no surface (macOS sends one as it puts the display to sleep) and that was more than a second
// ago. A person can only choose a size while pictures are shown; and if macOS should blank the display for a moment while it
// changes the size itself, that moment is far shorter. What the swap itself says cannot tell the two apart (boot 58: after the
// naming its rectangles, dimensions and surface are all the named size's, with the picture drawn into a part of it).
// Round 79 adds a second sign, in case a picture reaches the display between the wake and the naming: the sleep driver says the
// machine is just back from a sleep (SurfaceSleep.cpp surface_sleep_waking: the cores are on again and macOS has not said it is
// fully awake, or said so less than three seconds ago). Nobody chooses a size in those seconds either.
inline bool namedInTheDark(unsigned named, unsigned now, bool lastSwapBlank, uint64_t nanosecondsSince, bool justWoke = false)
{
    return named != now && (justWoke || (lastSwapBlank && nanosecondsSince > 1000000000ull));
}

// A rectangle of the size macOS was told, as the part of the panel it covers (edges outwards). False if it does not lie in that size.
inline bool onPanel(const uint32_t in[4], uint32_t toldWidth, uint32_t toldHeight, uint32_t panelWidth, uint32_t panelHeight, uint32_t out[4])
{
    if (!toldWidth || !toldHeight || !in[2] || !in[3] || in[0] >= toldWidth || in[1] >= toldHeight || in[2] > toldWidth - in[0] ||
        in[3] > toldHeight - in[1]) return false;
    const uint64_t left = uint64_t(in[0]) * panelWidth / toldWidth, top = uint64_t(in[1]) * panelHeight / toldHeight;
    const uint64_t right = (uint64_t(in[0] + in[2]) * panelWidth + toldWidth - 1) / toldWidth;
    const uint64_t bottom = (uint64_t(in[1] + in[3]) * panelHeight + toldHeight - 1) / toldHeight;
    out[0] = uint32_t(left); out[1] = uint32_t(top); out[2] = uint32_t(right - left); out[3] = uint32_t(bottom - top);
    return out[2] && out[3];
}

// `picture` for a panel macOS takes to be `toldWidth` x `toldHeight`: the rectangle on the screen arrives in that size's coordinates.
inline bool pictureOn(const uint32_t first[4], const uint32_t second[4], uint32_t panelWidth, uint32_t panelHeight, uint32_t toldWidth,
                      uint32_t toldHeight, uint64_t surfaceWidth, uint64_t surfaceHeight, Fit *out)
{
    if (!toldWidth || !toldHeight || (toldWidth == panelWidth && toldHeight == panelHeight))
        return picture(first, second, panelWidth, panelHeight, surfaceWidth, surfaceHeight, out);
    if (upright(toldWidth, toldHeight, panelWidth, panelHeight)) {
        // An upright size: only the whole picture onto the whole panel (turned by the copy), from the surface's corner.
        const uint32_t *pair[2][2] = {{first, second}, {second, first}};
        for (const auto &p : pair) {
            const uint32_t *from = p[0], *to = p[1];
            if (!from[0] && !from[1] && from[2] && from[3] && from[2] <= kMost && from[3] <= kMost && from[2] <= surfaceWidth && from[3] <= surfaceHeight &&
                !to[0] && !to[1] && to[2] == toldWidth && to[3] == toldHeight && from[2] <= 4 * panelHeight && from[3] <= 4 * panelWidth) {
                *out = {from[2], from[3], 0, 0, panelWidth, panelHeight};
                return true;
            }
        }
        return false;
    }
    uint32_t to[4];
    return (onPanel(second, toldWidth, toldHeight, panelWidth, panelHeight, to) && fits(first, to, panelWidth, panelHeight, surfaceWidth, surfaceHeight, out)) ||
           (onPanel(first, toldWidth, toldHeight, panelWidth, panelHeight, to) && fits(second, to, panelWidth, panelHeight, surfaceWidth, surfaceHeight, out));
}
}
