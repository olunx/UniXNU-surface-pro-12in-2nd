// SPDX-License-Identifier: BSD-2-Clause-Patent
// The internal disk beside Windows (branch optim): putting the running system there, bringing a later version onto it, and taking its logs along.
//
//     sudo sysctl kern.surface_inner=1    look: where could it go (SurfaceUfs.cpp)
//     sudo sysctl kern.surface_inner=2    plan: how large everything is, how large the partitions have to be, does it fit, what an update would change.
//                                         Reads only.
//     sudo sysctl kern.surface_inner=3    install. Refused when there is a system with its Data already
//     sudo sysctl kern.surface_inner=4    update: the system that was started from the USB disk, tried out, goes onto the internal disk; the Data and the
//                                         logs there stay as they are
//     sudo sysctl kern.surface_inner=9    install over what is there: its Data is lost
//     sysctl kern.surface_logs_copy=1     the internal disk's logs onto the USB system disk (below)
//     sysctl kern.surface_inner_percent   how far; 100 done, -1 nothing has been asked, -2 it ended with an error (the log says which)
//
// 3, 4 and 9 write to the internal disk and are refused while the gate is shut (SurfaceInner.h, SURFACE_INNER_WRITES).
//
// Install and update run in a start from the USB disk, and macOS goes on running from it meanwhile. What an installation copies: the system
// images (partition 2), the logs' partition with the wireless firmware, the Data as it is at the end of the copy (SurfaceDataSource.h), and last the
// loader's volume, which the Mac's tool has laid down on the USB disk (make-surface-usb-disk.py --update-loader --for-internal). An
// update copies the images only if they are others, the wireless firmware and the note about the build if they differ, and the loader's volume
// always. Every piece is read back and compared. The USB disk is only read. If an update is cut off, the internal disk starts no macOS until
// it has been repeated (the firmware goes on to Windows); its Data is not touched by any of it.
// The internal disk starts nothing by this alone: the firmware is told about the new loader by the loader's own menu (patches/loader/First.c).
//
// The logs: in a start from the USB disk they are read from the internal disk, which is the way when that one does not start any more; in a start from the
// internal disk the USB disk is plugged in as an ordinary one, found by its partitions, and written past the file systems. Either way they lie on it
// where make-surface-usb-disk.py --dump-log finds them on the Mac. The internal disk is only read, so this needs no gate.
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
        "no store", "what was read back is not what was written", "the source did not give its blocks", "a write outside the partition was refused", "the Data changes faster than it can be copied",
        "the Data there was begun from another first-install volume than this system's (add-macos-account.py was run again)", "there is a system with its Data already; 4 updates it, 9 replaces it and its Data",
        "no USB system disk of this port's is plugged in"};
    return r <= 0 && -r < static_cast<int>(sizeof(text) / sizeof(text[0])) ? text[-r] : "?";
}

// The update. imageBlocks 0: the loader's volume has not been laid down on the USB disk.
int update(ufs *u, const inner_io &io, const inner_place &place, const SurfaceCopySizes &from, uint32_t imageBlocks, uint32_t imageSum, uint8_t *scratch, bool write)
{
    Plain root = {from.root}, wireless = {from.logs + INNER_WIRELESS_AT / INNER_BLOCK}, note = {from.logs + INNER_NOTE_AT / INNER_BLOCK}, image = {from.logs + INNER_IMAGE_AT / INNER_BLOCK + 1};
    const inner_source images = {&root, from.rootBlocks, plainRead, nullptr, nullptr, nullptr, nullptr}, radio = {&wireless, (64u << 20) / INNER_BLOCK, plainRead, nullptr, nullptr, nullptr, nullptr},
        words_ = {&note, 1, plainRead, nullptr, nullptr, nullptr, nullptr}, volume = {&image, imageBlocks, plainRead, nullptr, nullptr, nullptr, nullptr};
    uint8_t *head = static_cast<uint8_t *>(IOMallocData(INNER_BLOCK));
    inner_store store = {};
    int changes = 0, r = !head || !surfaceCopyRead(from.data, 1, head) ? INNER_SOURCE : inner_update_check(&io, &place, &images, head, scratch, &store, &changes);
    do {
        if (r) { IOLog("Surface update: %s; nothing was written\n", words(r)); break; }
        if (!imageBlocks || imageBlocks > place.loader_blocks) {
            IOLog("Surface update: the loader's volume (%u MB) %s; nothing was written\n", imageBlocks / 256, imageBlocks ? "is larger than its partition" : "is NOT on the USB disk (update it with --for-internal)");
            r = INNER_SMALL;
            break;
        }
        IOLog("Surface update: the system images %s (%u GB), the loader's volume %u MB; Data and logs stay\n", changes ? "change" : "stay", gigabytes(from.rootBlocks), imageBlocks / 256);
        if (!write) { IOLog("Surface update: a plan only: nothing was written\n"); break; }
        gBefore[INNER_SYSTEM] = 0;
        gAll = (changes ? from.rootBlocks : 0) + imageBlocks;
        // New images under the old kernel would be a mixture: then there is nothing to start until both are there.
        if (changes) {
            r = surface_inner_gate(u, &place, nullptr, SURFACE_GATE_LOADER) ? inner_loader_off(&io, &place, scratch) : INNER_RANGE;
            if (r) break;
        }
        r = surface_inner_gate(u, &place, nullptr, SURFACE_GATE_STORE) ? inner_update(&io, &place, &images, &radio, &words_, head, scratch, progress, nullptr) : INNER_RANGE;
        IOLog("Surface update: system and firmware: %d, %s\n", r, words(r));
        if (r) break;
        r = surface_inner_gate(u, &place, nullptr, SURFACE_GATE_LOADER) ? inner_loader(&io, &place, &volume, imageSum, scratch) : INNER_RANGE;
        IOLog("Surface update: the loader's volume: %d, %s\n", r, words(r));
    } while (false);
    if (head) IOFreeData(head, INNER_BLOCK);
    return r;
}

