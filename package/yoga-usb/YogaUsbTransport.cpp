// SPDX-License-Identifier: MIT
#include "YogaUsbTransport.h"
#include "usb_msc.h"
#include "YogaReadCache.h"
#include "SurfaceReadProof.h"
#include "SurfaceSwitch.h"
#include "SurfaceInner.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/task.h>
#include <pexpert/pexpert.h>

extern "C" void yoga_bootlog_start(void);
extern "C" void yoga_display_report(void) __attribute__((weak));
extern "C" void yoga_gpu_power_report(void);
extern "C" void yoga_gpu_cx_probe(void);
extern "C" void surface_gpu_probe(void);
extern "C" void surface_gpu_gmu_boot(void);
extern "C" bool surface_gpu_live_bringup(void);
extern "C" void surface_vm_report(void);
extern "C" void surface_usb_input_report(void);
extern "C" void surface_input_report(void);
extern "C" void surface_perf_report(void);
#include "SurfaceUsb3.h"
extern "C" void surface_gpu_live_report(void);
extern "C" void yoga_cdc_start(void);
extern "C" void surface_sleep_report(void);
extern "C" void surface_busy_report(unsigned report);
extern "C" void surface_gpu_rows_report(void);
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);

namespace {
// Surface Pro 12-inch 2nd Edition (Kalambo). The board DSDT describes the two USB-C ports as the DWC3
// controllers URS0 at 0x0A600000 and URS1 at 0x0A800000; the X1E baseline used 0x0a000000. The firmware
// has enumerated the boot disk, so its controller and PHY are powered when the kernel takes over.
constexpr IOPhysicalAddress kXhciBases[] = {0x0a600000, 0x0a800000};
constexpr unsigned kXhciCount = sizeof(kXhciBases) / sizeof(kXhciBases[0]);

// URS1 (usb_1 at 0x0a800000 in mainline glymur.dtsi) is clocked from the global clock controller at 0x00100000: power domain
// gcc_usb30_sec_gdsc 0xe2010 (bit 31 on), core clock gcc_usb30_sec_master_clk 0xe2024 and bus clocks gcc_cfg_noc_usb3_sec_axi_clk
// 0xe2000 and gcc_aggre_usb3_sec_axi_clk 0xe2004 (bit 31 set: clock off). A controller that is not powered and clocked must not be
// read: such an access can end as an asynchronous error that no guarded read catches. The clock controller itself is always on.
bool surfaceSecondUsbClocked() {
    IODeviceMemory *mmio = IODeviceMemory::withRange(0x001e2000, 0x1000);
    IOMemoryMap *map = mmio ? mmio->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mmio) mmio->release();
    if (!map) {
        printf("Surface USB: controller 1 clocks: map failed\n");
        return false;
    }
    const uintptr_t base = map->getVirtualAddress();
    uint32_t domain = 0, core = ~0u, config = ~0u, bus = ~0u;
    uint64_t esr = 0;
    const bool read = yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(base + 0x10), &domain, &esr) &&
                      yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(base + 0x24), &core, &esr) &&
                      yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(base + 0x00), &config, &esr) &&
                      yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(base + 0x04), &bus, &esr);
    map->release();
    const bool on = read && (domain >> 31) && !(core >> 31) && !(config >> 31) && !(bus >> 31);
    printf("Surface USB: controller 1 clocks: gdsc=0x%x core=0x%x cfg=0x%x aggre=0x%x esr=0x%llx -> %s\n", domain, core, config, bus,
           (unsigned long long)esr, on ? "on, reading it" : "off, not read");
    return on;
}
constexpr IOByteCount kRightXhciBytes = 0x8000;
constexpr IOByteCount kArenaBytes = 1024 * 1024;
constexpr uint32_t kSectorsPerBlock = 4096 / YOGA_USB_SECTOR_BYTES;

yoga_usb_msc storage;
// The system disk, addressed in 512-byte sectors in either case: the USB disk, or in a start with surface-inner=1 the internal one, whose blocks
// are 4096 bytes. Everything asked of it below is whole 4096-byte blocks. Writing to the internal one is the gate's matter (SurfaceInner.h).
struct SystemDisk {
    ufs *inner;
    uint32_t sectors;
    uint8_t *buffer;                                        // YOGA_USB_READ_BYTES: what a write sends
    const uint8_t *in;                                      // where a read's data is afterwards: the same, or readAt (readsSet)
    uint32_t most;                                          // the 4 KiB blocks one read command may ask for: 16, or 32
    bool far;                                               // the internal disk's reads come into readAt (innerReadsSet)
    static constexpr uint32_t k = 4096 / YOGA_USB_SECTOR_BYTES;
    int read(uint32_t lba, uint32_t n)
    {
        if (!inner) return yoga_usb_msc_read(&storage, lba, n);
        if (lba % k || n % k) return -1;
        return far ? ufs_read_far(inner, 0, lba / k, static_cast<uint16_t>(n / k), 4096) : ufs_read(inner, 0, lba / k, static_cast<uint16_t>(n / k), 4096);
    }
    int write(uint32_t lba, uint32_t n) { return inner ? (lba % k || n % k ? -1 : ufs_write(inner, 0, lba / k, static_cast<uint16_t>(n / k), 4096)) : yoga_usb_msc_write(&storage, lba, n); }
    int sync() { return inner ? ufs_flush(inner) : yoga_usb_msc_sync(&storage); }
    void clear() { if (!inner) yoga_usb_msc_clear(&storage); }
} disk;
inner_place innerPlace;
inner_store innerStore;
IOBufferMemoryDescriptor *arena;
IOMemoryMap *registers;
IOLock *ioLock;
uint64_t firstSector;
uint64_t endSector;
bool storageReady;
uint64_t arenaBus;                                         // where the controller sees the arena, for a start after a sleep
struct DiskNap { int why, wake; unsigned starts, stopUs, startUs; bool down, lost; } diskNap;
// The controllers that answered and are clocked (bit n), and the one the disk took: the other is for input devices.
unsigned usableControllers, diskController = kXhciCount, spareController = kXhciCount;
bool busy;
uint64_t logSector;
uint32_t logBlocks;
YogaReadCache readCache;
static_assert(YOGA_USB_READ_BYTES == 16 * 4096, "cache transport chunk");
uint64_t readCount, readBytes, readTime, readWait, readErrors;

bool claimBus()
{
    return !__atomic_exchange_n(&busy, true, __ATOMIC_ACQUIRE);
}

// Normal I/O holds ioLock. Only the nonblocking panic snapshot can still
// own the DMA buffer, and that path never waits for ioLock.
bool claimNormalBus()
{
    for (unsigned ms = 0; ms < 1500; ++ms) {
        if (claimBus()) return true;
        IOSleep(1);
    }
    return claimBus();
}

void releaseBus()
{
    __atomic_store_n(&busy, false, __ATOMIC_RELEASE);
}
}

extern "C" uint32_t xhci_rd32(uintptr_t address)
{
    return *reinterpret_cast<volatile uint32_t *>(address);
}

extern "C" void xhci_wr32(uintptr_t address, uint32_t value)
{
    *reinterpret_cast<volatile uint32_t *>(address) = value;
}

extern "C" uint64_t xhci_rd64(uintptr_t address)
{
    return *reinterpret_cast<volatile uint64_t *>(address);
}

extern "C" void xhci_wr64(uintptr_t address, uint64_t value)
{
    *reinterpret_cast<volatile uint64_t *>(address) = value;
}

// With interrupts masked (the last core on its way into a sleep or out of it, surface_disk_rest) nothing may block.
extern "C" boolean_t ml_get_interrupts_enabled(void);
extern "C" void xhci_delay_us(uint64_t us)
{
    if (us >= 1000 && !ml_get_interrupts_enabled()) {
        for (; us >= 1000; us -= 1000) IODelay(1000);
    } else if (us >= 1000) {
        IOSleep(static_cast<unsigned>(us / 1000));
        us %= 1000;
    }
    if (us) IODelay(static_cast<unsigned>(us));
}

// What the machine slept (SurfaceSleep.cpp): the disk's deadlines do not run on meanwhile.
extern "C" volatile uint64_t surface_slept_ticks;
volatile uint64_t surface_slept_ticks;
extern "C" uint64_t xhci_now_us(void)
{
    uint64_t ticks;
    asm volatile("mrs %0, cntvct_el0" : "=r"(ticks));
    ticks -= surface_slept_ticks;
    // Hamoa's 19.2 MHz architectural counter, independent of the CPU clock.
    return (ticks / 96) * 5 + (ticks % 96) * 5 / 96;
}

// A line a second on the screen while the lanes wait for the disk's cable to be taken out and put back (surface-usb3plug). Since
// round 67 the wait has two halves, the lanes set one way round in each, so the plug goes back the same way both times.
static unsigned gSurfacePlugHalf, gSurfaceLinkedTry;
static void surfacePlugLine(uint32_t left)
{
    if (left > 5) printf("Surface USB3: (%u OF 2) TAKE THE DISK'S CABLE OUT, COUNT TO TWO, PUT IT BACK THE SAME WAY ROUND. %u s\n", gSurfacePlugHalf, left);
    else printf("Surface USB3: (%u OF 2) PUT THE CABLE IN NOW AND LEAVE IT. %u s\n", gSurfacePlugHalf, left);
}
// Round 71: before that, each way round is tried for four seconds with the cable left alone.
static void surfaceLeaveLine(uint32_t left) { printf("Surface USB3: TRYING THE FAST LANES. LEAVE THE CABLE IN. %u s\n", left); }

void innerReadsStart(ufs *u);                                // below, with the USB disk's own

// The start from the internal disk (surface-inner=1): the store of this port's own partition there (surface_inner.h) in the place of the USB disk's
// partitions 2, 4 and 5. Only a store whose system was copied whole is started from. Writing is opened for the logs' and the Data's
// regions alone, and not at all in a build whose gate is shut: such a build does not start from here.
static bool innerStart(const char **reason)
{
    uint32_t blocks = 0;
    ufs *u = surface_ufs_open(&blocks);
    if (!u) { *reason = "Surface internal disk: the controller is not as the firmware leaves it"; return false; }
    uint8_t *scratch = static_cast<uint8_t *>(IOMalloc(5 * INNER_BLOCK));
    const inner_io io = surface_inner_io(u);
    int r = !scratch ? INNER_IO : inner_find(&io, blocks, scratch, &innerPlace);
    if (!r) r = inner_open(&io, &innerPlace, scratch, &innerStore);
    if (scratch) IOFree(scratch, 5 * INNER_BLOCK);
    const inner_region *part = innerStore.region;
    printf("Surface internal disk: %u blocks, store %d, system %u, logs %u, data %u (2: complete)\n", blocks, r, part[0].state, part[1].state, part[2].state);
    if (r || part[INNER_SYSTEM].state != INNER_COMPLETE || part[INNER_LOGS].state != INNER_COMPLETE || part[INNER_DATA].state != INNER_COMPLETE) {
        *reason = "Surface internal disk: no complete system on it";
        surface_ufs_close(u);
        return false;
    }
    if (!surface_inner_gate(u, &innerPlace, &innerStore, SURFACE_GATE_RUNNING)) {
        *reason = "Surface internal disk: writing is shut in this build";
        surface_ufs_close(u);
        return false;
    }
    ioLock = IOLockAlloc();
    if (!ioLock) { *reason = "Surface internal disk: no memory"; surface_ufs_close(u); return false; }
    disk.inner = u;
    disk.buffer = u->memory + UFS_DATA_AT;
    disk.in = disk.buffer;
    disk.most = YOGA_USB_READ_BYTES / 4096;
    disk.far = false;
    disk.sectors = blocks > UINT32_MAX / kSectorsPerBlock ? UINT32_MAX / kSectorsPerBlock * kSectorsPerBlock : blocks * kSectorsPerBlock;
    firstSector = (innerPlace.store_first + part[INNER_SYSTEM].first) * kSectorsPerBlock;
    endSector = firstSector + part[INNER_SYSTEM].used * kSectorsPerBlock;
    if ((innerPlace.store_first + innerPlace.store_blocks) * kSectorsPerBlock > disk.sectors) { *reason = "Surface internal disk: the store lies too far out"; return false; }
    innerReadsStart(u);
    readCache.data = static_cast<uint8_t *>(IOMalloc(4096 * YogaReadCache::slots));
    storageReady = true;
    printf("Surface internal disk: ready, root [%llu, %llu)\n", (unsigned long long)firstSector, (unsigned long long)endSector);
    yoga_bootlog_start();
    surfacePowerInstall();
    surfaceIdleInstall();
    yoga_cdc_start();
    return true;
}

