// SPDX-License-Identifier: BSD-2-Clause-Patent
// The external screen's frame, put into the display processor's buffer by several threads at once (2027-01-01).
//
// Measured on the device (build 6c6289b, boot 33): macOS draws the external screen in half-float frames of 66 MB; one thread needs
// 22 to 25 ms a frame, 13 to 16 ms of it to throw away what the processor's cache still has of the frame's memory (the GPU writes
// past the cache), and twice that with the processor at its lowest speed. That is thirty-odd frames a second at the most. Here the
// frame is cut into slices of rows; the thread that has the frame and a few helpers each take the next slice, clear the cache for
// its rows and convert or copy them, until none is left.
//
// A frame of another size than the display's picture (2027-01-01, kern.surface_screen_sizes; not run on the device yet): macOS is
// offered larger sizes than the display has, draws at the one chosen, and the copy reduces the frame to the picture - the way a Mac
// makes its "scaled" sizes, and the way this port's built-in screen has them (SurfaceScale.h, whose arithmetic this uses: four
// pixels blended, sampled at pixel centres). A slice is then rows of the picture; each thread has working lines of its own.
//
// No kernel header is included here: the file that includes this one has IOLock, IOLockLock, IOLockUnlock, IOLockSleep,
// IOLockWakeup, THREAD_UNINT and flush_dcache64 (SurfaceExternalDisplay.cpp: the kernel's; tests/surface-screen-copy.cpp: its own on
// POSIX threads, so that the taking and the waiting are run for real on a host).
#ifndef SURFACE_SCREEN_COPY_H
#define SURFACE_SCREEN_COPY_H
#include "SurfaceScale.h"

namespace surfaceScreenCopy {

struct Job {
    const uint8_t *src;         // the frame as macOS drew it, mapped with a cache
    uint8_t *dst;               // the buffer: blue, green, red, one unused, a pixel
    uint64_t srcStride, dstStride;
    uint32_t width, height;
    bool half;                  // 8 bytes a pixel: red, green, blue, alpha as half-floats; else 4 bytes, as the buffer's
    const uint8_t *table;       // half: the 8-bit code of each of the 32768 positive half-floats. Else null, or 256 codes to put every colour through
    // A frame of another size: srcWidth x srcHeight of it are fitted onto width x height. 0: the frame is the picture's size.
    uint32_t srcWidth, srcHeight;
    uint32_t *work;             // working lines: kWorkWords words for each thread that may take part, thread 0's first
    const uint32_t *column;     // for each column of the picture, its place in a frame's row in 1/256 pixels (columns())
    // Rows from..to (to not included) of the picture alone; to 0: all of them. src is always where the frame's first row would be: a
    // frame too large to be mapped in one piece is copied in parts, with only the rows below mapped (sourceRows()).
    uint32_t from, to;
};

constexpr uint32_t kWorkWords = 3u * surfaceScale::kMost;      // two converted rows of the frame and their blend

inline bool fitted(const Job &j) { return j.srcWidth && j.srcHeight && (j.srcWidth != j.width || j.srcHeight != j.height); }

// The places of a picture's columns in a frame `srcWidth` wide, once for a size.
inline void columns(uint32_t *column, uint32_t srcWidth, uint32_t width)
{
    for (uint32_t x = 0; x < width; ++x) column[x] = surfaceScale::position(x, srcWidth, width);
}

// The rows of the frame that rows from..to of the picture are made of: the first, and how many.
inline void sourceRows(const Job &j, uint32_t from, uint32_t to, uint32_t *first, uint32_t *count)
{
    if (!fitted(j)) {
        *first = from;
        *count = to - from;
        return;
    }
    const uint32_t end = surfaceScale::position(to - 1u, j.srcHeight, j.height);
    *first = surfaceScale::position(from, j.srcHeight, j.height) >> 8;
    *count = (end >> 8) + ((end & 255u) ? 1u : 0u) + 1u - *first;
}

// One row of a frame as the buffer's pixels.
inline void convert(const Job &j, const uint8_t *line, uint32_t *out, uint32_t width)
{
    if (j.half) {
        const uint64_t *in = reinterpret_cast<const uint64_t *>(line);
        for (uint32_t x = 0; x < width; ++x) {
            const uint64_t p = in[x];
            const uint32_t r = static_cast<uint32_t>(p) & 0xffffu;
            const uint32_t g = static_cast<uint32_t>(p >> 16) & 0xffffu;
            const uint32_t b = static_cast<uint32_t>(p >> 32) & 0xffffu;
            const uint32_t rv = (r & 0x8000u) ? 0u : j.table[r];
            const uint32_t gv = (g & 0x8000u) ? 0u : j.table[g];
            const uint32_t bv = (b & 0x8000u) ? 0u : j.table[b];
            out[x] = 0xff000000u | (rv << 16) | (gv << 8) | bv;
        }
    } else if (j.table) {
        const uint32_t *in = reinterpret_cast<const uint32_t *>(line);
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t p = in[x];
            out[x] = 0xff000000u | static_cast<uint32_t>(j.table[p >> 16 & 0xffu]) << 16 | static_cast<uint32_t>(j.table[p >> 8 & 0xffu]) << 8 | j.table[p & 0xffu];
        }
    } else {
        memcpy(out, line, static_cast<size_t>(width) * 4u);
    }
}