enum Task : unsigned { kPlan = 2, kInstall = 3, kUpdate = 4, kLogsCopy = 5, kAnew = 9 };

int install(Task task)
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
        // What is there already decides between the two ways.
        inner_store made = {};
        const bool there = !inner_open(&io, &place, scratch, &made) && made.region[INNER_DATA].state == INNER_COMPLETE;
        if (there && (task == kPlan || task == kUpdate)) {
            r = update(u, io, place, from, haveImage ? imageBlocks : 0, imageSum, scratch, task == kUpdate);
            break;
        }
        if (task == kUpdate) { r = INNER_NO_STORE; IOLog("Surface install: there is no system on the internal disk to update; 3 installs one\n"); break; }
        if (there && task != kAnew) { r = INNER_THERE; break; }
        r = inner_rooms(place.store_blocks, need, room, &missing);
        if (r) { IOLog("Surface install: the store's partition is %u GB too small\n", gigabytes(missing)); break; }
        // The store's side first, by itself: build 2dcf9b2's plan on the machine ended in "too small" for a store of 315 GB, where only the
        // loader's volume was not on the USB disk yet.
        IOLog("Surface install: the store fits: system %u GB, logs %u GB, Data %u GB\n", gigabytes(room[0]), gigabytes(room[1]), gigabytes(room[2]));
        if (!haveImage || place.loader_blocks < imageBlocks) {
            IOLog("Surface install: what is missing is the loader's volume (%u MB): it has %s\n", imageBlocks / 256,
                  !haveImage ? "not been laid down on the USB disk (update the disk with --for-internal)" : "no partition large enough");
            r = INNER_SMALL;
            break;
        }
        IOLog("Surface install: it fits, the loader's volume too (%u MB)\n", imageBlocks / 256);
        if (task == kPlan) { IOLog("Surface install: a plan only: nothing was written\n"); break; }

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

// Blocks of 4096 bytes of a USB disk whose own are of 512, for surface_inner.c. window: the only place that may be written.
struct Stick { void *disk; uint64_t window; };
bool stickMove(const Stick &s, uint64_t block, uint32_t count, uint8_t *bytes, bool reading)
{
    while (count) {
        const uint32_t n = count > 16 ? 16 : count;         // 64 KiB
        if (!surface_stick_move(s.disk, block * 8, n * 8, bytes, reading)) return false;
        block += n;
        bytes += n * INNER_BLOCK;
        count -= n;
    }
    return true;
}
inner_io stickIo(Stick *s)
{
    inner_io io = {};
    io.ctx = s;
    io.read = [](void *c, uint64_t block, uint32_t count, uint8_t *out) { return stickMove(*static_cast<Stick *>(c), block, count, out, true) ? 0 : 1; };
    io.write = [](void *c, uint64_t block, uint32_t count, const uint8_t *in) {
        const Stick &t = *static_cast<Stick *>(c);
        if (!t.window || block < t.window || count > INNER_TAKEN_BLOCKS || block - t.window > INNER_TAKEN_BLOCKS - count) return 1;
        return stickMove(t, block, count, const_cast<uint8_t *>(in), false) ? 0 : 1;
    };
    io.flush = [](void *c) { return surface_stick_sync(static_cast<Stick *>(c)->disk) ? 0 : 1; };
    return io;
}