// surface-inner=1: what surface-logs= says of a USB disk. The disk's identity is the one in the first region's header.
bool yogaUsbInnerLogs(uint64_t *first, unsigned *count, uint8_t identity[4])
{
    if (!disk.inner) return false;
    *first = (innerPlace.store_first + innerStore.region[INNER_LOGS].first) * kSectorsPerBlock;
    *count = 64;                                            // LOG_BOOTS in tools/make-surface-usb-disk.py
    IOLockLock(ioLock);
    bool ok = claimNormalBus();
    if (ok) {
        ok = !disk.read(static_cast<uint32_t>(*first), kSectorsPerBlock) && !memcmp(disk.in, "YOGALOG1", 8);
        if (ok) memcpy(identity, disk.in + 8, 4);
        releaseBus();
    }
    IOLockUnlock(ioLock);
    return ok;
}


// The system disk's reads in memory the processor caches (surface-read=0|1|2; SurfaceReadProof.h has the levels and the comparison).
// Through build 7da774c the data of every read came into the controller's arena, which is mapped without the processor's cache, and was
// copied out of there. The counters of 51 starts put that copy at about 42 us for 4 KiB whichever disk it was (a T7 on a 10 Gb/s link,
// which itself moves 4 KiB in 4.5 us, and a stick on 5 Gb/s): half to three fifths of the time the disk's lock was held, and the reason
// both disks gave the system 35 to 40 MB/s. Now a read's data comes into ordinary memory of its own. The controller writes there behind
// the processor's cache, so after every read the lines of what came are dropped (readArrived) before anything looks at them. Nothing
// writes that memory from the processor's side after it is handed over, so no line of it can be written back over what the controller
// brought. Writes are as they were, through the arena: storing into it was never slow (400 MB/s and more on the T7).
IOBufferMemoryDescriptor *readMemory;
uint8_t *readAt;
uint64_t readBus;
unsigned readLevel;
uint64_t readCopyOld, readCopyNew;                         // us for 64 KiB out of the arena and out of the new memory, measured once

// The cache lines of a piece of memory, dropped (what the controller wrote there is what is read next) or, with `kept`, written to the
// memory first. A host that only compiles this file (tests/yoga-worker.py) has no such instructions and never comes here.
void readLines(const uint8_t *data, uint32_t bytes, bool kept)
{
#if defined(__arm64__) || defined(__aarch64__)
    uint64_t type;
    asm volatile("mrs %0, ctr_el0" : "=r"(type));
    const uintptr_t line = uintptr_t(4) << ((type >> 16) & 15);
    const uintptr_t end = reinterpret_cast<uintptr_t>(data) + bytes;
    for (uintptr_t at = reinterpret_cast<uintptr_t>(data) & ~(line - 1); at < end; at += line) {
        if (kept) asm volatile("dc civac, %0" :: "r"(at) : "memory");
        else asm volatile("dc ivac, %0" :: "r"(at) : "memory");
    }
    asm volatile("dsb sy" ::: "memory");
#else
    (void)data; (void)bytes; (void)kept;
#endif
}
void readArrived(const uint8_t *data, uint32_t bytes) { readLines(data, bytes, false); }

// Which way the reads go from now on. Also after every start of the disk, which forgets it (surface_disk_rest).
void readsSet(unsigned level)
{
    readLevel = readAt ? level : 0;
    storage.controller.far = readAt;
    storage.controller.far_bus = readBus;
    storage.controller.far_size = readAt ? YOGA_USB_LONG_BYTES : 0;
    storage.in = readLevel ? readAt : storage.buffer;
    storage.in_bytes = readLevel >= 2 ? YOGA_USB_LONG_BYTES : YOGA_USB_READ_BYTES;
    storage.arrived = readLevel ? readArrived : nullptr;
    disk.in = storage.in;
    disk.most = storage.in_bytes / 4096;
}

// At the start, the disk answering and nothing of the system read yet. false: the disk is gone (it was started anew after a command of
// the comparison failed, and did not come back).
bool readsStart(uintptr_t registersAt, uint8_t *memory, uint64_t bus)
{
    // Level 2 in every entry since it ran on build 4ee52ed (the D500: eight places alike, 64 KiB out of the arena in 881 us and out of
    // the new memory in 16, the system given 60 to 73 MB/s where it had 35). surface-read=0 or 1 for less.
    const unsigned asked = surfaceSwitch("read", 2);
    readsSet(0);
    if (!asked) {
        printf("Surface disk reads: as before, through the arena (asked 0)\n");
        return true;
    }
    if (!readMemory) {
        readMemory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) |
            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) | static_cast<IOOptionBits>(kIOMemoryMapperNone), YOGA_USB_LONG_BYTES, 65536);
        IOByteCount contiguous = 0;
        const uint64_t at = readMemory && readMemory->prepare() == kIOReturnSuccess ? readMemory->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone) : 0;
        // One TRB may not cross a 64 KiB line of bus addresses, and a controller without 64-bit addresses reaches the low 4 GiB only.
        if (at && !(at % 65536) && contiguous >= YOGA_USB_LONG_BYTES && (storage.controller.ac64 || at + YOGA_USB_LONG_BYTES <= (1ull << 32))) {
            readAt = static_cast<uint8_t *>(readMemory->getBytesNoCopy());
            readBus = at;
            bzero(readAt, YOGA_USB_LONG_BYTES);
            // The zeroes to the memory itself and out of the cache: from here on the processor only reads it.
            readLines(readAt, YOGA_USB_LONG_BYTES, true);
        } else {
            printf("Surface disk reads: as before: no memory for it (at 0x%llx, %llu bytes in one piece)\n", (unsigned long long)at, (unsigned long long)contiguous);
            return true;
        }
    }
    const uint32_t bytes = kSurfaceProofBlocks * 4096;
    uint8_t *old = static_cast<uint8_t *>(IOMalloc(bytes)), *got = static_cast<uint8_t *>(IOMalloc(bytes));
    SurfaceReadProof proof = {};
    uint64_t began = xhci_now_us();
    if (old && got) {
        bzero(got, bytes);
        proof = surfaceReadProve(asked, firstSector / kSectorsPerBlock, endSector / kSectorsPerBlock, old, got, [](unsigned level, uint64_t block, uint8_t *out) {
            readsSet(level);
            if (level) {
                // What the memory held before, into the cache: a line left standing after the read would be seen in place of the disk's.
                volatile uint8_t sum = 0;
                for (uint32_t i = 0; i < YOGA_USB_LONG_BYTES; i += 64) sum = static_cast<uint8_t>(sum + readAt[i]);
            }
            for (uint32_t done = 0; done < kSurfaceProofBlocks; done += disk.most) {
                if (disk.read(static_cast<uint32_t>((block + done) * kSectorsPerBlock), disk.most * kSectorsPerBlock)) return false;
                memcpy(out + done * 4096ull, disk.in, disk.most * 4096ull);
            }
            return true;
        });
    }
    const uint64_t took = xhci_now_us() - began;
    readsSet(0);
    if (proof.failed) {
        // A command did not go through. What state that leaves the disk in is not known, so it is started as at a wake that lost it.
        int lost = -1;
        for (unsigned again = 0; lost && again < 4; ++again) {
            yoga_usb_msc_fast_ms = 0;
            lost = yoga_usb_msc_start(&storage, registersAt, memory, bus, kArenaBytes);
        }
        disk.buffer = storage.buffer;
        readsSet(0);
        printf("Surface disk reads: as before: a command of the comparison FAILED (asked %u, %u places differed); the disk started anew: %d\n",
               asked, proof.differed, lost);
        if (lost) { if (old) IOFree(old, bytes); if (got) IOFree(got, bytes); return false; }
    } else if (old && got && proof.level) {
        began = xhci_now_us();
        memcpy(old, storage.buffer, YOGA_USB_READ_BYTES);
        const uint64_t middle = xhci_now_us();
        memcpy(got, readAt, YOGA_USB_READ_BYTES);
        readCopyOld = middle - began;
        readCopyNew = xhci_now_us() - middle;
        readsSet(proof.level);
        printf("Surface disk reads: level %u of %u asked: %u places of 128 KiB read both ways and alike, %u of them telling, %u differed at a level above, %llu us; "
               "64 KiB copied out of the arena in %llu us, out of the new memory in %llu us; a command reads up to %u KiB\n", proof.level, asked,
               proof.places, proof.told, proof.differed, (unsigned long long)took, (unsigned long long)readCopyOld, (unsigned long long)readCopyNew, disk.most * 4);
    } else {
        printf("Surface disk reads: as before: asked %u, %u places DIFFERED, memory for the comparison %u\n", asked, proof.differed, old && got ? 1u : 0u);
    }
    if (old) IOFree(old, bytes);
    if (got) IOFree(got, bytes);
    return true;
}

