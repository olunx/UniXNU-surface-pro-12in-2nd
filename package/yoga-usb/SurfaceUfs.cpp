// SPDX-License-Identifier: BSD-2-Clause-Patent
// surface-ufs=1: a read-only look at the internal storage, once, 50 s after the kernel: its size, whether its partition table can be read, and how fast
// it reads. Windows and its files are not changed: surface_ufs.c sends no command that writes, and no macOS disk appears. Only what this port needs to
// know is logged: no names, no serial numbers, no contents. If the firmware left the controller off, that is all there is to say; nothing is switched on.
//
// sudo sysctl kern.surface_inner=1 (branch optim): the same look, at once, and after it the question surface_inner.c answers: is there a
// partition of this port's own types on the internal disk, and what does its first block say. It reads only.
//
// surface_ufs_open and surface_ufs_close: the controller for whoever needs it, one at a time: this look, the copy onto the internal disk
// (SurfaceInstall.cpp) and the start from it (YogaUsbTransport.cpp), which keeps it.
#include "SurfaceSwitch.h"
#include "SurfaceInner.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#pragma clang diagnostic ignored "-Wformat-security"
// The words of the log lines stay out of the kernel's constant text, which is short of room (SurfaceAudio.cpp tells why).
#define IOLog(words, ...) do { if (0) (IOLog)(words, ##__VA_ARGS__); static char surface_words_[] __attribute__((section("__DATA,__data"))) = words; (IOLog)(surface_words_, ##__VA_ARGS__); } while (0)

extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t value, uint64_t *fault_esr);

namespace {
volatile uint32_t *map(uint64_t physical, uint32_t bytes, IOOptionBits how)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
    IOMemoryMap *mapped = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache | how) : nullptr;   // kept
    if (memory) memory->release();
    return mapped ? reinterpret_cast<volatile uint32_t *>(mapped->getVirtualAddress()) : nullptr;
}
uint32_t look(volatile uint32_t *at, uint32_t offset)
{
    uint32_t v = 0;
    uint64_t esr = 0;
    return at && yoga_safe_mmio_rd32(at + offset / 4, &v, &esr) ? v : 0xffffffffu;
}
volatile uint32_t *gHost;
volatile uint32_t gBusy;

// Where this port may write, as the disk's own table says. Reads only.
void places(ufs *u, uint32_t blocks)
{
    const inner_io mine = surface_inner_io(u);
    uint8_t *scratch = static_cast<uint8_t *>(IOMallocData(5 * INNER_BLOCK));
    if (!scratch) return;
    inner_place place = {};
    const int found = inner_find(&mine, blocks, scratch, &place);
    static const char *const why[] = {"found", "the disk did not answer", "no partition table", "the partition table does not check out", "its two copies differ",
                                      "no partition of this port's: there is nowhere to write", "a type of this port's is there twice", "a partition of this port's reaches into another"};
    IOLog("Surface storage: places: %d, %s\n", found, -found < 8 && found <= 0 ? why[-found] : "?");
    if (!found) {
        IOLog("Surface storage: places: %u partitions in use; store %llu blocks (%llu GB) from block %llu; loader %llu blocks from block %llu\n", place.partitions,
              place.store_blocks, place.store_blocks * INNER_BLOCK / 1000000000, place.store_first, place.loader_blocks, place.loader_first);
        inner_store store = {};
        const int opened = inner_open(&mine, &place, scratch, &store);
        if (opened) IOLog("Surface storage: store: %d, %s\n", opened, opened == INNER_NO_STORE ? "not made yet" : "not read");
        else
            IOLog("Surface storage: store: system %llu of %llu blocks, state %u; logs %llu of %llu, state %u; data %llu of %llu, state %u (2: complete)\n",
                  store.region[0].used, store.region[0].blocks, store.region[0].state, store.region[1].used, store.region[1].blocks, store.region[1].state,
                  store.region[2].used, store.region[2].blocks, store.region[2].state);
    }
    IOLog("Surface storage: write commands sent %u, turned away %u (both are 0: this look only reads)\n", u->written, u->refused);
    IOFreeData(scratch, 5 * INNER_BLOCK);
}

ufs *gDisk;                                                 // kept: the controller knows its memory's address
bool gOpen;
int gWhy;
constexpr uint32_t kMemory = UFS_DATA_AT + 0x40000;

