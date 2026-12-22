// SPDX-License-Identifier: BSD-2-Clause-Patent
// surface-wifi=1: the first step of the wireless card (FastConnect 7800, PCI 17cb:1107): its PCIe link is started once, 40 s after the
// kernel, and its identity read (surface_pcie.c). No firmware is loaded, no interrupt or DMA set up. The two pins (117 radio
// enable, 146 reset) are those of the device tree this machine ran Linux with, the same as on the seven boards of the platform in mainline;
// surface-wifi=2 drives them only where the firmware already made them outputs. The card's 1.8 V supply (L15B, a shared one) is not
// asked for: the firmware is taken to have left it on. The modem's port (6) and the internal storage are not touched.
#include "surface_pcie.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);

namespace {
constexpr struct { uint64_t base; uint32_t bytes; } kBlocks[PCIE_BLOCKS] = {
    {0x00100000, 0x1f0000}, {0x01fd5000, 0x1000}, {0x0f100000, 0x94000}, {0x01bf6000, 0x2000}, {0x01bf0000, 0x3000}, {0x78000000, 0x1000},
    {0x78001000, 0x4000}, {0x78005000, 0x1000}};
volatile uint32_t *gAt[PCIE_BLOCKS];

int read(void *, unsigned block, uint32_t offset, uint32_t *value)
{
    uint64_t esr = 0;
    if (block >= PCIE_BLOCKS || offset + 4 > kBlocks[block].bytes) return 1;
    if (yoga_safe_mmio_rd32(gAt[block] + offset / 4, value, &esr)) return 0;
    IOLog("Surface Wi-Fi: block %u offset %x faulted, esr=%llx\n", block, offset, esr);
    return 1;
}
void write(void *, unsigned block, uint32_t offset, uint32_t value)
{
    if (block >= PCIE_BLOCKS || offset + 4 > kBlocks[block].bytes) return;
    gAt[block][offset / 4] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
void nap(void *, uint32_t us) { if (us >= 5000) IOSleep(us / 1000); else IODelay(us); }
void say(void *, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    IOLog("Surface Wi-Fi: %s: %x %x %x %x\n", what, a, b, c, d);
    IOSleep(2200);                                          // on the disk before the next step
}

void body(void *argument, wait_result_t)
{
    IOSleep(40000);
    bool mapped = true;
    for (unsigned n = 0; n < PCIE_BLOCKS && mapped; ++n) {
        IODeviceMemory *memory = IODeviceMemory::withRange(kBlocks[n].base, kBlocks[n].bytes);
        IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;     // kept: the port stays up
        if (memory) memory->release();
        mapped = map != nullptr;
        if (map) gAt[n] = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    }
    if (mapped) {
        pcie_port port = {};
        pcie_card card;
        port.rd = read;
        port.wr = write;
        port.wait_us = nap;
        port.say = say;
        port.drive_pins = reinterpret_cast<uintptr_t>(argument) == 1;
        const int result = pcie_card_find(&port, &card);
        IOLog("Surface Wi-Fi: %s (%d): id=%x class=%x subsystem=%x link=%x bar=%x/%x pcie=%x msi=%x control=%x\n", pcie_step(result), result, card.id, card.class_revision,
              card.subsystem, card.link, card.bar0, card.bar1, card.pcie_cap, card.msi_cap, card.msi_control);
    } else IOLog("Surface Wi-Fi: registers cannot be mapped\n");
    thread_terminate(current_thread());
}
}  // namespace

extern "C" void surface_wifi_probe(void)
{
    unsigned wanted = 0;
    if (!PE_parse_boot_argn("surface-wifi", &wanted, sizeof(wanted)) || (wanted != 1 && wanted != 2)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, reinterpret_cast<void *>(uintptr_t(wanted)), &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