// The same for the internal disk (2026-12-31, before the first start from it; the owner: faster first, then install). Its reads came 64 KiB
// a command into the controller's shared memory, which is mapped without the processor's cache (SurfaceUfs.cpp), the way the USB disk's
// did through build 7da774c, where the copy out of such memory took 881 us for 64 KiB. Now they come into the same kind of memory the USB
// disk's reads have (surface_ufs.c, ufs_read_far), compared first on the disk itself in the same way: level 1 into cached memory, level 2
// also 128 KiB a command (one entry of the controller's data table holds 256 KiB). A difference, a failed command or no memory: as
// before. Writes are as they were. surface-read=0|1|2 as for the USB disk.
void innerReadsSet(unsigned level)
{
    readLevel = readAt && disk.inner && disk.inner->far ? level : 0;
    disk.far = readLevel != 0;
    disk.in = readLevel ? readAt : disk.buffer;
    disk.most = (readLevel >= 2 ? YOGA_USB_LONG_BYTES : YOGA_USB_READ_BYTES) / 4096;
}
void innerReadsStart(ufs *u)
{
    const unsigned asked = surfaceSwitch("read", 2);
    innerReadsSet(0);
    if (!asked) {
        printf("Surface internal disk reads: as before, through the controller's memory (asked 0)\n");
        return;
    }
    if (!readMemory) {
        readMemory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) |
            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) | static_cast<IOOptionBits>(kIOMemoryMapperNone), YOGA_USB_LONG_BYTES, 65536);
        IOByteCount contiguous = 0;
        const uint64_t at = readMemory && readMemory->prepare() == kIOReturnSuccess ? readMemory->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone) : 0;
        if (!at || (at & 4095) || contiguous < YOGA_USB_LONG_BYTES) {
            printf("Surface internal disk reads: as before: no memory for it (at 0x%llx, %llu bytes in one piece)\n", (unsigned long long)at, (unsigned long long)contiguous);
            return;
        }
        readAt = static_cast<uint8_t *>(readMemory->getBytesNoCopy());
        readBus = at;
        bzero(readAt, YOGA_USB_LONG_BYTES);
        readLines(readAt, YOGA_USB_LONG_BYTES, true);       // the zeroes to the memory itself and out of the cache: from here on the processor only reads it
    }
    u->far = readAt;
    u->far_address = readBus;
    u->far_bytes = YOGA_USB_LONG_BYTES;
    u->arrived = [](void *, const uint8_t *data, uint32_t bytes) { readLines(data, bytes, false); };
    const uint32_t bytes = kSurfaceProofBlocks * 4096;
    uint8_t *old = static_cast<uint8_t *>(IOMalloc(bytes)), *got = static_cast<uint8_t *>(IOMalloc(bytes));
    SurfaceReadProof proof = {};
    uint64_t began = xhci_now_us();
    if (old && got) {
        bzero(got, bytes);
        proof = surfaceReadProve(asked, firstSector / kSectorsPerBlock, endSector / kSectorsPerBlock, old, got, [](unsigned level, uint64_t block, uint8_t *out) {
            innerReadsSet(level);
            if (level) {
                // What the memory held before, into the cache: a line left standing after the read would be seen in place of the disk's.
                volatile uint8_t sum = 0;
                for (uint32_t i = 0; i < YOGA_USB_LONG_BYTES; i += 64) sum = static_cast<uint8_t>(sum + readAt[i]);
            }
            for (uint32_t done = 0; done < kSurfaceProofBlocks; done += disk.most) {
                if (disk.read(static_cast<uint32_t>((block + done) * kSectorsPerBlock), disk.most * kSectorsPerBlock)) return false;
                memcpy(out + done * 4096ull, disk.in, disk.most * 4096ull);
            }
            return true;
        });
    }
    const uint64_t took = xhci_now_us() - began;
    innerReadsSet(0);
    if (old && got && proof.level && !proof.failed) {
        began = xhci_now_us();
        memcpy(old, disk.buffer, YOGA_USB_READ_BYTES);
        const uint64_t middle = xhci_now_us();
        memcpy(got, readAt, YOGA_USB_READ_BYTES);
        readCopyOld = middle - began;
        readCopyNew = xhci_now_us() - middle;
        innerReadsSet(proof.level);
        printf("Surface internal disk reads: level %u of %u asked: %u places of 128 KiB read both ways and alike, %u of them telling, %u differed at a level above, %llu us; "
               "64 KiB copied out of the controller's memory in %llu us, out of the new memory in %llu us; a command reads up to %u KiB\n", proof.level, asked,
               proof.places, proof.told, proof.differed, (unsigned long long)took, (unsigned long long)readCopyOld, (unsigned long long)readCopyNew, disk.most * 4);
    } else {
        // A command that failed is not followed by a restart, as the USB disk's is: this controller is used as the firmware left it and is
        // not set up anew here. The next read, the old way, says whether the drive still answers; if not, the start ends as it would have.
        printf("Surface internal disk reads: as before: asked %u, %u places DIFFERED, a command failed %u, memory for the comparison %u\n", asked, proof.differed, proof.failed,
               old && got ? 1u : 0u);
    }
    if (old) IOFree(old, bytes);
    if (got) IOFree(got, bytes);
}

bool yogaUsbStart(const char **reason)
{
    if (storageReady) return true;
    uint64_t sectors = 0;
    unsigned fromInner = 0;
    PE_parse_boot_argn("surface-inner", &fromInner, sizeof(fromInner));
    if (fromInner == 1) {
        // Where things lie is read from the disk itself, never taken from the boot arguments.
    } else if (!PE_parse_boot_argn("yoga-usb-root-lba", &firstSector, sizeof(firstSector)) ||
        !PE_parse_boot_argn("yoga-usb-root-sectors", &sectors, sizeof(sectors)) ||
        !firstSector || !sectors || (firstSector | sectors) % kSectorsPerBlock ||
        firstSector > UINT32_MAX || sectors > UINT32_MAX - firstSector) {
        *reason = "Yoga USB root extent missing or unaligned";
        return false;
    }
    endSector = firstSector + sectors;
    // Look at both controllers with guarded reads before any write: the one with a connected root port
    // carries the disk the firmware booted from. surface-usb-port=0|1 restricts the choice to one.
    unsigned only = kXhciCount;
    PE_parse_boot_argn("surface-usb-port", &only, sizeof(only));
    // 2027-01-01, a start with the external display plugged in (photographed twice, builds 6c6289b and 71230b7). What a root port shows
    // at the hand-off does not say where the disk is: the disk on a fast link shows nothing (its port reads 0x24002c0, the link
    // "inactive" and no device: every start from the D500 reads "connected=0" on both controllers, and the disk was found only
    // because the first controller that can be read was taken), while the display's own hub on the other controller shows a device
    // (0xe03). The first with something on a port was taken, so the hub was asked for a disk five times and the start ended. Now
    // every controller that can be read is kept, and when the ports do not agree on one, each is asked for a disk.
    IOMemoryMap *maps[kXhciCount] = {};
    unsigned connectedOn = 0;
    // Every controller is looked at and reported, also after the disk's one is found: the other port's state (powered by the
    // firmware or not, a hub or device seen on it) decides how input devices can be reached. Reads only.
    for (unsigned index = 0; index < kXhciCount; ++index) {
        if (index == 1 && !surfaceSecondUsbClocked()) continue;
        IODeviceMemory *mmio = IODeviceMemory::withRange(kXhciBases[index], kRightXhciBytes);
        IOMemoryMap *map = mmio ? mmio->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (mmio) mmio->release();
        if (!map) {
            printf("Surface USB: controller %u at 0x%llx: map failed\n", index, (unsigned long long)kXhciBases[index]);
            continue;
        }
        const uintptr_t base = map->getVirtualAddress();
        uint32_t capability = 0, structural = 0;
        uint64_t esr = 0;
        unsigned connected = 0;
        bool ok = yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(base), &capability, &esr) &&
                  yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(base + 4), &structural, &esr);
        const unsigned length = capability & 0xff, ports = structural >> 24;
        ok = ok && length >= 0x20 && length < 0x100 && ports && ports <= 16;
        uint32_t portStatus[4] = {};
        for (unsigned port = 0; ok && port < ports; ++port) {
            uint32_t status = 0;
            if (!yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(base + length + 0x400 + 0x10 * port),
                                     &status, &esr)) {
                ok = false;
            } else {
                if (port < 4) portStatus[port] = status;
                if (status & 1) ++connected;
            }
        }
        uint32_t command = 0, state = 0;
        if (ok) ok = yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(base + length), &command, &esr) &&
                     yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(base + length + 4), &state, &esr);
        printf("Surface USB: controller %u at 0x%llx: %s cap=0x%x hcs1=0x%x connected=%u esr=0x%llx\n", index,
               (unsigned long long)kXhciBases[index], ok ? "readable" : "not usable", capability, structural,
               connected, (unsigned long long)esr);
        if (ok)
            printf("Surface USB: controller %u usbcmd=0x%x usbsts=0x%x portsc=0x%x 0x%x 0x%x 0x%x\n", index, command, state,
                   portStatus[0], portStatus[1], portStatus[2], portStatus[3]);
        if (ok) usableControllers |= 1u << index;
        if (ok && connected) connectedOn |= 1u << index;
        if (fromInner != 1 && ok && (only >= kXhciCount || index == only)) maps[index] = map;
        else map->release();
    }
    if (fromInner == 1) return innerStart(reason);          // both ports are free for other things
    // The first pick, as it always was: the first controller with something on a root port, else the first that can be read.
    unsigned kept = 0;
    for (unsigned index = 0; index < kXhciCount; ++index) {
        if (!maps[index]) continue;
        ++kept;
        if (!registers && (connectedOn >> index & 1u)) {
            registers = maps[index];
            diskController = index;
        }
    }
    for (unsigned index = 0; index < kXhciCount && !registers; ++index) {
        if (!maps[index]) continue;
        registers = maps[index];
        diskController = spareController = index;
    }
    if (!registers) {
        *reason = "Surface USB: no usable xHCI controller";
        return false;
    }

    // The firmware leaves this controller's DMA domain available across EBS.
    // Keep one coherent physical arena pinned for the lifetime of the driver.
    arena = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMapInhibitCache) | static_cast<IOOptionBits>(kIOMemoryMapperNone),
        kArenaBytes, YOGA_USB_READ_BYTES);
    if (!arena || arena->prepare() != kIOReturnSuccess) {
        *reason = "Yoga right xHCI DMA allocation failed";
        return false;
    }
    IOByteCount contiguous = 0;
    const uint64_t bus = arena->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
    ioLock = IOLockAlloc();
    if (!bus || bus % YOGA_USB_READ_BYTES || contiguous < kArenaBytes || !ioLock) {
        *reason = "Yoga right xHCI DMA arena is not contiguous and aligned";
        return false;
    }
    auto *memory = static_cast<uint8_t *>(arena->getBytesNoCopy());
    arenaBus = bus;
    surface_usb3_describe(0, "at hand-off");
    if (usableControllers & 2u) surface_usb3_describe(1, "at hand-off");
    // Something shows on a port and there is more than one controller: each is started once the plain way (nothing of a PHY is
    // changed) and asked for a disk, those with something on a port first: a hub or a mouse answers within a fraction of a second that
    // it is none, a disk answers at once, and a controller with nothing takes three seconds to say so. The first with a disk is the
    // disk's controller, and the disk stays started as that asking left it (the plain start is what a start from the D500 has always
    // been). With a disk on none, the first pick stays and the tries below say what they find.
    unsigned asked = 0;
    bool answered = false;
    if (connectedOn && kept > 1) {
        unsigned found = kXhciCount;
        for (unsigned pass = 0; pass < 2 && found == kXhciCount; ++pass) {
            for (unsigned index = 0; index < kXhciCount && found == kXhciCount; ++index) {
                if (!maps[index] || ((connectedOn >> index & 1u) != 0) != (pass == 0)) continue;
                const int none = yoga_usb_msc_start(&storage, maps[index]->getVirtualAddress(), memory, bus, kArenaBytes);
                printf("Surface USB: controller %u (%s on its ports at the hand-off) asked for a disk: %s (xHCI step %u, storage step %u)\n", index,
                       (connectedOn >> index & 1u) ? "something" : "nothing", none ? "none" : "there is one: it is the system disk's", storage.controller.stats.init_step, storage.step);
                asked |= 1u << index;
                if (!none) found = index;
            }
        }
        if (found < kXhciCount) {
            registers = maps[found];
            diskController = found;
            answered = true;
        }
    }
    // SuperSpeed for the system disk (surface-usb3 bit 0). The way round the firmware had set is tried first, then the other; if
    // neither gives a link, the disk is started on USB 2 as before.
    bool fast = false;
    if ((surface_usb3_wanted() & 1u) && diskController < kXhciCount && !answered) {
        const unsigned first = surface_usb3_orientation(diskController);
        // surface-usb3plug: each way round gets half of the seconds, long enough for the cable to be taken out and put back once.
        // (Boot 43 of 2026-12-23 had one way round only and the plug was not turned over: the disk came back on USB 2 and the
        // fast port never left RxDetect, which says nothing about the other way round.)
        // Round 71: the cable of every trial until boot 45 carried USB 2 only (on the owner's Mac the same disk with it runs at
        // 480 Mb/s), so none of them said anything about these lanes. With surface-usb3plug both ways round are now tried first
        // with the cable left alone, four seconds each, and only then with the cable taken out and put back: one boot tells whether
        // a link comes by itself, only after a fresh attach, or not at all.
        const unsigned plug = surface_usb3_plug_seconds();
        for (unsigned attempt = 0; attempt < (plug ? 4u : 2u) && !fast; ++attempt) {
            const bool asked = attempt >= 2;            // the owner is asked to take the cable out and put it back
            gSurfacePlugHalf = asked ? attempt - 1 : 0;
            const unsigned reversed = first ^ (attempt & 1u);
            struct xhci quiet = {};
            quiet.base = registers->getVirtualAddress();
            quiet.op = quiet.base + (xhci_rd32(quiet.base) & 0xff);
            xhci_stop(&quiet);
            const int step = surface_usb3_start(diskController, reversed);
            printf("Surface USB3: disk port, try %u (%s), orientation %u: %s (%d)\n", attempt + 1, asked ? "cable out and in" : "cable left alone", reversed,
                   step ? "PHY not ready" : "PHY ready", step);
            if (step) continue;
            yoga_usb_msc_fast_ms = asked ? plug * 500 : plug ? 4000 : 2500;
            xhci_wait_second = asked ? surfacePlugLine : plug ? surfaceLeaveLine : nullptr;
            fast = !yoga_usb_msc_start(&storage, registers->getVirtualAddress(), memory, bus, kArenaBytes);
            if (fast) gSurfaceLinkedTry = attempt + 1;
            yoga_usb_msc_fast_ms = 0;
            xhci_wait_second = nullptr;
            if (plug) {
                // Times and what each root port showed (port 1 USB 2, port 2 SuperSpeed): connected, enabled, link state, speed.
                printf("Surface USB3: %u changes in the wait:", xhci_link_event_count);
                for (unsigned n = 0; n < xhci_link_event_count && n < XHCI_LINK_EVENTS; ++n)
                    printf(" %ums p%u=%x", xhci_link_events[n].ms, xhci_link_events[n].port, xhci_link_events[n].status & 0x3fe3);
                printf("\n");
            }
            surface_usb3_describe(diskController, fast ? "disk started" : "no link");
            if (!fast) printf("Surface USB3: disk start: xHCI step %u, storage step %u, portsc=0x%x 0x%x, link states seen %x %x\n", storage.controller.stats.init_step,
                              storage.step, xhci_portsc(&storage.controller, 1), xhci_portsc(&storage.controller, 2), xhci_link_seen[0], xhci_link_seen[1]);
        }
        if (!fast) surface_usb3_stop(diskController);
        printf("Surface USB3: the system disk runs at %s speed\n", fast ? "SuperSpeed" : "USB 2");
        if (fast) printf("Surface USB3: linked in try %u\n", gSurfaceLinkedTry);
    }
    // 2026-12-26: two starts of build 5146ab1 (menu entries 5 and 6, the first starts by a key from this disk) ended here with "xHCI init
    // step 4, storage step 2": the controller ran and no disk answered within three seconds, after a hand-off that read exactly as the
    // main entry's does. Nothing of it reached a log, because the log is on that disk. So one failure is no longer the end. Each one
    // says what the two ports show and where the controller's memory is, and the start is tried again: as it was, then with the fast
    // lanes' PHY started by this port's own code one way round and the other (what the surface-usb3 trial does), then with that PHY
    // stopped, which leaves USB 2.
    int failed = fast || answered ? 0 : yoga_usb_msc_start(&storage, registers->getVirtualAddress(), memory, bus, kArenaBytes);
    for (unsigned again = 1; failed && again <= 4; ++again) {
        static const char *const kWay[4] = {"as before", "fast lanes started", "fast lanes the other way round", "fast lanes stopped"};
        struct xhci quiet = {};
        quiet.base = registers->getVirtualAddress();
        quiet.op = quiet.base + (xhci_rd32(quiet.base) & 0xff);
        printf("Yoga USB: no disk in try %u: xHCI step %u, storage step %u, ports 0x%x 0x%x, memory at 0x%llx\n", again, storage.controller.stats.init_step,
               storage.step, xhci_portsc(&quiet, 1), xhci_portsc(&quiet, 2), (unsigned long long)bus);
        xhci_stop(&quiet);
        // The first pick did not answer and nobody else was asked yet: the other controllers are, once, before the PHY is touched.
        if (again == 1 && !asked) {
            asked = 1u << diskController;
            for (unsigned index = 0; index < kXhciCount && failed; ++index) {
                if (!maps[index] || index == diskController) continue;
                asked |= 1u << index;
                failed = yoga_usb_msc_start(&storage, maps[index]->getVirtualAddress(), memory, bus, kArenaBytes);
                printf("Surface USB: controller %u asked for a disk too: %s (xHCI step %u, storage step %u)\n", index, failed ? "none" : "there is one: it is the system disk's",
                       storage.controller.stats.init_step, storage.step);
                if (!failed) {
                    registers = maps[index];
                    diskController = index;
                }
            }
            if (!failed) break;
        }
        int phy = 0;
        if (diskController < kXhciCount) {
            if (again == 2 || again == 3) phy = surface_usb3_start(diskController, surface_usb3_orientation(diskController) ^ (again & 1u));
            if (again == 4) surface_usb3_stop(diskController);
        }
        xhci_delay_us(500 * 1000);
        failed = yoga_usb_msc_start(&storage, registers->getVirtualAddress(), memory, bus, kArenaBytes);
        printf("Yoga USB: try %u, %s (PHY %d): %s\n", again + 1, kWay[again - 1], phy, failed ? "no disk" : "the disk answers");
    }
    if (failed) {
        printf("Yoga USB: xHCI init step %u, storage step %u\n", storage.controller.stats.init_step, storage.step);
        // The log is on the disk that did not answer: what is known goes onto the screen with the reason.
        static char why[192];
        snprintf(why, sizeof(why), "Yoga right xHCI or USB mass storage initialization failed: controller %u of those with something on a port (mask %x), xHCI step %u, storage step %u%s%s",
                 diskController, connectedOn, storage.controller.stats.init_step, storage.step, asked ? "; asked for a disk: mask " : "", asked ? (asked == 3 ? "3" : asked == 2 ? "2" : "1") : "");
        *reason = why;
        return false;
    }
    // Round 71: which speed the disk has, whichever way it was started. With a cable that carries the fast lanes the plain start may
    // find the disk on the fast port by itself, on the firmware's settings (xhci_wait_port takes a SuperSpeed port that is up).
    printf("Surface USB3: the system disk's speed code is %u (3: USB 2, 4: 5 Gb/s, 5: 10 Gb/s), ports 0x%x 0x%x\n", storage.device.speed,
           xhci_portsc(&storage.controller, 1), xhci_portsc(&storage.controller, 2));
    if (endSector > storage.sectors) {
        *reason = "Yoga USB root extent exceeds the attached disk";
        return false;
    }
    disk.sectors = storage.sectors;
    disk.buffer = storage.buffer;
    if (!readsStart(registers->getVirtualAddress(), memory, bus)) {
        *reason = "Yoga USB: the disk did not come back after a failed read of the comparison";
        return false;
    }
    readCache.data = static_cast<uint8_t *>(IOMalloc(4096 * YogaReadCache::slots));
    printf("Yoga USB: port speed ID=%u cache KiB=%u burst_out=%u burst_in=%u\n", storage.device.speed,
           readCache.data ? 4u * YogaReadCache::slots : 0u, storage.burst[0], storage.burst[1]);
    storageReady = true;
    printf("Yoga USB: right xHCI ready, %u sectors, root [%llu, %llu)\n",
           storage.sectors, (unsigned long long)firstSector, (unsigned long long)endSector);
    yoga_bootlog_start();
    surfacePowerInstall();
    surfaceIdleInstall();
    yoga_cdc_start();                                       // the log over a USB cable, if asked for (package/yoga-cdc)
    return true;
}