int open(uint32_t *blocks)
{
    // As the probe (SurfaceProbe.cpp): power domain on, the bus clocks running; a block without a clock is not touched.
    static volatile uint32_t *gcc;
    if (!gcc) gcc = map(0x00100000, 0x1f0000, kIOMapReadOnly);
    const uint32_t domain = look(gcc, 0x77008), ahb = look(gcc, 0xba504), axi = look(gcc, 0x7701c), unipro = look(gcc, 0x77070);
    IOLog("Surface storage: power=%x ahb=%x axi=%x unipro=%x\n", domain, ahb, axi, unipro);
    if (domain == 0xffffffffu || !(domain >> 31) || ahb >> 31 || axi >> 31 || unipro >> 31) return UFS_NOT_RUNNING;
    if (!gHost) gHost = map(0x01d84000, 0x1000, 0);
    if (!gHost) return UFS_NO_ROOM;
    if (!gDisk) {
        IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) |
            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) | static_cast<IOOptionBits>(kIOMapWriteCombineCache) | static_cast<IOOptionBits>(kIOMemoryMapperNone), kMemory, 4096);
        ufs *u = static_cast<ufs *>(IOMallocZero(sizeof(ufs)));
        if (!memory || !u || memory->prepare() != kIOReturnSuccess) return UFS_NO_ROOM;
        IOByteCount run = 0;
        u->address = memory->getPhysicalSegment(0, &run, kIOMemoryMapperNone);
        if (!u->address || run < kMemory) return UFS_NO_ROOM;
        u->memory = static_cast<uint8_t *>(memory->getBytesNoCopy());
        u->bytes = kMemory;
        u->rd = [](void *, uint32_t at, uint32_t *value) { uint64_t esr = 0; return yoga_safe_mmio_rd32(gHost + at / 4, value, &esr) ? 0 : 1; };
        u->wr = [](void *, uint32_t at, uint32_t value) {
            uint64_t esr = 0;
            const bool ok = yoga_safe_mmio_wr32(gHost + at / 4, value, &esr);
            __asm__ volatile("dsb sy" ::: "memory");
            return ok ? 0 : 1;
        };
        u->wait_us = [](void *, uint32_t us) { if (us >= 1000) IOSleep(us / 1000); else IODelay(us); };
        u->publish = [](void *) { __asm__ volatile("dsb sy" ::: "memory"); };
        gDisk = u;
    }
    ufs *u = gDisk;
    int r = ufs_take(u);
    IOLog("Surface storage: controller: %d cap=%x version=%x status=%x ocs=%x answer=%x\n", r, u->capabilities, u->version, u->status, u->last_ocs, u->last_response);
    uint32_t size = 0;
    if (!r) {
        r = ufs_capacity(u, 0, blocks, &size);
        IOLog("Surface storage: unit 0: %d, %u blocks of %u, %llu GB (ocs=%x answer=%x)\n", r, *blocks, size, uint64_t(*blocks) * size / 1000000000, u->last_ocs, u->last_response);
        if (r) ufs_leave(u);
    }
    return r;
}

// 2026-12-31: the reads a start from this disk will use (YogaUsbTransport.cpp innerReadsStart; surface_ufs.c ufs_read_far), tried here, where
// nothing depends on them: the data into memory the processor caches, 128 KiB a command, its cache lines dropped after each. Eight places of
// the first 64 MiB are read the old way and the new way and compared, and the same 64 MiB are read both ways with the copy out that the
// system makes of every read, for the speed. Reads only; what was read is not logged, and the memory is given back.
void lines(const uint8_t *data, uint32_t bytes, bool kept)
{
    uint64_t type;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(type));
    const uintptr_t line = uintptr_t(4) << ((type >> 16) & 15), end = reinterpret_cast<uintptr_t>(data) + bytes;
    for (uintptr_t at = reinterpret_cast<uintptr_t>(data) & ~(line - 1); at < end; at += line) {
        if (kept) __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
        else __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
uint64_t microseconds()
{
    uint64_t now = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &now);
    return now / 1000;
}
void cached(ufs *u)
{
    constexpr uint32_t kFar = 131072, kPlaces = 8;
    IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) | static_cast<IOOptionBits>(kIOMemoryMapperNone), kFar, 65536);
    IOByteCount run = 0;
    const uint64_t at = memory && memory->prepare() == kIOReturnSuccess ? memory->getPhysicalSegment(0, &run, kIOMemoryMapperNone) : 0;
    uint8_t *old = static_cast<uint8_t *>(IOMalloc(kFar)), *out = static_cast<uint8_t *>(IOMalloc(kFar));
    if (!at || (at & 4095) || run < kFar || !old || !out) {
        IOLog("Surface storage: reads into cached memory: not tried, no memory for it (at %llx, %llu bytes in one piece)\n", at, uint64_t(run));
    } else {
        uint8_t *far = static_cast<uint8_t *>(memory->getBytesNoCopy());
        bzero(far, kFar);
        lines(far, kFar, true);                             // the zeroes to the memory itself and out of the cache: from here on the processor only reads it
        u->far = far;
        u->far_address = at;
        u->far_bytes = kFar;
        u->arrived = [](void *, const uint8_t *data, uint32_t bytes) { lines(data, bytes, false); };
        unsigned differed = 0, telling = 0, compared = 0;
        int r = 0;
        bzero(out, kFar);
        for (unsigned n = 0; n < kPlaces && !r; ++n) {
            const uint32_t block = 3 + n * 2000;            // within the first 64 MiB, which the look has read already
            if ((r = ufs_read(u, 0, block, 32, 4096))) break;
            memcpy(old, u->memory + UFS_DATA_AT, kFar);
            const bool news = memcmp(old, out, kFar) != 0;  // `out` holds the place before, which is what the cached memory holds as well
            volatile uint8_t sum = 0;                       // what the memory held before, into the cache: a line left standing would be seen
            for (uint32_t i = 0; i < kFar; i += 64) sum = static_cast<uint8_t>(sum + far[i]);
            if ((r = ufs_read_far(u, 0, block, 32, 4096))) break;
            memcpy(out, far, kFar);
            ++compared;
            if (memcmp(old, out, kFar)) ++differed;
            else if (n && news) ++telling;
        }
        uint64_t began = microseconds();
        uint32_t done = 0;
        for (; done < 1024 && !r; ++done) {
            r = ufs_read(u, 0, done * 16, 16, 4096);
            memcpy(out, u->memory + UFS_DATA_AT, 65536);
        }
        const uint64_t before = microseconds() - began + 1, kibOld = uint64_t(done) * 64;
        began = microseconds();
        for (done = 0; done < 512 && !r; ++done) {
            r = ufs_read_far(u, 0, done * 32, 32, 4096);
            memcpy(out, far, kFar);
        }
        const uint64_t after = microseconds() - began + 1, kibNew = uint64_t(done) * 128;
        // Two lines: as one, build 2dcf9b2's log on the machine ended it after "the new way in", and the new way's time was not there.
        IOLog("Surface storage: reads into cached memory: %u places of 128 KiB read both ways, %u differed, %u of them telling\n", compared, differed, telling);
        IOLog("Surface storage: with the copy out, as the system reads: the way until now %llu KiB in %llu us, %llu MB/s; the new way %llu KiB in %llu us, %llu MB/s: %d\n",
              kibOld, before, kibOld * 1024 / before, kibNew, after, kibNew * 1024 / after, r);
        u->far = nullptr;
        u->far_address = 0;
        u->far_bytes = 0;
        u->arrived = nullptr;
    }
    if (old) IOFree(old, kFar);
    if (out) IOFree(out, kFar);
    if (memory) {
        if (at) memory->complete();
        memory->release();
    }
}

