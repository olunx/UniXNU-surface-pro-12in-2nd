// SPDX-License-Identifier: BSD-2-Clause-Patent
// The installer: the running system, from the USB system disk onto the internal one, beside Windows (branch optim, 2026-12-24).
//
//     sudo sysctl kern.surface_inner=1    look: where could it go (SurfaceUfs.cpp)
//     sudo sysctl kern.surface_inner=2    plan: how large everything is, how large the partitions have to be, does it fit. Reads only.
//     sudo sysctl kern.surface_inner=3    copy. Refused while the gate is shut (SurfaceInner.h, SURFACE_INNER_WRITES)
//     sysctl kern.surface_inner_percent   how far; 100 done, -1 nothing has been asked, -2 it ended with an error (the log says which)
//
// macOS goes on running from the USB disk meanwhile. What is copied: the system images (partition 2), the logs' partition with the
// wireless firmware, the Data as it is at the end of the copy (SurfaceDataSource.h), and last the loader's volume, which the Mac's tool has laid
// down on the USB disk (make-surface-usb-disk.py --update-loader --for-internal). Every piece is read back and compared. The USB disk is only read.
// The internal disk starts nothing by this alone: the firmware is told about the new loader by the loader's own menu (patches/loader/First.c).
#include "SurfaceDataSource.h"
#include <IOKit/IOLib.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#pragma clang diagnostic ignored "-Wformat-security"
// The words of the log lines stay out of the kernel's constant text, which is short of room (SurfaceAudio.cpp tells why).
#define IOLog(words, ...) do { if (0) (IOLog)(words, ##__VA_ARGS__); static char surface_words_[] __attribute__((section("__DATA,__data"))) = words; (IOLog)(surface_words_, ##__VA_ARGS__); } while (0)