// The port the system disk is on (0 or 1), or 2 while that is not known. SurfaceDp.cpp leaves that port's PHY alone.
// In a start from the internal disk it is on neither, which reads 3.
extern "C" unsigned surface_usb_disk_controller(void) { return !storageReady ? kXhciCount : disk.inner ? kXhciCount + 1 : diskController; }

// The controller SurfaceUsbInput.cpp may take: not the disk's, and seen powered and clocked when the disk's was chosen.
extern "C" bool surface_usb_input_controller(unsigned *index, uint64_t *physical)
{
    if (!storageReady) return false;
    for (unsigned n = 0; n < kXhciCount; ++n) {
        if (n == diskController || !(usableControllers & (1u << n))) continue;
        *index = n;
        *physical = kXhciBases[n];
        return true;
    }
    return false;
}

bool yogaUsbRootRange(uint64_t *first, uint64_t *last, const char **reason)
{
    if (!storageReady) {
        *reason = "Yoga USB root extent is unavailable";
        return false;
    }
    *first = firstSector / kSectorsPerBlock;
    *last = endSector / kSectorsPerBlock - 1;
    return true;
}

IOReturn yogaUsbRead4k(uint8_t lun, uint64_t lba, uint32_t blocks, void *buffer)
{
    const uint64_t sector = lba * kSectorsPerBlock;
    const uint64_t count = static_cast<uint64_t>(blocks) * kSectorsPerBlock;
    if (!storageReady || lun || !blocks || !buffer || lba > UINT32_MAX / kSectorsPerBlock ||
        sector < firstSector || sector >= endSector || count > endSector - sector) {
        return kIOReturnBadArgument;
    }
    const uint64_t entered = xhci_now_us();
    IOLockLock(ioLock);
    const uint64_t acquired = xhci_now_us();
    if (!claimNormalBus()) {
        IOLockUnlock(ioLock);
        return kIOReturnBusy;
    }
    auto fetch = [](uint64_t at, uint32_t n) {
        return disk.read(static_cast<uint32_t>(at * kSectorsPerBlock),
                                 n * kSectorsPerBlock) == 0;
    };
    const uint32_t done = readCache.read(lba, blocks, endSector / kSectorsPerBlock,
                                         static_cast<uint8_t *>(buffer), disk.in, fetch, disk.most);
    const IOReturn result = done == blocks ? kIOReturnSuccess : kIOReturnIOError;
    __atomic_fetch_add(&readCount, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&readBytes, done * 4096ULL, __ATOMIC_RELAXED);
    __atomic_fetch_add(&readWait, acquired - entered, __ATOMIC_RELAXED);
    __atomic_fetch_add(&readTime, xhci_now_us() - acquired, __ATOMIC_RELAXED);
    if (result) __atomic_fetch_add(&readErrors, 1, __ATOMIC_RELAXED);
    releaseBus();
    IOLockUnlock(ioLock);
    return result;
}

bool yogaUsbLogOpen(uint64_t lba, uint32_t blocks, const uint8_t *identity, unsigned known)
{
    const uint64_t sectors = static_cast<uint64_t>(blocks) * kSectorsPerBlock;
    if (!storageReady || !lba || (lba % kSectorsPerBlock) || lba >= disk.sectors ||
        sectors > disk.sectors - lba || (lba < endSector && firstSector < lba + sectors)) return false;
    if (disk.read(static_cast<uint32_t>(lba), kSectorsPerBlock)) return false;

    uint8_t header[28];
    const volatile uint8_t *dma = disk.in;
    for (unsigned i = 0; i < sizeof(header); ++i) header[i] = dma[i];
    if (memcmp(header, "YOGALOG1", 8) || memcmp(header + 8, identity, known)) return false;
    uint32_t declaredBlocks;
    memcpy(&declaredBlocks, header + 24, sizeof(declaredBlocks));
    if (declaredBlocks != blocks) return false;
    logSector = lba;
    logBlocks = blocks;
    return true;
}

bool yogaUsbLogLock(bool panic, bool queue)
{
    if (!logBlocks) return false;
    if (panic) {
        // The owner may already be stopped. Never sleep, steal its DMA
        // buffer or wait indefinitely for a transfer to complete.
        for (unsigned i = 0; i < 100; ++i) {
            if (claimBus()) return true;
            IODelay(50);
        }
        return claimBus();
    }
    // Only the dedicated snapshot thread may queue behind normal I/O.
    // The critical-exit hook has its own bounded try-lock budget.
    if (queue) IOLockLock(ioLock);
    else if (!IOLockTryLock(ioLock)) return false;
    if (claimBus()) return true;
    IOLockUnlock(ioLock);
    return false;
}