// Rows from..to of the picture, made from the rows of a larger or smaller frame that lie on them, by thread `who`.
inline void fit(const Job &j, unsigned who, uint32_t from, uint32_t to)
{
    const uint32_t pixel = j.half ? 8u : 4u;
    uint32_t first = 0, count = 0;
    sourceRows(j, from, to, &first, &count);
    const uint64_t bytes = static_cast<uint64_t>(count - 1u) * j.srcStride + static_cast<uint64_t>(j.srcWidth) * pixel;
    flush_dcache64(static_cast<addr64_t>(reinterpret_cast<uintptr_t>(j.src + first * j.srcStride)), static_cast<unsigned>(bytes), 0);
    uint32_t *const mine = j.work + static_cast<size_t>(who) * kWorkWords;
    uint32_t *const kept[2] = {mine, mine + surfaceScale::kMost}, *const line = mine + 2u * surfaceScale::kMost;
    uint32_t holds[2] = {UINT32_MAX, UINT32_MAX};
    auto row = [&](uint32_t y) -> const uint32_t * {
        if (holds[y & 1u] != y) {
            convert(j, j.src + y * j.srcStride, kept[y & 1u], j.srcWidth);
            holds[y & 1u] = y;
        }
        return kept[y & 1u];
    };
    for (uint32_t y = from; y < to; ++y) {
        const uint32_t at = surfaceScale::position(y, j.srcHeight, j.height), top = at >> 8, f = at & 255u;
        const uint32_t *p = row(top), *q = f ? row(top + 1u) : p;
        const uint32_t *in = p;
        if (f) {
            for (uint32_t x = 0; x < j.srcWidth; ++x) line[x] = surfaceScale::blend(p[x], q[x], f);
            in = line;
        }
        uint32_t *out = reinterpret_cast<uint32_t *>(j.dst + y * j.dstStride);
        for (uint32_t x = 0; x < j.width; ++x) {
            const uint32_t left = j.column[x] >> 8, g = j.column[x] & 255u;
            out[x] = 0xff000000u | (g ? surfaceScale::blend(in[left], in[left + 1u], g) : in[left]);
        }
    }
}

// Rows from..to (to not included) of a job, by thread `who`: the cache's copy of their memory thrown away, then converted or copied.
inline void rows(const Job &j, uint32_t from, uint32_t to, unsigned who = 0)
{
    if (from >= to) return;
    if (fitted(j)) {
        fit(j, who, from, to);
        return;
    }
    const uint32_t pixel = j.half ? 8u : 4u;
    const uint64_t bytes = static_cast<uint64_t>(to - from - 1u) * j.srcStride + static_cast<uint64_t>(j.width) * pixel;
    flush_dcache64(static_cast<addr64_t>(reinterpret_cast<uintptr_t>(j.src + from * j.srcStride)), static_cast<unsigned>(bytes), 0);
    for (uint32_t y = from; y < to; ++y) convert(j, j.src + y * j.srcStride, reinterpret_cast<uint32_t *>(j.dst + y * j.dstStride), j.width);
}

// One job at a time. Everything but `lock` and `helpers` is changed with the lock held.
struct Crew {
    IOLock *lock;
    uint32_t helpers;           // helper threads that run help(); they are numbered from 1
    Job job;                    // the job in hand
    uint32_t each, slices;      // its rows a slice, and its slices
    uint32_t next, left;        // the next slice to take; slices not finished yet
    uint32_t allowed;           // helpers 1..allowed take part in this job
    uint32_t took[8];           // slices each has done since the start, for the log: [0] the thread with the frame
    bool quit;                  // the host test's: helpers leave
};

// With the lock held: the next slice for thread `who` (0: the one with the frame), or none.
inline bool claim(Crew &c, unsigned who, Job *job, uint32_t *from, uint32_t *to)
{
    if (who > c.allowed || c.next >= c.slices) return false;
    const uint32_t slice = c.next++;
    *job = c.job;
    *from = c.job.from + slice * c.each;
    *to = slice + 1u == c.slices ? c.job.to : *from + c.each;
    if (who < 8u) ++c.took[who];
    return true;
}

// The thread with the frame: the whole job, with helpers 1..allowed. Back when every row is done.
inline void run(Crew &c, const Job &job, uint32_t allowed)
{
    Job mine;
    uint32_t from = 0, to = 0;
    IOLockLock(c.lock);
    c.job = job;
    if (!c.job.to) c.job.to = job.height;
    const uint32_t all = c.job.to - c.job.from;
    c.each = all / 24u > 16u ? all / 24u : 16u;
    c.slices = (all + c.each - 1u) / c.each;
    c.next = 0;
    c.left = c.slices;
    c.allowed = allowed < c.helpers ? allowed : c.helpers;
    if (c.allowed && c.slices > 1u) IOLockWakeup(c.lock, &c.next, false);
    while (claim(c, 0, &mine, &from, &to)) {
        IOLockUnlock(c.lock);
        rows(mine, from, to, 0);
        IOLockLock(c.lock);
        --c.left;
    }
    while (c.left) IOLockSleep(c.lock, &c.left, THREAD_UNINT);
    c.slices = c.next = 0;                                  // nothing of this job can be taken any more
    IOLockUnlock(c.lock);
}

// A helper's life: it sleeps until there is a job it may take part in, takes slices until there is none, and tells the thread with
// the frame when the last one is finished. In the kernel it never returns.
inline void help(Crew &c, unsigned who)
{
    Job mine;
    uint32_t from = 0, to = 0;
    IOLockLock(c.lock);
    for (;;) {
        if (claim(c, who, &mine, &from, &to)) {
            IOLockUnlock(c.lock);
            rows(mine, from, to, who);
            IOLockLock(c.lock);
            if (!--c.left) IOLockWakeup(c.lock, &c.left, true);
            continue;
        }
        if (c.quit) break;
        IOLockSleep(c.lock, &c.next, THREAD_UNINT);
    }
    IOLockUnlock(c.lock);
}

}  // namespace surfaceScreenCopy
#endif