namespace {
constexpr uint64_t kLogs = (1088ull << 20) / INNER_BLOCK;   // the logs, the note and the wireless firmware (FW_OFFSET + FW_LIMIT in the Mac's tool)
volatile uint32_t gBusy;
volatile int gPercent = -1;
uint64_t gAll, gBefore[INNER_REGIONS];

unsigned gigabytes(uint64_t blocks) { return static_cast<unsigned>((blocks * INNER_BLOCK + 999999999) / 1000000000); }

struct Plain { uint64_t base; };
int plainRead(void *c, uint64_t block, uint32_t count, uint8_t *out) { return surfaceCopyRead(static_cast<Plain *>(c)->base + block, count, out) ? 0 : 1; }

void progress(void *, unsigned region, uint64_t done)
{
    static unsigned told;
    const uint64_t sum = gBefore[region] + done;
    const int percent = gAll ? static_cast<int>(sum >= gAll ? 99 : sum * 100 / gAll) : 0;
    if (percent < 10) told = percent < static_cast<int>(told) ? 0 : told;
    gPercent = percent;
    if (static_cast<unsigned>(percent) / 10 != told / 10) IOLog("Surface install: %d%%, %u GB\n", percent, gigabytes(sum));
    told = static_cast<unsigned>(percent);
}

const char *words(int r)
{
    static const char *const text[] = {"done", "the disk did not do what was asked", "no partition table", "the partition table does not check out", "its two copies differ",
        "there is no partition of this port's on the internal disk", "a type of this port's is there twice", "a partition of this port's reaches into another", "too small",
        "no store", "what was read back is not what was written", "the USB disk did not give its blocks", "a write outside the partition was refused", "the Data changes faster than it can be copied"};
    return r <= 0 && -r < static_cast<int>(sizeof(text) / sizeof(text[0])) ? text[-r] : "?";
}

int install(bool copy)
{
    SurfaceCopySizes from;
    if (!surfaceCopySizes(&from) || !from.rootBlocks) {
        IOLog("Surface install: this start is not from a USB system disk with logs of its own\n");
        return INNER_SOURCE;
    }
    if (!from.dataBlocks) {
        IOLog("Surface install: this start keeps its Data in memory only; there is none to copy\n");
        return INNER_SOURCE;
    }
    uint8_t *scratch = static_cast<uint8_t *>(IOMallocData((2 * INNER_PIECE + 1) * INNER_BLOCK));
    if (!scratch) return INNER_IO;
    uint8_t *bits = nullptr, *watch = nullptr;
    const uint64_t watchBytes = (from.dataBlocks + 7) / 8;
    SurfaceDataSource data = {};
    Plain root = {from.root}, logs = {from.logs}, image = {from.logs + INNER_IMAGE_AT / INNER_BLOCK + 1};
    uint32_t imageBlocks = 0, imageSum = 0, diskBlocks = 0;
    ufs *u = nullptr;
    inner_place place = {};
    inner_io io = {};
    const uint64_t need[INNER_REGIONS] = {from.rootBlocks, kLogs, from.dataBlocks};
    uint64_t room[INNER_REGIONS] = {}, missing = 0;
    IOPMDriverAssertionID awake = kIOPMUndefinedDriverAssertionID;
    int r = INNER_OK;
    do {
        if (!surfaceCopyRead(from.data, 1, scratch) || !data.look(from.data, from.dataBlocks, scratch)) {
            IOLog("Surface install: the Data's store is not read as expected\n");
            r = INNER_SOURCE;
            break;
        }
        const bool haveImage = surfaceCopyRead(image.base - 1, 1, scratch) && !inner_image(scratch, &imageBlocks, &imageSum);
        IOLog("Surface install: to copy: system %u GB, logs and firmware %u GB, Data's window %u GB; loader's volume %s, %u MB\n", gigabytes(from.rootBlocks), gigabytes(kLogs),
              gigabytes(from.dataBlocks), haveImage ? "ready" : "NOT on the USB disk (update it with --for-internal)", imageBlocks / 256);
        IOLog("Surface install: the store's partition needs %u GB, better %u GB; the loader's 1 GB\n", gigabytes(from.rootBlocks + kLogs + from.dataBlocks + 1024),
              gigabytes(from.rootBlocks + kLogs + from.dataBlocks + 1024) + 9);
        u = surface_ufs_open(&diskBlocks);
        if (!u) { IOLog("Surface install: the internal disk is not reached\n"); r = INNER_IO; break; }
        io = surface_inner_io(u);
        r = inner_find(&io, diskBlocks, scratch, &place);
        IOLog("Surface install: the internal disk: %d, %s\n", r, r ? words(r) : "this port's partition is there");
        if (r) break;
        r = inner_rooms(place.store_blocks, need, room, &missing);
        if (r) { IOLog("Surface install: the store's partition is %u GB too small\n", gigabytes(missing)); break; }
        if (!haveImage || place.loader_blocks < imageBlocks) {
            IOLog("Surface install: the loader's volume (%u MB) has %s\n", imageBlocks / 256, !haveImage ? "not been laid down" : "no partition large enough");
            r = INNER_SMALL;
            break;
        }
        IOLog("Surface install: it fits: system %u GB, logs %u GB, Data %u GB\n", gigabytes(room[0]), gigabytes(room[1]), gigabytes(room[2]));
        if (!copy) { IOLog("Surface install: a plan only: nothing was written\n"); break; }

        bits = data.maps ? static_cast<uint8_t *>(IOMallocZeroData(data.maps * INNER_BLOCK)) : nullptr;
        watch = static_cast<uint8_t *>(IOMallocZeroData(watchBytes));
        if ((data.maps && !bits) || !watch) { r = INNER_IO; break; }
        if (!surface_inner_gate(u, &place, nullptr, SURFACE_GATE_STORE)) {
            IOLog("Surface install: writing to the internal disk is shut in this build; nothing was written\n");
            r = INNER_RANGE;
            break;
        }
        awake = IOService::getPMRootDomain()->createPMAssertion(kIOPMDriverAssertionCPUBit, kIOPMDriverAssertionLevelOn, IOService::getPMRootDomain(), "org.surface.install");
        surfaceDataWatch(watch);
        if (!data.begin(bits)) { r = INNER_SOURCE; break; }
        gBefore[INNER_SYSTEM] = 0;
        gBefore[INNER_LOGS] = from.rootBlocks;
        gBefore[INNER_DATA] = from.rootBlocks + kLogs;
        gAll = gBefore[INNER_DATA] + data.wanted;
        IOLog("Surface install: copying %u GB\n", gigabytes(gAll));
        const inner_source source[INNER_REGIONS] = {{&root, from.rootBlocks, plainRead, nullptr, nullptr, nullptr, nullptr}, {&logs, kLogs, plainRead, nullptr, nullptr, nullptr, nullptr}, data.source()};
        r = inner_install(&io, &place, source, room, scratch, progress, nullptr);
        surfaceDataWatch(nullptr);
        IOLog("Surface install: system, logs and Data: %d, %s\n", r, words(r));
        if (r) break;
        if (!surface_inner_gate(u, &place, nullptr, SURFACE_GATE_LOADER)) { r = INNER_RANGE; break; }
        const inner_source volume = {&image, imageBlocks, plainRead, nullptr, nullptr, nullptr, nullptr};
        r = inner_loader(&io, &place, &volume, imageSum, scratch);
        IOLog("Surface install: the loader's volume: %d, %s\n", r, words(r));
    } while (false);
    if (watch) surfaceDataWatch(nullptr);
    if (awake != kIOPMUndefinedDriverAssertionID) IOService::getPMRootDomain()->releasePMAssertion(awake);
    if (u) {
        IOLog("Surface install: write commands sent %u, turned away %u\n", u->written, u->refused);
        surface_ufs_close(u);
    }
    if (bits) IOFreeData(bits, data.maps * INNER_BLOCK);
    if (watch) IOFreeData(watch, watchBytes);
    IOFreeData(scratch, (2 * INNER_PIECE + 1) * INNER_BLOCK);
    return r;
}

void body(void *copy, wait_result_t)
{
    const int r = install(copy != nullptr);
    gPercent = r ? -2 : copy ? 100 : -1;
    IOLog("Surface install: %s (%d)\n", r ? words(r) : copy ? "the internal disk holds this system" : "it would work", r);
    __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}
}  // namespace