void yogaUsbLogUnlock(bool panic)
{
    releaseBus();
    if (!panic) IOLockUnlock(ioLock);
}

bool yogaUsbLogRead(uint32_t block, uint8_t *bytes, uint32_t count)
{
    if (!count || block >= logBlocks || count > logBlocks - block || count > YOGA_USB_READ_BYTES / 4096 ||
        disk.read(static_cast<uint32_t>(logSector + block * kSectorsPerBlock),
                          count * kSectorsPerBlock)) return false;
    memcpy(bytes, disk.in, count * 4096);
    return true;
}

bool yogaUsbLogWrite(uint32_t block, const uint8_t *bytes, uint32_t count)
{
    if (!block || !count || block >= logBlocks || count > logBlocks - block ||
        count > YOGA_USB_READ_BYTES / 4096) return false;
    memcpy(disk.buffer, bytes, count * 4096);
    return disk.write(static_cast<uint32_t>(logSector + block * kSectorsPerBlock),
                              count * kSectorsPerBlock) == 0;
}

bool yogaUsbLogSync()
{
    return disk.sync() == 0;
}

void yogaUsbBeforePowerOff()
{
    if (!storageReady || !IOLockTryLock(ioLock)) return;
    if (claimBus()) {
        disk.sync();
        releaseBus();
    }
    IOLockUnlock(ioLock);
}

namespace {
uint64_t journalSector;
constexpr uint32_t journalBlocks = 1048576;
}

bool yogaJournalOpen(bool &enabled)
{
    uint64_t lba = 0;
    char id[34] = {};
    enabled = false;
    const bool arg = PE_parse_boot_argn("yoga-data-lba", &lba, sizeof(lba));
    const bool key = PE_parse_boot_arg_str("yoga-data-id", id, sizeof(id));
    if (!arg && !key) return true;
    constexpr uint64_t sectors = journalBlocks * kSectorsPerBlock;
    if (!storageReady || !logBlocks || !arg || !key || !lba || lba % kSectorsPerBlock ||
        id[32] || lba > UINT32_MAX - (sectors - 1) || lba >= disk.sectors || sectors > disk.sectors - lba ||
        (lba < endSector && firstSector < lba + sectors) ||
        (lba < logSector + logBlocks * kSectorsPerBlock && logSector < lba + sectors)) return false;

    IOLockLock(ioLock);
    if (!claimNormalBus()) { IOLockUnlock(ioLock); return false; }
    bool ok = true;
    for (unsigned i = 0; i < 2 && ok; ++i) {
        const auto at = static_cast<uint32_t>(lba + i * (sectors - kSectorsPerBlock));
        if (disk.read(at, kSectorsPerBlock)) { ok = false; break; }
        uint8_t header[28];
        const volatile uint8_t *dma = disk.in;
        for (unsigned j = 0; j < sizeof(header); ++j) header[j] = dma[j];
        uint32_t count;
        memcpy(&count, header + 24, sizeof(count));
        ok = !memcmp(header, "YOGADAT1", 8) && count == journalBlocks;
        for (unsigned j = 0; j < 32 && ok; ++j) {
            unsigned nibble = (header[8 + j / 2] >> ((1 - j % 2) * 4)) & 15;
            ok = id[j] == "0123456789abcdef"[nibble];
        }
    }
    if (ok) { journalSector = lba; enabled = true; }
    releaseBus();
    IOLockUnlock(ioLock);
    return ok;
}

bool yogaJournalIO(bool write, uint32_t block, uint8_t *data, uint32_t count)
{
    if (!journalSector || !block || !count || !data || block >= journalBlocks - 1 ||
        count > journalBlocks - 1 - block || count > YOGA_USB_READ_BYTES / 4096) return false;
    IOLockLock(ioLock);
    if (!claimNormalBus()) { IOLockUnlock(ioLock); return false; }
    const auto lba = static_cast<uint32_t>(journalSector + block * kSectorsPerBlock);
    bool ok;
    if (write) {
        memcpy(disk.buffer, data, count * 4096);
        const auto start = xhci_now_us();
        const int rc = disk.write(lba, count * kSectorsPerBlock);
        const int sync = rc ? 0 : disk.sync();
        ok = !rc && !sync;
        const auto elapsed = xhci_now_us() - start;
        if (!ok || elapsed > 1000000)
            printf("Yoga journal: page=%u n=%u write=%d sync=%d us=%llu\n",
                   block, count, rc, sync, (unsigned long long)elapsed);
    } else {
        ok = !disk.read(lba, count * kSectorsPerBlock);
        if (ok) memcpy(data, disk.in, count * 4096);
    }
    releaseBus();
    IOLockUnlock(ioLock);
    return ok;
}

// Where the Data lies in a start from the internal disk; false in any other.
static bool surfaceInnerData(uint64_t *first, uint64_t *count)
{
    if (!disk.inner) return false;
    const inner_region &data = innerStore.region[INNER_DATA];
    *first = (innerPlace.store_first + data.first) * kSectorsPerBlock;
    *count = data.blocks * kSectorsPerBlock;
    return true;
}

// The Data partition of the system disk (tools/make-surface-usb-disk.py --new-data): the window of RamBlock's persistent store
// (PersistOverlay.h), which holds every page of the Data volume that differs from the seed in the loader bundle. The boot
// argument surface-data=<first sector>,<sectors> names it; without it Data stays in memory, as before.
namespace {
uint64_t dataSector, dataSectors, dataWindow;     // the partition; dataWindow: 4096-byte blocks opened for the store
bool dataFresh;                                   // the partition carries the tool's "start over" mark
volatile uint64_t dataWritten, dataWriteUs, dataSyncs, dataSyncUs, dataLongestUs, dataRetries, dataErrors;

bool dataArgument()
{
    static int state = -1;
    if (state >= 0) return state;
    if (surfaceInnerData(&dataSector, &dataSectors)) return (state = 1) != 0;
    char text[40] = {};
    unsigned off = 0;
    uint64_t value[2] = {};
    unsigned field = 0, digits = 0;
    state = 0;
    if ((PE_parse_boot_argn("surface-data-off", &off, sizeof(off)) && off) ||
        !PE_parse_boot_arg_str("surface-data", text, sizeof(text))) return false;
    for (const char *p = text; *p; ++p) {
        if (*p == ',' && !field && digits) { field = 1; digits = 0; continue; }
        if (*p < '0' || *p > '9' || ++digits > 12) return false;
        value[field] = value[field] * 10 + static_cast<uint64_t>(*p - '0');
    }
    if (field != 1 || !digits) return false;
    dataSector = value[0];
    dataSectors = value[1];
    state = 1;
    return true;
}

// One command of at most YOGA_USB_READ_BYTES through the shared buffer. A refused command (a unit attention, say) is asked for its
// reason, which clears it, and sent again; a write of the same bytes to the same place may be repeated.
bool dataCommand(bool write, uint32_t lba, uint8_t *data, uint32_t blocks)
{
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        if (attempt) {
            __atomic_fetch_add(&dataRetries, 1, __ATOMIC_RELAXED);
            disk.clear();
        }
        if (write) {
            memcpy(disk.buffer, data, blocks * 4096ULL);
            if (!disk.write(lba, blocks * kSectorsPerBlock)) return true;
        } else if (!disk.read(lba, blocks * kSectorsPerBlock)) {
            memcpy(data, disk.in, blocks * 4096ULL);
            return true;
        }
    }
    __atomic_fetch_add(&dataErrors, 1, __ATOMIC_RELAXED);
    return false;
}

void dataLongest(uint64_t us)
{
    if (us > __atomic_load_n(&dataLongestUs, __ATOMIC_RELAXED)) __atomic_store_n(&dataLongestUs, us, __ATOMIC_RELAXED);
}
}

bool yogaUsbDataConfigured()
{
    return dataArgument();
}

bool yogaUsbDataFresh()
{
    return dataFresh;
}

void yogaDataPageWritten(uint64_t index, const uint8_t *page);
// The copy onto the internal disk (SurfaceInstall.cpp) while this Data is in use: a bit for each block of the window, set under the I/O lock
// with every write, before it is sent.
uint8_t *gDataWatch;
uint64_t gDataTouched;                                      // bits that are set
void surfaceDataTouched(uint64_t block)
{
    uint8_t &byte = gDataWatch[block >> 3];
    const uint8_t bit = static_cast<uint8_t>(1u << (block & 7));
    if (!(byte & bit)) { byte |= bit; ++gDataTouched; }
}

bool yogaUsbDataIO(bool write, uint64_t block, uint8_t *data, uint64_t count)
{
    if (!dataWindow || !data || !count || block >= dataWindow || count > dataWindow - block) return false;
    while (count) {
        // A read may be as long as the disk's reads are (readsSet); a write is 64 KiB at most, as ever.
        const uint32_t most = write ? YOGA_USB_READ_BYTES / 4096 : disk.most;
        const uint32_t n = count > most ? most : static_cast<uint32_t>(count);
        // The lock is given back between commands, so a long write does not hold up the system volumes.
        IOLockLock(ioLock);
        if (!claimNormalBus()) { IOLockUnlock(ioLock); return false; }
        // The crash report excerpt (yogaDataPageWritten, below) used to see only the pages of the store kept in memory. Since Data lives on
        // this partition its pages come through here instead, and no report reached the log (boots 20 to 33). The I/O lock keeps it to one
        // caller at a time.
        if (write && gDataWatch) for (uint32_t page = 0; page < n; ++page) surfaceDataTouched(block + page);
        if (write) for (uint32_t page = 0; page < n; ++page) yogaDataPageWritten(block + page, data + page * 4096ULL);
        const uint64_t start = xhci_now_us();
        const bool ok = dataCommand(write, static_cast<uint32_t>(dataSector + block * kSectorsPerBlock), data, n);
        const uint64_t spent = xhci_now_us() - start;
        releaseBus();
        IOLockUnlock(ioLock);
        dataLongest(spent);
        if (write) {
            __atomic_fetch_add(&dataWritten, n * 4096ULL, __ATOMIC_RELAXED);
            __atomic_fetch_add(&dataWriteUs, spent, __ATOMIC_RELAXED);
        }
        if (!ok) {
            printf("Surface Data: %s of block %llu failed\n", write ? "write" : "read", (unsigned long long)block);
            return false;
        }
        block += n;
        data += n * 4096ULL;
        count -= n;
    }
    return true;
}

bool yogaUsbDataSync()
{
    if (!dataWindow) return false;
    IOLockLock(ioLock);
    if (!claimNormalBus()) { IOLockUnlock(ioLock); return false; }
    const uint64_t start = xhci_now_us();
    bool ok = false;
    for (unsigned attempt = 0; attempt < 3 && !ok; ++attempt) {
        if (attempt) {
            __atomic_fetch_add(&dataRetries, 1, __ATOMIC_RELAXED);
            disk.clear();
        }
        ok = disk.sync() == 0;
    }
    const uint64_t spent = xhci_now_us() - start;
    releaseBus();
    IOLockUnlock(ioLock);
    dataLongest(spent);
    __atomic_fetch_add(&dataSyncs, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&dataSyncUs, spent, __ATOMIC_RELAXED);
    if (!ok) {
        __atomic_fetch_add(&dataErrors, 1, __ATOMIC_RELAXED);
        printf("Surface Data: cache flush failed\n");
    }
    return ok;
}

