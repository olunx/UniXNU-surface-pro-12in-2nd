// SPDX-License-Identifier: BSD-2-Clause-Patent
// package/yoga-usb/surface_screen_copy.h on a host: the external screen's frame put into its buffer by several threads. The kernel's
// lock, sleep and wake are made here on POSIX threads with the kernel's meaning (a sleeper wakes only for its own event, and only
// when someone wakes it: a wake-up that is lost hangs this test, which a watchdog ends), and the cache clearing only notes what it
// was asked for. Every job's result is held against a conversion written a second time, plainly.
// Build and run: sh tests/surface-screen-copy.sh
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <atomic>
#include <vector>

typedef uint64_t addr64_t;
#define THREAD_UNINT 0
struct Sleeper { void *event; bool woken; pthread_cond_t wake; Sleeper *next; };
struct IOLock { pthread_mutex_t mutex; bool held; Sleeper *sleepers; };
static void IOLockLock(IOLock *l) { pthread_mutex_lock(&l->mutex); assert(!l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = false; pthread_mutex_unlock(&l->mutex); }
static int IOLockSleep(IOLock *l, void *event, int)
{
    assert(l->held);
    Sleeper me = {event, false, PTHREAD_COND_INITIALIZER, l->sleepers};
    l->sleepers = &me;
    l->held = false;
    while (!me.woken) pthread_cond_wait(&me.wake, &l->mutex);
    assert(!l->held);
    l->held = true;
    return 0;
}
static void IOLockWakeup(IOLock *l, void *event, bool one)
{
    assert(l->held);                                        // as this code calls it
    for (Sleeper **at = &l->sleepers; *at;) {
        Sleeper *s = *at;
        if (s->event != event) { at = &s->next; continue; }
        *at = s->next;
        s->woken = true;
        pthread_cond_signal(&s->wake);
        if (one) break;
    }
}
static const uint8_t *srcFrom, *srcTo;
static std::atomic<uint64_t> cleared;
static void flush_dcache64(addr64_t at, unsigned bytes, int physical)
{
    const uint8_t *from = reinterpret_cast<const uint8_t *>(static_cast<uintptr_t>(at));
    assert(!physical && bytes && from >= srcFrom && from + bytes <= srcTo);     // never past the frame's memory
    cleared += bytes;
}

#include "surface_screen_copy.h"
using namespace surfaceScreenCopy;

static Crew crew;
static void *helper(void *who) { help(crew, static_cast<unsigned>(reinterpret_cast<uintptr_t>(who))); return nullptr; }
static uint32_t seed = 12345;
static uint32_t any() { seed = seed * 1664525u + 1013904223u; return seed >> 8; }

int main()
{
    signal(SIGALRM, [](int) { fputs("FAIL: a thread waits for a wake-up that never comes\n", stderr); _exit(1); });
    alarm(600);
    const bool quick = getenv("SURFACE_COPY_QUICK") != nullptr;   // the thread sanitizer's run: the small sizes
    static IOLock lock = {PTHREAD_MUTEX_INITIALIZER, false, nullptr};
    crew.lock = &lock;
    const unsigned kHelpers = 5;
    pthread_t thread[kHelpers];
    for (unsigned k = 0; k < kHelpers; ++k) {
        assert(!pthread_create(&thread[k], nullptr, helper, reinterpret_cast<void *>(static_cast<uintptr_t>(k + 1))));
        ++crew.helpers;                                     // as the kernel file counts them: after each start
    }
    std::vector<uint8_t> half(32768), byte(256);
    for (unsigned k = 0; k < 32768; ++k) half[k] = static_cast<uint8_t>(k * 7u >> 4);
    for (unsigned k = 0; k < 256; ++k) byte[k] = static_cast<uint8_t>(255u - k);
    const struct { uint32_t width, height, srcPad, dstPad; unsigned times; } sizes[] = {
        {3840, 2160, 0, 0, 2}, {2560, 1440, 64, 0, 3}, {1001, 37, 12, 8, 40}, {64, 16, 0, 4, 40}, {7, 1, 0, 0, 40}, {16, 400, 8, 0, 40}};
    unsigned jobs = 0;
    uint64_t helped = 0;
    for (const auto &size : sizes) {
        for (unsigned kind = 0; kind < 3; ++kind) {         // half-float; 8 bits as they are; 8 bits through a table
            const bool isHalf = kind == 0;
            const uint64_t srcStride = static_cast<uint64_t>(size.width) * (isHalf ? 8 : 4) + size.srcPad, dstStride = static_cast<uint64_t>(size.width) * 4 + size.dstPad;
            std::vector<uint8_t> src(srcStride * size.height), dst(dstStride * size.height), want(dstStride * size.height);
            srcFrom = src.data();
            srcTo = src.data() + src.size();
            for (unsigned time = 0; time < size.times; ++time) {
                for (unsigned allowed = 0; allowed <= kHelpers + 1; ++allowed) {
                    if (size.width > 2000 && (quick || allowed % 3)) continue;  // the large frames: 0, 3 and 6 helpers allowed
                    for (size_t k = 0; k < src.size(); k += 1 + any() % 3) src[k] = static_cast<uint8_t>(any());
                    memset(dst.data(), 0xa5, dst.size());
                    memset(want.data(), 0xa5, want.size());
                    for (uint32_t y = 0; y < size.height; ++y) {
                        for (uint32_t x = 0; x < size.width; ++x) {
                            uint8_t out[4] = {0, 0, 0, 0xff};                   // blue, green, red, unused
                            const uint8_t *p = src.data() + y * srcStride + x * (isHalf ? 8 : 4);
                            if (isHalf) {
                                for (unsigned c = 0; c < 3; ++c) {
                                    const unsigned v = p[2 * c] | p[2 * c + 1] << 8;
                                    out[2 - c] = v & 0x8000 ? 0 : half[v];
                                }
                            } else if (kind == 2) {
                                for (unsigned c = 0; c < 3; ++c) out[c] = byte[p[c]];
                            } else {
                                memcpy(out, p, 4);
                            }
                            memcpy(want.data() + y * dstStride + x * 4, out, 4);
                        }
                    }
                    const Job job = {src.data(), dst.data(), srcStride, dstStride, size.width, size.height, isHalf, isHalf ? half.data() : kind == 2 ? byte.data() : nullptr, 0, 0, nullptr, nullptr, 0, 0};
                    uint32_t before[8];
                    pthread_mutex_lock(&lock.mutex);
                    memcpy(before, crew.took, sizeof(before));
                    pthread_mutex_unlock(&lock.mutex);
                    cleared = 0;
                    run(crew, job, allowed);
                    // Back only when every row is done: the result is whole at once, the padding is untouched, every row's memory was
                    // cleared once, every slice was done by somebody who was allowed, and nothing is left to take.
                    assert(!memcmp(dst.data(), want.data(), dst.size()));
                    const uint32_t each = size.height / 24 > 16 ? size.height / 24 : 16, slices = (size.height + each - 1) / each;
                    uint64_t bytes = 0;
                    for (uint32_t s = 0; s < slices; ++s) {
                        const uint32_t from = s * each, to = s + 1 == slices ? size.height : from + each;
                        bytes += (to - from - 1) * srcStride + static_cast<uint64_t>(size.width) * (isHalf ? 8 : 4);
                    }
                    assert(cleared == bytes);
                    pthread_mutex_lock(&lock.mutex);
                    uint32_t done = 0;
                    for (unsigned who = 0; who < 8; ++who) {
                        const uint32_t did = crew.took[who] - before[who];
                        assert(!did || who <= (allowed < kHelpers ? allowed : kHelpers));
                        done += did;
                        if (who) helped += did;
                    }
                    assert(done == slices && !crew.left && !crew.slices);
                    pthread_mutex_unlock(&lock.mutex);
                    ++jobs;
                }
            }
        }
    }
    // Frames of another size than the picture (kern.surface_screen_sizes): each thread fits its rows of the picture with working
    // lines of its own. The result is held against SurfaceScale.h's own fitting of the whole frame by one thread (the built-in
    // screen's, which runs on the device), given the plain conversion above as its row converter.
    const struct { uint32_t srcWidth, srcHeight, width, height, srcPad, dstPad; unsigned times; } fits[] = {
        {5120, 2880, 3840, 2160, 0, 0, 1}, {4608, 2592, 3840, 2160, 64, 0, 1}, {1920, 1080, 3840, 2160, 0, 0, 1}, {640, 360, 480, 270, 12, 8, 12},
        {333, 77, 200, 50, 4, 4, 12}, {100, 40, 100, 30, 0, 0, 12}, {64, 64, 128, 128, 0, 4, 12}, {9, 3, 7, 1, 0, 0, 12}, {8192, 20, 4096, 17, 0, 0, 3}};
    unsigned fitJobs = 0, partJobs = 0;
    std::vector<uint32_t> work((kHelpers + 1) * static_cast<size_t>(kWorkWords) + 2), column(surfaceScale::kMost + 2);
    surfaceScale::Lines *lines = static_cast<surfaceScale::Lines *>(calloc(1, sizeof(surfaceScale::Lines)));
    assert(lines);
    for (const auto &size : fits) {
        for (unsigned kind = 0; kind < 3; ++kind) {
            const bool isHalf = kind == 0;
            const uint32_t pixel = isHalf ? 8 : 4;
            const uint64_t srcStride = static_cast<uint64_t>(size.srcWidth) * pixel + size.srcPad, dstStride = static_cast<uint64_t>(size.width) * 4 + size.dstPad;
            std::vector<uint8_t> src(srcStride * size.srcHeight), dst(dstStride * size.height), want(dstStride * size.height);
            srcFrom = src.data();
            srcTo = src.data() + src.size();
            for (unsigned time = 0; time < size.times; ++time) {
                for (unsigned allowed = 0; allowed <= kHelpers; ++allowed) {
                    if (size.width > 2000 && (quick || allowed % 5)) continue;
                    for (size_t k = 0; k < src.size(); k += 1 + any() % 3) src[k] = static_cast<uint8_t>(any());
                    memset(dst.data(), 0xa5, dst.size());
                    memset(want.data(), 0xa5, want.size());
                    auto plain = [&](const uint8_t *from, uint32_t *to, uint32_t width) {
                        for (uint32_t x = 0; x < width; ++x) {
                            uint8_t out[4] = {0, 0, 0, 0xff};
                            const uint8_t *q = from + x * pixel;
                            if (isHalf) {
                                for (unsigned c = 0; c < 3; ++c) {
                                    const unsigned v = q[2 * c] | q[2 * c + 1] << 8;
                                    out[2 - c] = v & 0x8000 ? 0 : half[v];
                                }
                            } else if (kind == 2) {
                                for (unsigned c = 0; c < 3; ++c) out[c] = byte[q[c]];
                            } else {
                                memcpy(out, q, 4);
                                out[3] = 0xff;
                            }
                            memcpy(&to[x], out, 4);
                        }
                        return true;
                    };
                    lines->columnsFrom = lines->columnsTo = 0;
                    assert(surfaceScale::rows(*lines, want.data(), want.size(), dstStride, size.width, size.height, src.data(), src.size(), srcStride, size.srcWidth, size.srcHeight, pixel, plain));
                    work.front() = work.back() = column.front() = column.back() = 0x5eed5eed;   // nothing is written before or behind the working lines
                    columns(column.data() + 1, size.srcWidth, size.width);
                    const Job job = {src.data(), dst.data(), srcStride, dstStride, size.width, size.height, isHalf, isHalf ? half.data() : kind == 2 ? byte.data() : nullptr,
                                     size.srcWidth, size.srcHeight, work.data() + 1, column.data() + 1, 0, 0};
                    assert(fitted(job));
                    cleared = 0;
                    run(crew, job, allowed);
                    assert(!memcmp(dst.data(), want.data(), dst.size()));
                    assert(cleared && work.front() == 0x5eed5eed && work.back() == 0x5eed5eed && column.front() == 0x5eed5eed && column.back() == 0x5eed5eed);
                    pthread_mutex_lock(&lock.mutex);
                    assert(!crew.left && !crew.slices);
                    pthread_mutex_unlock(&lock.mutex);
                    // The same picture in parts, as of a frame too large to be mapped whole: each part is given a copy of nothing but the
                    // rows sourceRows names, at the very end of its memory, so a row too many would be read from outside it.
                    if (size.height >= 48) {
                        memset(dst.data(), 0xa5, dst.size());
                        const unsigned parts = 3;
                        for (unsigned part = 0; part < parts; ++part) {
                            Job some = job;
                            some.from = size.height / parts * part;
                            some.to = part + 1 == parts ? size.height : size.height / parts * (part + 1);
                            uint32_t first = 0, count = 0;
                            sourceRows(some, some.from, some.to, &first, &count);
                            assert(count && first + count <= size.srcHeight && (part || !first) && (part + 1 < parts || first + count == size.srcHeight));
                            const size_t at = static_cast<size_t>(srcStride * first), bytes = static_cast<size_t>(srcStride * (count - 1u) + static_cast<uint64_t>(size.srcWidth) * pixel);
                            std::vector<uint8_t> window(src.begin() + static_cast<ptrdiff_t>(at), src.begin() + static_cast<ptrdiff_t>(at + bytes));
                            window.shrink_to_fit();
                            srcFrom = window.data();
                            srcTo = window.data() + window.size();
                            some.src = reinterpret_cast<const uint8_t *>(reinterpret_cast<uintptr_t>(window.data()) - at);
                            run(crew, some, allowed);
                            ++partJobs;
                        }
                        srcFrom = src.data();
                        srcTo = src.data() + src.size();
                        assert(!memcmp(dst.data(), want.data(), dst.size()));
                    }
                    ++fitJobs;
                }
            }
        }
    }
    free(lines);
    // A frame of the picture's own size with the sizes named is the plain copy.
    {
        const Job same = {nullptr, nullptr, 0, 0, 3840, 2160, true, nullptr, 3840, 2160, nullptr, nullptr, 0, 0};
        assert(!fitted(same));
    }
    assert(helped && fitJobs && partJobs);                              // the helpers did take part
    IOLockLock(&lock);
    crew.quit = true;
    IOLockWakeup(&lock, &crew.next, false);
    IOLockUnlock(&lock);
    for (unsigned k = 0; k < kHelpers; ++k) pthread_join(thread[k], nullptr);
    assert(!lock.sleepers);
    printf("PASS: the external screen's frame by several threads: %u jobs (half-float, 8 bits, 8 bits through a table; six sizes; 0 to %u helpers allowed), each whole and right; %u more of a frame fitted onto a picture of another size, as the built-in screen's fitting makes it; "
           "%llu slices done by helpers, no wake-up lost\n", jobs, kHelpers + 1, fitJobs, static_cast<unsigned long long>(helped));
    return 0;
}