extern "C" int surface_inner_look(void);
extern "C" int surface_inner_percent(void) { return gPercent; }

// kern.surface_inner (surface_optim_ctl.c). 0: started, 1: something of the kind is running, 2: shut in this build.
extern "C" int surface_inner_do(int what)
{
    if (what == 1) return surface_inner_look();
    if (what == 3 && !SURFACE_INNER_WRITES) {
        IOLog("Surface install: writing to the internal disk is shut in this build\n");
        return 2;
    }
    uint32_t idle = 0;
    if (!__atomic_compare_exchange_n(&gBusy, &idle, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 1;
    gPercent = 0;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, reinterpret_cast<void *>(uintptr_t(what == 3)), &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
        return 0;
    }
    __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
    return 1;
}

// kern.surface_windows: 1: the next start goes to Windows, once; 0: it does not after all. The loader reads the note (patches/loader/Once.c).
extern "C" int surface_windows_next(int on)
{
    uint8_t *block = static_cast<uint8_t *>(IOMallocData(INNER_BLOCK));
    if (!block) return 1;
    clock_sec_t seconds = 0;
    clock_usec_t micro = 0;
    clock_get_calendar_microtime(&seconds, &micro);
    inner_once_pack(static_cast<uint64_t>(seconds) * 1000000 + micro + 1, on ? 1 : 0, block);
    const bool ok = surfaceOnceWrite(block);
    IOFreeData(block, INNER_BLOCK);
    IOLog("Surface: the next start goes to %s: %s\n", on ? "Windows, once" : "macOS", ok ? "noted on the system disk" : "NOT noted");
    return ok ? 0 : 1;
}