// The window is refused unless the partition holds it, lies on the disk clear of the root windows and the log, and its first block
// is one that only this port writes there: the tool's mark, or the store's own header.
bool yogaUsbDataOpen(uint64_t blocks, const char **why)
{
    *why = "";
    if (!dataArgument()) *why = "no surface-data argument";
    else if (dataWindow) *why = "already open";
    else if (!storageReady || !logBlocks) *why = "the system disk is not ready";
    else if (!blocks || blocks > dataSectors / kSectorsPerBlock) *why = "the Data partition is too small for this seed";
    else if (!dataSector || dataSector % kSectorsPerBlock || dataSector >= disk.sectors ||
             dataSectors > disk.sectors - dataSector) *why = "the Data partition is not on this disk";
    else if ((dataSector < endSector && firstSector < dataSector + dataSectors) ||
             (dataSector < logSector + logBlocks * uint64_t(kSectorsPerBlock) && logSector < dataSector + dataSectors))
        *why = "the Data partition overlaps the system or the log";
    if (**why) return false;
    uint8_t *head = static_cast<uint8_t *>(IOMallocZero(4096));
    dataWindow = blocks;
    bool ok = head && yogaUsbDataIO(false, 0, head, 1);
    if (!ok) *why = "its first block cannot be read";
    else if (!memcmp(head, "SURFNEW1", 8)) dataFresh = true;
    else if (memcmp(head, "SHNGDATA", 8)) {
        *why = "its first block is not one of this port";
        ok = false;
    }
    if (head) IOFree(head, 4096);
    if (!ok) dataWindow = 0;
    printf("Surface Data: partition at sector %llu, %llu MiB: %s\n", (unsigned long long)dataSector,
           (unsigned long long)(dataSectors >> 11), !ok ? *why : dataFresh ? "marked new" : "in use");
    return ok;
}

// --- for the copy onto the internal disk (SurfaceInstall.cpp, SurfaceInner.h) ----------------------------------------------------------------

// Reading what the USB system disk holds, by its own places. held: the caller has the lock already (surfaceCopyHold).
static bool gCopyHeld;
bool surfaceCopySizes(SurfaceCopySizes *out)
{
    unsigned count = 0;
    uint8_t identity[4];
    bzero(out, sizeof(*out));
    if (!storageReady || disk.inner || !yogaUsbLogsArgument(&out->logs, &count, identity)) return false;
    out->root = firstSector / kSectorsPerBlock;
    out->rootBlocks = (endSector - firstSector) / kSectorsPerBlock;
    out->logs /= kSectorsPerBlock;
    out->data = dataSector / kSectorsPerBlock;
    out->dataBlocks = dataWindow;
    return true;
}
bool surfaceCopyRead(uint64_t block, uint32_t count, uint8_t *out)
{
    if (!storageReady || !count || block + count > disk.sectors / kSectorsPerBlock) return false;
    while (count) {
        const uint32_t n = count > YOGA_USB_READ_BYTES / 4096 ? YOGA_USB_READ_BYTES / 4096 : count;
        if (!gCopyHeld) {
            IOLockLock(ioLock);
            if (!claimNormalBus()) { IOLockUnlock(ioLock); return false; }
        }
        const bool ok = dataCommand(false, static_cast<uint32_t>(block * kSectorsPerBlock), out, n);
        if (!gCopyHeld) {
            releaseBus();
            IOLockUnlock(ioLock);
        }
        if (!ok) return false;
        block += n;
        out += n * 4096ULL;
        count -= n;
    }
    return true;
}
// From on = true until on = false nothing else reaches the USB disk. The same thread does both.
bool surfaceCopyHold(bool on)
{
    if (on == gCopyHeld) return false;
    if (on) {
        IOLockLock(ioLock);
        if (!claimNormalBus()) { IOLockUnlock(ioLock); return false; }
        gCopyHeld = true;
        return true;
    }
    gCopyHeld = false;
    releaseBus();
    IOLockUnlock(ioLock);
    return true;
}
// bits: a bit for each block of the Data window, all clear; null ends the watch.
bool surfaceDataWatch(uint8_t *bits)
{
    IOLockLock(ioLock);
    gDataWatch = bits;
    gDataTouched = 0;
    IOLockUnlock(ioLock);
    return true;
}
// A block to be copied again for another reason than a write.
void surfaceDataMark(uint64_t block)
{
    if (!gCopyHeld) IOLockLock(ioLock);
    if (gDataWatch && block < dataWindow) surfaceDataTouched(block);
    if (!gCopyHeld) IOLockUnlock(ioLock);
}
uint64_t surfaceDataTouchedCount() { return __atomic_load_n(&gDataTouched, __ATOMIC_RELAXED); }
// One run of blocks written since the last call, taken out of the set before the caller reads them.
bool surfaceDataTake(uint64_t *block, uint32_t *count, uint32_t most)
{
    static uint64_t from;
    bool found = false;
    if (!gCopyHeld) IOLockLock(ioLock);
    if (gDataWatch && gDataTouched) {
        const uint64_t bytes = (dataWindow + 7) / 8;
        if (from >= bytes) from = 0;
        uint64_t at = from;
        for (uint64_t n = 0; n < bytes && !gDataWatch[at]; ++n) at = at + 1 < bytes ? at + 1 : 0;
        from = at;
        uint64_t b = at * 8;
        while (b < dataWindow && !(gDataWatch[b >> 3] >> (b & 7) & 1)) ++b;
        *block = b;
        *count = 0;
        while (*count < most && b < dataWindow && gDataWatch[b >> 3] >> (b & 7) & 1) {
            gDataWatch[b >> 3] = static_cast<uint8_t>(gDataWatch[b >> 3] & ~(1u << (b & 7)));
            --gDataTouched;
            ++b;
            ++*count;
        }
        found = *count != 0;
    }
    if (!gCopyHeld) IOLockUnlock(ioLock);
    return found;
}

// The internal disk's logs, taken along on the USB system disk (surface_inner.h, inner_take_logs).
bool surfaceLogsPlace(uint64_t *first, bool *inner)
{
    unsigned count = 0;
    uint8_t identity[4];
    if (!storageReady || !yogaUsbLogsArgument(first, &count, identity) || !*first || *first % kSectorsPerBlock) return false;
    *first /= kSectorsPerBlock;
    *inner = disk.inner != nullptr;
    return true;
}
bool surfaceTakenWrite(uint64_t block, uint32_t count, const uint8_t *in)
{
    uint64_t first = 0;
    bool inner = false;
    if (!surfaceLogsPlace(&first, &inner) || inner || !count || block >= INNER_TAKEN_BLOCKS || count > INNER_TAKEN_BLOCKS - block) return false;
    block += first + INNER_TAKEN_AT / 4096;
    if (block + count > disk.sectors / kSectorsPerBlock) return false;
    while (count) {
        const uint32_t n = count > YOGA_USB_READ_BYTES / 4096 ? YOGA_USB_READ_BYTES / 4096 : count;
        IOLockLock(ioLock);
        bool ok = claimNormalBus();
        if (ok) {
            memcpy(disk.buffer, in, n * 4096ULL);
            ok = !disk.write(static_cast<uint32_t>(block * kSectorsPerBlock), n * kSectorsPerBlock);
            if (!ok) disk.clear();
            releaseBus();
        }
        IOLockUnlock(ioLock);
        if (!ok) return false;
        block += n;
        in += n * 4096ULL;
        count -= n;
    }
    return true;
}
bool surfaceTakenSync()
{
    if (!storageReady || disk.inner) return false;
    IOLockLock(ioLock);
    bool ok = claimNormalBus();
    if (ok) {
        ok = !disk.sync();
        releaseBus();
    }
    IOLockUnlock(ioLock);
    return ok;
}

// "The next start goes to Windows" (surface_inner.h, inner_once_pack), written, on the disk, and read back.
bool surfaceOnceWrite(const uint8_t *block)
{
    uint64_t lba = 0;
    unsigned regions = 0;
    uint8_t identity[4];
    if (!storageReady || !yogaUsbLogsArgument(&lba, &regions, identity) || !lba || lba % kSectorsPerBlock) return false;
    lba += INNER_ONCE_AT / YOGA_USB_SECTOR_BYTES;
    if (lba > UINT32_MAX - kSectorsPerBlock || lba + kSectorsPerBlock > disk.sectors) return false;
    IOLockLock(ioLock);
    if (!claimNormalBus()) { IOLockUnlock(ioLock); return false; }
    memcpy(disk.buffer, block, 4096);
    bool ok = !disk.write(static_cast<uint32_t>(lba), kSectorsPerBlock) && !disk.sync();
    bzero(disk.buffer, 4096);
    ok = ok && !disk.read(static_cast<uint32_t>(lba), kSectorsPerBlock) && !memcmp(disk.in, block, 4096);
    releaseBus();
    IOLockUnlock(ioLock);
    return ok;
}

extern "C" bool yoga_usb_read_zap(uint8_t *buf, uint32_t maxBytes, uint32_t *outBytes)
{
    if (outBytes) *outBytes = 0;
    if (!buf || maxBytes < 52u) return false;
    uint64_t lba = 0;
    uint32_t bytes = 0;
    const bool hasLba = PE_parse_boot_argn("yoga-zap-lba", &lba, sizeof(lba));
    const bool hasLen = PE_parse_boot_argn("yoga-zap-bytes", &bytes, sizeof(bytes));
    if (!hasLba || !hasLen || !storageReady || !lba || (lba % kSectorsPerBlock) != 0 ||
        bytes < 52u || bytes > maxBytes || bytes > 16384u) return false;
    const uint32_t sectors = ((bytes + 4095u) & ~4095u) / 512u;
    if (!sectors || sectors > YOGA_USB_READ_BYTES / 512u || lba > UINT32_MAX - (sectors - 1u) ||
        lba >= disk.sectors || sectors > disk.sectors - lba ||
        (lba < endSector && firstSector < lba + sectors) ||
        (logBlocks && lba < logSector + logBlocks * kSectorsPerBlock && logSector < lba + sectors) ||
        (journalSector && lba < journalSector + journalBlocks * kSectorsPerBlock && journalSector < lba + sectors)) {
        return false;
    }
    IOLockLock(ioLock);
    if (!claimNormalBus()) { IOLockUnlock(ioLock); return false; }
    const bool ok = (disk.read(static_cast<uint32_t>(lba), static_cast<uint16_t>(sectors)) == 0);
    if (ok) {
        memcpy(buf, disk.in, bytes);
        if (outBytes) *outBytes = bytes;
    }
    releaseBus();
    IOLockUnlock(ioLock);
    return ok;
}

bool yogaUsbFirmwareRead(uint32_t block, uint8_t *bytes, uint32_t count)
{
    constexpr uint32_t limit = 16384;                       // kSurfaceFirmwareBlocks
    uint64_t lba = 0;
    unsigned regions = 0;
    uint8_t identity[4];
    if (!yogaUsbLogsArgument(&lba, &regions, identity) || !lba || lba % kSectorsPerBlock) return false;
    lba += (1ull << 30) / YOGA_USB_SECTOR_BYTES;            // FW_OFFSET in tools/make-surface-usb-disk.py
    if (!count) return true;
    const uint64_t first = lba + block * uint64_t(kSectorsPerBlock);
    if (!storageReady || !bytes || block >= limit || count > limit - block || count > YOGA_USB_READ_BYTES / 4096 || first >= disk.sectors ||
        count * kSectorsPerBlock > disk.sectors - first || first > UINT32_MAX) return false;
    IOLockLock(ioLock);
    if (!claimNormalBus()) { IOLockUnlock(ioLock); return false; }
    const bool ok = !disk.read(static_cast<uint32_t>(first), count * kSectorsPerBlock);
    if (ok) memcpy(bytes, disk.in, count * 4096);
    releaseBus();
    IOLockUnlock(ioLock);
    return ok;
}

