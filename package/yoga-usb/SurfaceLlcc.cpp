// SPDX-License-Identifier: GPL-2.0-only
// The chip's system cache, looked at for the GPU (surface_llcc.c has the reading and the words, whose licence this follows): the
// mapping and the log. Nothing is written. Called at the end of the look entry (surface-on perf:4, SurfacePerf.cpp), after its last
// reading, so that a machine that does not like the reads has given everything else first.
//
// The region is the one this machine's ACPI tables give the cache controller (device LLC, QCOM0F83: one memory resource, 1 MiB at
// 0x20600000). Linux's description of the 18-core chip has the same address as the region reads come from; the twelve instances'
// own regions and the region writes go to are in Linux's description alone, and are not mapped here.
#include "surface_llcc.h"
#include "SurfaceLlccTables.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>

extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern "C" void surface_llcc_report(void);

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