int storage(bool where)
{
    uint32_t blocks = 0;
    const uint32_t size = 4096;                             // ufs_capacity accepts no other
    ufs *u = surface_ufs_open(&blocks);
    if (!u) return gWhy;
    int r = 0;
    if (!r) {
        r = ufs_read(u, 0, 1, 1, size);
        const uint8_t *table = u->memory + UFS_DATA_AT;
        const bool gpt = !r && !memcmp(table, "EFI PART", 8);
        uint32_t used = 0;
        if (gpt && !ufs_read(u, 0, 2, 4, size))
            for (uint32_t n = 0; n < 128; ++n) {
                uint32_t type = 0;
                for (unsigned i = 0; i < 16; ++i) type |= table[n * 128 + i];
                used += type != 0;
            }
        IOLog("Surface storage: partition table: %d, %s, %u partitions\n", r, gpt ? "read" : "not found", used);
    }
    if (!r) {
        uint64_t begin = 0, end = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &begin);
        uint32_t done = 0;
        for (; done < 256 && !r; ++done) r = ufs_read(u, 0, done * 64, 64, size);
        absolutetime_to_nanoseconds(mach_absolute_time(), &end);
        const uint64_t us = (end - begin) / 1000 + 1;
        IOLog("Surface storage: read %u KiB in %llu us, %llu MB/s: %d\n", done * 256, us, uint64_t(done) * 262144 / us, r);
    }
    if (!r && where) cached(u);
    if (!r && where) places(u, blocks);
    surface_ufs_close(u);
    return r;
}

void body(void *where, wait_result_t)
{
    if (!where) IOSleep(50000);
    const int result = storage(where != nullptr);
    IOLog("Surface storage: %s (%d)\n", !result ? "the internal storage can be read" : result == UFS_NOT_RUNNING ? "left off by the firmware, not touched" : "stopped", result);
    __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
    thread_terminate(current_thread());
}
}  // namespace

ufs *surface_ufs_open(uint32_t *blocks)
{
    if (__atomic_exchange_n(&gOpen, true, __ATOMIC_ACQ_REL)) { gWhy = UFS_BUSY; return nullptr; }
    gWhy = open(blocks);
    if (!gWhy) return gDisk;
    __atomic_store_n(&gOpen, false, __ATOMIC_RELEASE);
    return nullptr;
}

void surface_ufs_close(ufs *u)
{
    bzero(u->memory, kMemory);
    ufs_leave(u);
    __atomic_store_n(&gOpen, false, __ATOMIC_RELEASE);
}

extern "C" void surface_ufs_probe(void)
{
    if (surfaceSwitch("ufs") != 1) return;
    uint32_t idle = 0;
    if (!__atomic_compare_exchange_n(&gBusy, &idle, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
}

// kern.surface_inner=1 (surface_optim_ctl.c). 0: started; 1: a look is running already, or no thread.
extern "C" int surface_inner_look(void)
{
    if (__atomic_load_n(&gOpen, __ATOMIC_ACQUIRE)) return 1;
    uint32_t idle = 0;
    if (!__atomic_compare_exchange_n(&gBusy, &idle, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 1;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, reinterpret_cast<void *>(uintptr_t(1)), &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
        return 0;
    }
    __atomic_store_n(&gBusy, 0u, __ATOMIC_RELEASE);
    return 1;
}