// What the audio processor's sensor part has written down (SurfaceAudio.cpp, switch sens), kept from one start to the next: 1 MiB of this port's
// partition 4, 1.5 GiB from its start, between the firmware image (1 GiB, 64 MiB at most) and the internal disk's loader volume (2 GiB). Written in
// a start from a USB disk only; the internal disk is not written to.
static bool sensorBlocks(bool write, uint32_t block, uint8_t *bytes, uint32_t count)
{
    constexpr uint32_t limit = 256;
    uint64_t lba = 0;
    unsigned regions = 0;
    uint8_t identity[4];
    if (disk.inner || !yogaUsbLogsArgument(&lba, &regions, identity) || !lba || lba % kSectorsPerBlock) return false;
    const uint64_t first = lba + (3ull << 29) / YOGA_USB_SECTOR_BYTES + block * uint64_t(kSectorsPerBlock);
    if (!storageReady || !bytes || !count || block >= limit || count > limit - block || count > YOGA_USB_READ_BYTES / 4096 || first >= disk.sectors ||
        count * kSectorsPerBlock > disk.sectors - first || first > UINT32_MAX) return false;
    IOLockLock(ioLock);
    if (!claimNormalBus()) { IOLockUnlock(ioLock); return false; }
    if (write) memcpy(disk.buffer, bytes, count * 4096);
    const bool ok = write ? !disk.write(static_cast<uint32_t>(first), count * kSectorsPerBlock) : !disk.read(static_cast<uint32_t>(first), count * kSectorsPerBlock);
    if (ok && !write) memcpy(bytes, disk.in, count * 4096);
    releaseBus();
    IOLockUnlock(ioLock);
    return ok;
}
bool yogaUsbSensorsRead(uint32_t block, uint8_t *bytes, uint32_t count) { return sensorBlocks(false, block, bytes, count); }
bool yogaUsbSensorsWrite(uint32_t block, const uint8_t *bytes, uint32_t count) { return sensorBlocks(true, block, const_cast<uint8_t *>(bytes), count); }

#include "YogaTelemetry.h"
#include "YogaAdreno.h"
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSData.h>

// Surface: why the render server ends. The system's own crash reporter writes a text report (.ips) to the Data volume. The first
// pages of a report for WindowServer are copied as they are written (yogaDataPageWritten: from the store kept in memory, under the block
// device's gate, or, since Data lives on the USB disk, from yogaUsbDataIO under the I/O lock) and the sampler prints the parts that say what failed: the exception, the
// termination reason, the application's own message and the frames of the thread that raised it. Identifiers in the report's
// header (incident and reporter keys) are not printed. At most three reports, of which the first is the instance that starts
// before the GPU is up (abort in WSSystemCanCompositeWithMetal, expected). Round 53: also two reports of Safari's page process, which a
// labelled trap in a system library ends on this machine (boots 17 to 29), and one of the location service, which ends once a boot: the
// frames name the function, which the kernel's own line cannot.
namespace {
struct CrashWho { const char *match, *name; unsigned most, done; };
CrashWho gCrashWho[] = {{":\"WindowServer\"", "WindowServer", 3, 0}, {":\"com.apple.WebKit.WebContent\"", "WebContent", 2, 0}, {":\"locationd\"", "locationd", 1, 0}};
unsigned gCrashFrom;
// The first page, then the page that names the thread which raised it and the one written after that. Boot 17 showed a report's later
// pages are not written next to its first, and a longer window copied unrelated pages; boot 34 (2026-12-22) had Safari's page process
// end in thread 2, whose frames lie beyond the first page.
constexpr unsigned kCrashPages = 3, kCrashPage = 4096;
uint8_t gCrashText[kCrashPages * kCrashPage + 1];
uint64_t gCrashNext;
unsigned gCrashGot, gCrashDone, gCrashAge;
bool gCrashOpen;
uint32_t gCrashReady;

const char *crashFind(const char *text, size_t size, const char *key) {
    const size_t length = strlen(key);
    for (size_t at = 0; at + length <= size; ++at)
        if (text[at] == key[0] && !memcmp(text + at, key, length)) return text + at;
    return nullptr;
}

void crashEmit(const char *label, const char *from, const char *end, size_t most) {
    if (!from) return;
    size_t left = static_cast<size_t>(end - from);
    if (left > most) left = most;
    for (unsigned part = 0; left; ++part) {
        const int n = left > 110 ? 110 : static_cast<int>(left);
        bool blank = true;
        for (int at = 0; at < n && blank; ++at) blank = from[at] == ' ';
        if (blank) break;   // the report ended inside the window
        printf("Surface crash %u %s %u: %.*s\n", gCrashDone + 1, label, part, n, from);
        from += n;
        left -= static_cast<size_t>(n);
    }
}

void yogaCrashReport() {
    if (!__atomic_load_n(&gCrashReady, __ATOMIC_ACQUIRE)) {
        // A report shorter than the window, or one whose pages were not written in order: close it two samples after it began.
        if (gCrashOpen && ++gCrashAge >= 2) __atomic_store_n(&gCrashReady, 1u, __ATOMIC_RELEASE);
        return;
    }
    const size_t size = static_cast<size_t>(gCrashGot) * kCrashPage;
    char *text = reinterpret_cast<char *>(gCrashText);
    for (size_t at = 0; at < size; ++at)
        if (text[at] < 0x20 || text[at] > 0x7e) text[at] = ' ';
    text[size] = 0;
    const char *end = text + size;
    printf("Surface crash %u: %u pages of a %s report\n", gCrashDone + 1, gCrashGot, gCrashWho[gCrashFrom].name);
    crashEmit("exception", crashFind(text, size, "\"exception\""), end, 220);
    crashEmit("termination", crashFind(text, size, "\"termination\""), end, 330);
    crashEmit("asi", crashFind(text, size, "\"asi\""), end, 550);
    crashEmit("last", crashFind(text, size, "\"lastExceptionBacktrace\""), end, 1100);
    crashEmit("faulting", crashFind(text, size, "\"faultingThread\""), end, 24);
    const char *thread = crashFind(text, size, "\"triggered\":true");
    if (!thread) thread = crashFind(text, size, "\"triggered\" : true");
    const char *frames = thread ? crashFind(thread, static_cast<size_t>(end - thread), "\"frames\"") : nullptr;
    if (!frames) frames = crashFind(text, size, "\"frames\"");
    crashEmit(thread ? "frames" : "first-frames", frames, end, 3300);
    ++gCrashDone;
    gCrashGot = 0;
    gCrashAge = 0;
    gCrashOpen = false;
    __atomic_store_n(&gCrashReady, 0u, __ATOMIC_RELEASE);
}
}  // namespace

void yogaDataPageWritten(uint64_t index, const uint8_t *page) {
    if (!page || gCrashDone >= 6u || __atomic_load_n(&gCrashReady, __ATOMIC_ACQUIRE)) return;
    if (gCrashOpen && gCrashGot < kCrashPages) {
        const char *more = reinterpret_cast<const char *>(page);
        const bool wanted = gCrashGot == 1 ? crashFind(more, kCrashPage, "\"triggered\"") != nullptr : index == gCrashNext;
        if (wanted) {
            memcpy(gCrashText + gCrashGot * kCrashPage, page, kCrashPage);
            gCrashNext = index + 1;
            if (++gCrashGot == kCrashPages) __atomic_store_n(&gCrashReady, 1u, __ATOMIC_RELEASE);
        }
        return;
    }
    if (gCrashOpen || page[0] != '{' || page[1] != '"') return;
    const char *text = reinterpret_cast<const char *>(page);
    if (!crashFind(text, 1024, "\"bug_type\"")) return;
    unsigned who = 0;
    while (who < sizeof(gCrashWho) / sizeof(gCrashWho[0]) && (gCrashWho[who].done >= gCrashWho[who].most || !crashFind(text, 1024, gCrashWho[who].match))) ++who;
    if (who == sizeof(gCrashWho) / sizeof(gCrashWho[0])) return;
    ++gCrashWho[who].done;
    gCrashFrom = who;
    memcpy(gCrashText, page, kCrashPage);
    gCrashGot = 1;
    gCrashAge = 0;
    gCrashNext = index + 1;
    gCrashOpen = true;
}

static void yogaProbeGraphics()
{
    auto *node = IORegistryEntry::fromPath("/chosen/yoga-gpu", gIODTPlane);
    if (!node) {
        printf("Yoga GPU: ADT resources absent\n");
        return;
    }
    const char *invalid = YogaAdreno::probe([&](const char *key, uint32_t &value) {
        auto *property = OSDynamicCast(OSData, node->getProperty(key));
        if (!property || property->getLength() != sizeof(value)) return false;
        memcpy(&value, property->getBytesNoCopy(), sizeof(value));
        return true;
    });
    node->release();
    if (invalid) printf("Yoga GPU: incompatible resource %s\n", invalid);
    else printf("Yoga GPU: X1-85 43050c01 ADT matched, GMU/SMMU not started\n");
}

static int yogaServiceCount(const char *name)
{
    OSDictionary *matching = IOService::serviceMatching(name);
    OSIterator *it = matching ? IOService::getMatchingServices(matching) : nullptr;
    if (matching) matching->release();
    if (!it) return -1;
    unsigned count = 0;
    while (it->getNextObject()) ++count;
    it->release();
    return count;
}

extern "C" {
extern volatile uint64_t ml_cpu_up_processors;
extern volatile uint32_t armcpu_core_timer[12], armcpu_core_sgi[12], armcpu_cpu_init_completed;
extern volatile uint64_t native_data_io_reads, native_data_io_writes, native_ram_block_failures;
extern volatile uint64_t native_ram_block_resident_bytes, native_data_persist_present, native_data_flushes;
extern volatile uint32_t native_data_persist_state;
}

namespace {
YogaDemand policy[3];
YogaCoreSample samples[3][4];
bool collecting;
IOMemoryMap *sensors[3];
IOMemoryMap *channel;

IOMemoryMap *mapStatus(IOPhysicalAddress base)
{
    auto *descriptor = IODeviceMemory::withRange(base, 4096);
    if (!descriptor) return nullptr;
    auto *mapping = descriptor->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly);
    descriptor->release();
    return mapping;
}

uint32_t readStatus(IOMemoryMap *mapping, unsigned offset)
{
    return *reinterpret_cast<const volatile uint32_t *>(mapping->getVirtualAddress() + offset);
}
}

// rtclock_intr runs on the sampled CPU with IRQs masked. Never enable counters
// here. Absent AMU or frozen firmware counters produce no MHz sample.
extern "C" void yoga_clock_sample(void)
{
    if (!__atomic_load_n(&collecting, __ATOMIC_RELAXED)) return;
    uint64_t id, features;
    asm volatile("mrs %0, mpidr_el1" : "=r"(id));
    unsigned cluster = (id >> 16) & 255, core = (id >> 8) & 255;
    if (cluster >= 3 || core >= 4) return;
    auto &sample = samples[cluster][core];
    const uint64_t now = xhci_now_us();
    if (now - sample.previous < 50000) return;
    asm volatile("mrs %0, id_aa64pfr0_el1" : "=r"(features));
    if (((features >> 44) & 15) == 0) {
        sample.previous = now;
        return;
    }
    uint64_t cycles, reference;
    asm volatile("mrs %0, S3_3_C13_C4_0\n\tmrs %1, S3_3_C13_C4_1"
                 : "=r"(cycles), "=r"(reference));
    sample.update(now, cycles, reference);
}

