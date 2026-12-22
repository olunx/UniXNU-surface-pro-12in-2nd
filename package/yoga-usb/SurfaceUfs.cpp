// SPDX-License-Identifier: BSD-2-Clause-Patent
// surface-ufs=1: a read-only look at the internal storage, once, 50 s after the kernel: its size, whether its partition table can be read, and how fast
// it reads. Windows and its files are not changed: surface_ufs.c sends no command that writes, and no macOS disk appears. Only what this port needs to
// know is logged: no names, no serial numbers, no contents. If the firmware left the controller off, that is all there is to say; nothing is switched on.
#include "SurfaceSwitch.h"
#include "surface_ufs.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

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

int storage()
{
    // As the probe (SurfaceProbe.cpp): power domain on, the bus clocks running; a block without a clock is not touched.
    volatile uint32_t *gcc = map(0x00100000, 0x1f0000, kIOMapReadOnly);
    const uint32_t domain = look(gcc, 0x77008), ahb = look(gcc, 0xba504), axi = look(gcc, 0x7701c), unipro = look(gcc, 0x77070);
    IOLog("Surface storage: power=%x ahb=%x axi=%x unipro=%x\n", domain, ahb, axi, unipro);
    if (domain == 0xffffffffu || !(domain >> 31) || ahb >> 31 || axi >> 31 || unipro >> 31) return UFS_NOT_RUNNING;
    IOSleep(2200);                                          // on the disk before the next step
    gHost = map(0x01d84000, 0x1000, 0);
    constexpr uint32_t bytes = UFS_DATA_AT + 0x40000;
    IOBufferMemoryDescriptor *memory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) | static_cast<IOOptionBits>(kIOMapWriteCombineCache) | static_cast<IOOptionBits>(kIOMemoryMapperNone), bytes, 4096);
    ufs *u = static_cast<ufs *>(IOMallocZero(sizeof(ufs)));
    if (!gHost || !memory || !u || memory->prepare() != kIOReturnSuccess) return UFS_NO_ROOM;       // the memory stays: the controller knows its address
    IOByteCount run = 0;
    u->address = memory->getPhysicalSegment(0, &run, kIOMemoryMapperNone);
    if (!u->address || run < bytes) return UFS_NO_ROOM;
    u->memory = static_cast<uint8_t *>(memory->getBytesNoCopy());
    u->bytes = bytes;
    u->rd = [](void *, uint32_t at, uint32_t *value) { uint64_t esr = 0; return yoga_safe_mmio_rd32(gHost + at / 4, value, &esr) ? 0 : 1; };
    u->wr = [](void *, uint32_t at, uint32_t value) {
        uint64_t esr = 0;
        const bool ok = yoga_safe_mmio_wr32(gHost + at / 4, value, &esr);
        __asm__ volatile("dsb sy" ::: "memory");
        return ok ? 0 : 1;
    };
    u->wait_us = [](void *, uint32_t us) { if (us >= 1000) IOSleep(us / 1000); else IODelay(us); };
    u->publish = [](void *) { __asm__ volatile("dsb sy" ::: "memory"); };
    int r = ufs_take(u);
    IOLog("Surface storage: controller: %d cap=%x version=%x status=%x ocs=%x answer=%x\n", r, u->capabilities, u->version, u->status, u->last_ocs, u->last_response);
    IOSleep(2200);
    uint32_t blocks = 0, size = 0;
    if (!r) {
        r = ufs_capacity(u, 0, &blocks, &size);
        IOLog("Surface storage: unit 0: %d, %u blocks of %u, %llu GB (ocs=%x answer=%x)\n", r, blocks, size, uint64_t(blocks) * size / 1000000000, u->last_ocs, u->last_response);
    }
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
    bzero(u->memory, bytes);
    ufs_leave(u);
    return r;
}

void body(void *, wait_result_t)
{
    IOSleep(50000);
    const int result = storage();
    IOLog("Surface storage: %s (%d)\n", !result ? "the internal storage can be read" : result == UFS_NOT_RUNNING ? "left off by the firmware, not touched" : "stopped", result);
    thread_terminate(current_thread());
}
}  // namespace

extern "C" void surface_ufs_probe(void)
{
    if (surfaceSwitch("ufs") != 1) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