int logsCopy()
{
    uint64_t here = 0;
    bool fromInner = false;
    if (!surfaceLogsPlace(&here, &fromInner)) return INNER_SOURCE;
    uint8_t *scratch = static_cast<uint8_t *>(IOMallocData((2 * INNER_PIECE + 1) * INNER_BLOCK));
    if (!scratch) return INNER_IO;
    clock_sec_t seconds = 0;
    clock_usec_t micro = 0;
    clock_get_calendar_microtime(&seconds, &micro);
    inner_io running = {};                                  // the disk this system runs from
    running.read = [](void *, uint64_t block, uint32_t count, uint8_t *out) { return surfaceCopyRead(block, count, out) ? 0 : 1; };
    gBefore[INNER_LOGS] = 0;
    gAll = INNER_TAKEN_BLOCKS;
    int r = INNER_NO_USB;
    if (fromInner) {
        for (unsigned place = 0; place < kSurfaceSticks && r == INNER_NO_USB; ++place) {
            uint64_t blocks = 0, logs = 0;
            uint32_t size = 0;
            Stick stick = {surface_stick_hold(place, &blocks, &size), 0};
            if (!stick.disk) continue;
            const inner_io to = stickIo(&stick);
            if (size == 512 && !inner_usb_find(&to, blocks, scratch, &logs)) {
                stick.window = logs + INNER_TAKEN_AT / INNER_BLOCK;
                r = inner_take_logs(&running, here, &to, stick.window, uint64_t(seconds), scratch, progress, nullptr);
            }
            surface_stick_drop(stick.disk);
        }
    } else {
        uint32_t blocks = 0;
        inner_place place = {};
        inner_store store = {};
        ufs *u = surface_ufs_open(&blocks);
        if (u) {
            const inner_io from = surface_inner_io(u);
            static uint64_t window;                         // of the USB disk
            window = here + INNER_TAKEN_AT / INNER_BLOCK;
            running.write = [](void *, uint64_t block, uint32_t count, const uint8_t *in) { return block >= window && surfaceTakenWrite(block - window, count, in) ? 0 : 1; };
            running.flush = [](void *) { return surfaceTakenSync() ? 0 : 1; };
            r = inner_find(&from, blocks, scratch, &place);
            if (!r) r = inner_open(&from, &place, scratch, &store);
            if (!r && store.region[INNER_LOGS].state != INNER_COMPLETE) r = INNER_NO_STORE;
            if (!r) r = inner_take_logs(&from, place.store_first + store.region[INNER_LOGS].first, &running, window, uint64_t(seconds), scratch, progress, nullptr);
            surface_ufs_close(u);
        } else {
            r = INNER_IO;
        }
    }
    IOFreeData(scratch, (2 * INNER_PIECE + 1) * INNER_BLOCK);
    IOLog("Surface logs: the internal disk's logs onto the USB system disk: %d, %s\n", r, words(r));
    return r;
}

volatile int gLogs;                                         // 0 not asked for, 1 on its way, 2 done, -1 no USB system disk, -2 failed
void body(void *what, wait_result_t)
{
    const Task task = static_cast<Task>(reinterpret_cast<uintptr_t>(what));
    const int r = task == kLogsCopy ? logsCopy() : install(task);
    gPercent = r ? -2 : task == kPlan ? -1 : 100;
    if (task == kLogsCopy) gLogs = !r ? 2 : r == INNER_NO_USB ? -1 : -2;
    else IOLog("Surface install: %s (%d)\n", r ? words(r) : task == kPlan ? "it would work" : "the internal disk holds this system", r);
    __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}

// 0: started, 1: something of the kind is running.
int begin(Task task)
{
    uint32_t idle = 0;
    if (!__atomic_compare_exchange_n(&gBusy, &idle, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 1;
    gPercent = 0;
    if (task == kLogsCopy) gLogs = 1;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, reinterpret_cast<void *>(uintptr_t(task)), &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
        return 0;
    }
    if (task == kLogsCopy) gLogs = -2;
    __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
    return 1;
}
}  // namespace

extern "C" int surface_inner_look(void);
extern "C" int surface_inner_percent(void) { return gPercent; }

// kern.surface_inner (surface_optim_ctl.c). 0: started, 1: something of the kind is running, 2: shut in this build, 3: no such thing.
extern "C" int surface_inner_do(int what)
{
    const bool writes = what == kInstall || what == kUpdate || what == kAnew;
    if (what == 1) return surface_inner_look();
    if (!writes && what != kPlan) return 3;
    if (writes && !SURFACE_INNER_WRITES) {
        IOLog("Surface install: writing to the internal disk is shut in this build\n");
        return 2;
    }
    return begin(static_cast<Task>(what));
}
// Does this system run from the internal disk?
extern "C" int surface_inner_running(void)
{
    uint64_t first = 0;
    bool inner = false;
    return surfaceLogsPlace(&first, &inner) && inner;
}
// kern.surface_logs_copy: 1 begins; what it reads is gLogs.
extern "C" int surface_logs_copy(int go) { return go ? begin(kLogsCopy) : gLogs; }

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
