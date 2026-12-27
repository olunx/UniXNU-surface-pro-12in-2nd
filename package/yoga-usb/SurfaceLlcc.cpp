// SPDX-License-Identifier: GPL-2.0-only
// The chip's system cache, looked at for the GPU (surface_llcc.c has the reading and the words, whose licence this follows): the
// mapping and the log. The look writes nothing (surface_llcc_report, at the end of the look perf:4, SurfacePerf.cpp). Since 2026-12-27
// surface_llcc_gpu_start gives the GPU's two slices their share and asks for them, with the switch gc and before the GPU starts
// (YogaAdrenoRuntime.cpp); that one writes, through the region Linux names for writes.
//
// The region is the one this machine's ACPI tables give the cache controller (device LLC, QCOM0F83: one memory resource, 1 MiB at
// 0x20600000). Linux's description of the 18-core chip has the same address as the region reads come from; the twelve instances'
// own regions and the region writes go to are in Linux's description alone, and are not mapped here.
#include "surface_llcc.h"
#include "SurfaceLlccTables.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>

extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t value, uint64_t *fault_esr);
extern "C" void surface_llcc_report(void);
extern "C" unsigned surface_llcc_gpu_start(void);

namespace {
constexpr uint64_t kAcpiRegion = 0x20600000ull;
constexpr uint32_t kAcpiBytes = 0x00100000u;
static_assert(SURFACE_LLCC_READ_REGION == kAcpiRegion, "Linux's read region is no longer the region this machine's ACPI tables name");
static_assert(SURFACE_LLCC_ATTR3(31u) + 4u <= kAcpiBytes && SURFACE_LLCC_ACT_STATUS(31u) + 4u <= kAcpiBytes && SURFACE_LLCC_HW_INFO + 16u <= kAcpiBytes &&
              SURFACE_LLCC_WRS_CACHEABLE + 4u <= kAcpiBytes, "a register lies outside the region");

int readOne(void *context, uint32_t offset, uint32_t *value)
{
    uint64_t esr = 0;
    if (offset + 4u > kAcpiBytes) return 1;
    return yoga_safe_mmio_rd32(static_cast<const volatile uint32_t *>(context) + offset / 4u, value, &esr) ? 0 : 1;
}
}

void surface_llcc_report(void)
{
    IODeviceMemory *memory = IODeviceMemory::withRange(kAcpiRegion, kAcpiBytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (!map) {
        IOLog("Surface cache: the controller's region could not be mapped\n");
        return;
    }
    surface_llcc_seen seen;
    surface_llcc_look(readOne, reinterpret_cast<void *>(map->getVirtualAddress()), &seen);
    char row[384];
    for (unsigned index = 0;;) {
        row[0] = 0;
        const unsigned next = surface_llcc_row(&seen, index, row, sizeof(row));
        IOLog("Surface cache: %s\n", row);
        if (!next) break;
        index = next;
    }
    map->release();
}

// The GPU's slices in use: the number of its data slice plus one, for the GPU's bus interface to be told (SurfaceGpuGmu.h); 0 when
// anything did not go as Linux's sequence expects, and then the GPU runs without the system cache as it always has.
namespace {
struct Regions { volatile uint32_t *all, *any; };
int readAll(void *context, uint32_t offset, uint32_t *value)
{
    uint64_t esr = 0;
    return offset + 4u <= kAcpiBytes && yoga_safe_mmio_rd32(static_cast<Regions *>(context)->all + offset / 4u, value, &esr) ? 0 : 1;
}
int readAny(void *context, uint32_t offset, uint32_t *value)
{
    uint64_t esr = 0;
    return offset + 4u <= kAcpiBytes && yoga_safe_mmio_rd32(static_cast<Regions *>(context)->any + offset / 4u, value, &esr) ? 0 : 1;
}
int writeAny(void *context, uint32_t offset, uint32_t value)
{
    uint64_t esr = 0;
    return offset + 4u <= kAcpiBytes && yoga_safe_mmio_wr32(static_cast<Regions *>(context)->any + offset / 4u, value, &esr) ? 0 : 1;
}
void waitUs(void *, unsigned microseconds) { IODelay(microseconds); }
}

unsigned surface_llcc_gpu_start(void)
{
    static unsigned result = ~0u;
    if (result != ~0u) return result;
    result = 0;
    IODeviceMemory *allMemory = IODeviceMemory::withRange(kAcpiRegion, kAcpiBytes);
    IODeviceMemory *anyMemory = IODeviceMemory::withRange(SURFACE_LLCC_WRITE_REGION, kAcpiBytes);
    IOMemoryMap *all = allMemory ? allMemory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    IOMemoryMap *any = anyMemory ? anyMemory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (allMemory) allMemory->release();
    if (anyMemory) anyMemory->release();
    if (all && any) {
        Regions regions = { reinterpret_cast<volatile uint32_t *>(all->getVirtualAddress()), reinterpret_cast<volatile uint32_t *>(any->getVirtualAddress()) };
        const surface_llcc_io io = { readAll, readAny, writeAny, waitUs, &regions };
        surface_llcc_done done;
        const int step = surface_llcc_start(&io, &done);
        static const char *const why[6] = { "both of the GPU's slices are in use", "the controller is not the one Linux's table describes",
            "a read or write was not answered", "a word read back is not what was written", "the request was not done in time", "the slice stayed out of use" };
        IOLog("Surface cache: %s (step %d): slice %u, register %x, wanted %x, got %x; banks %u, writes %u, waits %u, slices in use %u\n",
              why[step >= 0 && step < 6 ? step : 2], step, done.slice, done.at, done.wanted, done.got, done.banks, done.writes, done.polls, done.asked);
        if (step == 0) result = surface_llcc_gpu[0].slice + 1u;
    } else {
        IOLog("Surface cache: the controller's regions could not be mapped\n");
    }
    if (all) all->release();
    if (any) any->release();
    return result;
}