void yogaSampleReport()
{
    // Set once the driver bring-up has taken the GPU: the read-only probe written for a GPU at rest is skipped after that.
    static bool surfaceLiveStarted;
    static uint64_t reports;
    const uint64_t current = reports + 1;
    yogaSampleProgress(current, 1);
    if (current >= 30) {
        const uint64_t writer = yogaWriterProgress();
        printf("Yoga live: report=%llu writer=%llu stage=%u\n",
               (unsigned long long)current, (unsigned long long)(writer >> 8), (unsigned)(writer & 255));
    }
    if (!reports) {
        yogaProbeGraphics();
        // The sampler runs for the lifetime of the transport. Keep
        // its four read-only maps across the switch to slow sampling.
        // X1E80100 TM0..2, CPU top/bottom channels 1..8 and CPUSS 9..10.
        // Snapintosh run173 LEVEL_GET is a raw level, not a frequency.
        // Surface: the X1E TSENS pages (0x0c271000..) and the CPU level page (0x17430000) are not this SoC's,
        // and the activity monitor counters read by yoga_clock_sample are not known to be readable at EL1
        // on this firmware. The sampler takes no hardware readings here: no status maps, collecting stays off.
        (void)mapStatus;
    }
    // Start live Adreno X1-85 bring-up at report=2 (~10s, after IOSurfaceRoot
    // and NativeLegacyDisplay attach, before WindowServer launches at ~24s).
    if (current == 2 && !yogaCriticalPending()) {
        yogaSampleProgress(current, 21);
        yoga_gpu_cx_probe();
    }
    // Surface: one read-only look at the Adreno X2 power state (surface-gpu-probe=1), about half a minute in,
    // when storage and the log writer are settled. It sleeps between register blocks; the sampler waits.
    if (current == 8 && !surfaceLiveStarted) surface_gpu_probe();
    // Surface: bounded GMU cold boot (surface-gpu-gmu=1), after the probe has printed the state it starts from.
    if (current == 12) surface_gpu_gmu_boot();
    // Surface: the driver bring-up that keeps the GPU (surface-gpu-live=1). It and the bounded test above
    // are alternatives: each returns at once unless its own boot argument is set.
    // surface-gpu-live-at=N picks the report (about 5 s apart) at which the bring-up starts. Boots 14 to 20 started it at
    // report 12, a minute in: WindowServer's first instance aborted without an accelerator and the first picture came at 96 s.
    // The default is now report 2, about 10 s in, before WindowServer asks for an accelerator (24 s in boot 20).
    static unsigned liveAt;
    if (!liveAt && (!PE_parse_boot_argn("surface-gpu-live-at", &liveAt, sizeof(liveAt)) || liveAt < 2 || liveAt > 60)) liveAt = 2;
    if (current == liveAt) surfaceLiveStarted = surface_gpu_live_bringup();
    if (current >= 20 && current % 10 == 0) surface_gpu_live_report();
    if (current >= 20 && current % 4 == 0) surface_gpu_rows_report();
    surface_vm_report();
    surface_sleep_report();
    surface_busy_report(static_cast<unsigned>(current));
    if (current < 20 || current % 4 == 0) { surface_usb_input_report(); surface_input_report(); surface_perf_report(); }
    yogaCrashReport();
    yogaSampleProgress(current, 2);
    if ((reports >= 30 || reports % 10 == 0) && yoga_display_report)
        yoga_display_report();
    yogaSampleProgress(current, 3);
    if (reports == 5 || reports == 10 || reports == 20 ||
        (reports >= 30 && (reports == 31 || reports % 5 == 0)))
        yoga_gpu_power_report();
    yogaSampleProgress(current, 4);
    if (reports % 10 == 0 || reports == 45) {
        printf("Yoga services: IOWatchdog=%d IOMobileFramebuffer=%d\n",
               yogaServiceCount("IOWatchdog"), yogaServiceCount("IOMobileFramebuffer"));
        printf("Yoga services: AppleKeyStore=%d IOSurfaceRoot=%d IOFramebuffer=%d IOAccelerator=%d IOAES=%d IOEth=%d\n",
               yogaServiceCount("AppleKeyStore"), yogaServiceCount("IOSurfaceRoot"),
               yogaServiceCount("IOFramebuffer"), yogaServiceCount("IOAccelerator"),
               yogaServiceCount("IOAESAccelerator"), yogaServiceCount("IOEthernetInterface"));
        printf("Yoga panel: manager=%d display=%d watchdog=%d\n",
               yogaServiceCount("AppleDisplayManager"), yogaServiceCount("IODisplay"),
               yogaServiceCount("IOWatchdog"));
        printf("Yoga providers: Adreno=%d IOGPU=%d AppleVirtIOEntropy=%d (-1=no iterator)\n",
               yogaServiceCount("YogaAdrenoPlatform"), yogaServiceCount("IOGPU"),
               yogaServiceCount("AppleVirtIOEntropy"));
    }
    const uint64_t now = xhci_now_us();
    for (unsigned c = 0; c < 3; ++c) {
        yogaSampleProgress(current, 10 + 2 * c);
        int peak = -9999;
        unsigned valid = 0, active = 0, fastest = 0, busiest = 0;
        if (sensors[c]) {
            for (unsigned s = 1; s <= 10; ++s) {
                int dc;
                if (!yogaTemperature(readStatus(sensors[c], 0xa0 + 4 * s), dc)) continue;
                ++valid;
                if (dc > peak) peak = dc;
            }
        }
        uint64_t busy = 0;
        for (auto &sample : samples[c]) {
            busy += sample.takeHighLoad();
            unsigned duty = 0;
            const unsigned mhz = sample.recent(now, &duty);
            if (duty > busiest) busiest = duty;
            if (mhz) ++active;
            if (mhz > fastest) fastest = mhz;
        }
        const unsigned n = busy >> 32;
        const unsigned level = channel ? readStatus(channel, 0x118 + c * 8) : UINT32_MAX;
        yogaSampleProgress(current, 11 + 2 * c);
        printf("Yoga CPU%u: level=%u max_active_MHz=%u samples=%u peak_dC=%d sensors=%u duty_pct=%u demand=%d busy_avg_MHz=%u busy_n=%u\n",
               c, level,
               fastest, active, peak, valid, busiest, policy[c].update(busiest, active, valid, peak),
               n ? static_cast<unsigned>(busy) / n : 0, n);
    }
#define YOGA_COUNT(x) static_cast<unsigned long long>(__atomic_load_n(&(x), __ATOMIC_RELAXED))
    yogaSampleProgress(current, 20);
    unsigned timer = 0, ipi = 0;
    for (unsigned i = 0; i < 12; ++i) {
        if (armcpu_core_timer[i]) timer |= 1u << i;
        if (armcpu_core_sgi[i]) ipi |= 1u << i;
    }
    printf("Yoga SMP: up=0x%llx timer=0x%x ipi=0x%x sched=%u\n",
           YOGA_COUNT(ml_cpu_up_processors), timer, ipi, armcpu_cpu_init_completed);
    printf("Yoga IO: root_reads=%llu bytes=%llu read_us=%llu wait_us=%llu errors=%llu data_reads=%llu writes=%llu failures=%llu\n",
           YOGA_COUNT(readCount), YOGA_COUNT(readBytes), YOGA_COUNT(readTime), YOGA_COUNT(readWait),
           YOGA_COUNT(readErrors), YOGA_COUNT(native_data_io_reads), YOGA_COUNT(native_data_io_writes),
           YOGA_COUNT(native_ram_block_failures));
    // state: 0 in memory, 2 resumed from the disk, 3 started over, 4 refused, 5 failed, 7 kept (made for another seed, not used)
    printf("Surface Data: state=%u memory_MiB=%llu on_disk_MiB=%llu written_MiB=%llu write_us=%llu flushes=%llu syncs=%llu sync_us=%llu "
           "longest_us=%llu retries=%llu errors=%llu\n", native_data_persist_state, YOGA_COUNT(native_ram_block_resident_bytes) >> 20,
           YOGA_COUNT(native_data_persist_present) >> 8, YOGA_COUNT(dataWritten) >> 20, YOGA_COUNT(dataWriteUs),
           YOGA_COUNT(native_data_flushes), YOGA_COUNT(dataSyncs), YOGA_COUNT(dataSyncUs), YOGA_COUNT(dataLongestUs),
           YOGA_COUNT(dataRetries), YOGA_COUNT(dataErrors));
    printf("Yoga BOT: reads=%llu blocks=%llu ahead=%llu hits=%llu single=%llu full=%llu long=%llu level=%u\n",
           YOGA_COUNT(readCache.commands), YOGA_COUNT(readCache.fetched),
           YOGA_COUNT(readCache.speculative), YOGA_COUNT(readCache.hits),
           YOGA_COUNT(readCache.singles), YOGA_COUNT(readCache.full), YOGA_COUNT(readCache.longs), readLevel);
    printf("Yoga READ10: cbw_us=%llu payload_us=%llu csw_us=%llu\n",
           YOGA_COUNT(storage.read_commands), YOGA_COUNT(storage.read_payload), YOGA_COUNT(storage.read_status));
#undef YOGA_COUNT
    ++reports;
    if (reports == 46 || reports % 10 == 0)
        printf("Yoga sampler: report=%llu complete\n", (unsigned long long)reports);
    yogaSampleProgress(current, 0);
}

// For the sleep's record (SurfaceSleep.cpp, switch nap): the system disk's speed code and its controller's two ports as they are now
// (bits 5 to 8 of a port's word are the link's state: 0 in use, 3 suspended). Read only; 0 when the system is on the internal disk.
// The USB system disk for the length of a sleep (kern.surface_sleep_save=3 and up, SurfaceSave.cpp): its cache written out, its link to rest; and
// back: the link, a word with the disk, and if either fails the start of the controller as at boot, four times at most. On the last core with
// interrupts masked, every program stopped. 0 done; -1 not this disk, -2 not a fast link, -3 in use, others the step that failed: it stays up.
extern "C" int surface_disk_rest(int rest);
extern "C" int surface_disk_rest(int rest)
{
    DiskNap &n = diskNap;
    const uint64_t began = xhci_now_us();
    if (rest) {
        n.wake = 0;
        n.starts = 0;
        if (!storageReady || disk.inner || n.lost) return n.why = -1;
        if (storage.device.speed < 4) return n.why = -2;
        if (!claimBus()) return n.why = -3;                 // held until the wake
        n.why = yoga_usb_msc_rest(&storage);
        n.stopUs = static_cast<unsigned>(xhci_now_us() - began);
        n.down = !n.why;
        if (!n.why) return 0;
    } else if (!n.down) return 0;
    n.wake = yoga_usb_msc_wake(&storage);
    for (n.starts = 0; n.wake && n.starts < 4;) {
        ++n.starts;
        yoga_usb_msc_fast_ms = 0;
        const uint32_t sectors = disk.sectors;
        n.wake = yoga_usb_msc_start(&storage, registers->getVirtualAddress(), static_cast<uint8_t *>(arena->getBytesNoCopy()), arenaBus, kArenaBytes);
        if (!n.wake && storage.sectors != sectors) n.wake = -20;
        disk.buffer = storage.buffer;
        readsSet(readLevel);
    }
    n.lost = n.wake != 0;
    n.down = false;
    n.startUs = static_cast<unsigned>(xhci_now_us() - began);
    releaseBus();
    return rest ? n.why : n.wake;
}
extern "C" void surface_disk_rest_report(void);
extern "C" void surface_disk_rest_report(void)
{
    const DiskNap &n = diskNap;
    IOLog("Surface save: system disk: %s (%d), to rest in %u us, back in %u us (%d), starts of its controller %u, ports %x %x\n",
          n.lost ? "DID NOT COME BACK" : n.why ? "left on" : "rested and is back", n.why, n.stopUs, n.startUs, n.wake, n.starts,
          storageReady && !disk.inner ? xhci_portsc(&storage.controller, 1) : 0, storageReady && !disk.inner ? xhci_portsc(&storage.controller, 2) : 0);
}

extern "C" unsigned surface_usb_disk_ports(uint32_t out[3]);
extern "C" unsigned surface_usb_disk_ports(uint32_t out[3])
{
    if (!storage.step || !storage.controller.stats.init_step) return 0;
    out[0] = storage.device.speed;
    out[1] = xhci_portsc(&storage.controller, 1);
    out[2] = xhci_portsc(&storage.controller, 2);
    return 1;
}
