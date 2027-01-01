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
                    const Job job = {src.data(), dst.data(), srcStride, dstStride, size.width, size.height, isHalf, isHalf ? half.data() : kind == 2 ? byte.data() : nullptr};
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
    assert(helped);                                         // the helpers did take part
    IOLockLock(&lock);
    crew.quit = true;
    IOLockWakeup(&lock, &crew.next, false);
    IOLockUnlock(&lock);
    for (unsigned k = 0; k < kHelpers; ++k) pthread_join(thread[k], nullptr);
    assert(!lock.sleepers);
    printf("PASS: the external screen's frame by several threads: %u jobs (half-float, 8 bits, 8 bits through a table; six sizes; 0 to %u helpers allowed), each whole and right, "
           "%llu slices done by helpers, no wake-up lost\n", jobs, kHelpers + 1, static_cast<unsigned long long>(helped));
    return 0;
}
