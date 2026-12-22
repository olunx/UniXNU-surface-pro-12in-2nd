// SPDX-License-Identifier: BSD-2-Clause-Patent
// surface-wifi: the wireless card (FastConnect 7800, PCI 17cb:1107), once, 40 s after the kernel, each step in the log before the next.
//   1  its PCIe link is started and its identity read (surface_pcie.c)
//   2  the same, but the two pins are driven only where the firmware already made them outputs
//   3  then its firmware, from the system disk (SurfaceFirmware.h), is started in it (surface_wcn.c): the card reads and writes memory for the first time.
//      No network interface.
//   4  the whole driver instead (SurfaceWifiStack.cpp), 12 s after the kernel, so that en0 has its radio before the system asks for it.
// Pins 117 (radio enable) and 146 (reset) are those of the device tree this machine ran Linux with, the same as on the seven boards of the
// platform in mainline. The card's 1.8 V supply (L15B, a shared one) is not asked for: the firmware is taken to have left it on. The modem's
// port and the internal storage are not touched.
#include "SurfaceFirmware.h"
#include "SurfaceSwitch.h"
#include "SurfaceWifiStack.h"
#include "surface_pcie.h"
#include "surface_wcn.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern "C" void surface_pcie_take(void);
extern "C" void surface_pcie_give(void);
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t value, uint64_t *fault_esr);

namespace {
constexpr struct { uint64_t base; uint32_t bytes; } kBlocks[PCIE_BLOCKS] = {
    {0x00100000, 0x1f0000}, {0x01fd5000, 0x1000}, {0x0f100000, 0x94000}, {0x01bf6000, 0x2000}, {0x01bf0000, 0x3000}, {0x78000000, 0x1000},
    {0x78001000, 0x4000}, {0x78005000, 0x1000}, {0x15480000, 0x1000}};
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
    uint64_t esr = 0;
    if (!yoga_safe_mmio_wr32(gAt[block] + offset / 4, value, &esr)) IOLog("Surface Wi-Fi: writing block %u offset %x faulted, esr=%llx\n", block, offset, esr);
    __asm__ volatile("dsb sy" ::: "memory");
}
void nap(void *, uint32_t us) { if (us >= 5000) IOSleep(us / 1000); else IODelay(us); }
void say(void *, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    IOLog("Surface Wi-Fi: %s: %x %x %x %x\n", what, a, b, c, d);
    IOSleep(2200);                                          // on the disk before the next step
}

volatile uint32_t *gCard;
wcn *gChip;
IOBufferMemoryDescriptor *gMemory;                          // kept for as long as the system runs: the firmware goes on using it

int startFirmware(pcie_port &port, const pcie_card &card)
{
    uint8_t *image = nullptr;
    size_t size = 0;
    const int found = surface_firmware_get("amss.bin", &image, &size);
    IOLog("Surface Wi-Fi: amss.bin: %d, %lu bytes\n", found, size);
    if (found) return found;
    // Ordinary cached memory: the ports are coherent (_CCA in the firmware's tables, dma-coherent in Linux), and the SMMU, once off, passes everything on
    // as cacheable (GBPA 0x10201f). With an uncached mapping none of the chip's events was seen, although its firmware ran.
    constexpr uint32_t kAlign = 0x10000;
    const uint32_t bytes = (wcn_memory_needed(static_cast<uint32_t>(size)) + kAlign - 1) & ~(kAlign - 1);
    gMemory = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMemoryMapperNone), bytes + kAlign, kAlign);
    if (!gMemory || gMemory->prepare() != kIOReturnSuccess) return -20;
    IOByteCount run = 0;
    const uint64_t start = gMemory->getPhysicalSegment(0, &run, kIOMemoryMapperNone), physical = (start + kAlign - 1) & ~uint64_t(kAlign - 1);
    if (!start || run < bytes + (physical - start)) return -21;
    pcie_window window;
    surface_pcie_take();
    const int opened = pcie_card_open(&port, &card, physical, bytes, &window);
    surface_pcie_give();
    IOLog("Surface Wi-Fi: opened: %s (%d): registers=%llx+%x memory=%llx for %llx+%x smmu=%x gbpa=%x\n", opened ? pcie_step(opened) : "yes", opened, window.registers, window.bytes,
          window.memory, physical, bytes, window.smmu, window.gbpa);
    if (opened) return -30 - opened;
    IOSleep(2200);
    IODeviceMemory *memory = IODeviceMemory::withRange(window.registers, window.bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    gChip = static_cast<wcn *>(IOMallocZero(sizeof(wcn)));
    if (!map || !gChip) return -22;
    gCard = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    if (window.msi_cap) {                                   // four interrupts, as writes to a page of the shared memory that nobody waits on yet
        const uint64_t page = window.memory + wcn_interrupt_page(static_cast<uint32_t>(size));
        uint32_t head = 0;
        if (read(nullptr, PCIE_CONFIG, window.msi_cap, &head)) return -23;
        const bool wide = head >> 23 & 1u;
        write(nullptr, PCIE_CONFIG, window.msi_cap + 4u, static_cast<uint32_t>(page));
        if (wide) write(nullptr, PCIE_CONFIG, window.msi_cap + 8u, static_cast<uint32_t>(page >> 32));
        write(nullptr, PCIE_CONFIG, window.msi_cap + (wide ? 12u : 8u), 0);
        write(nullptr, PCIE_CONFIG, window.msi_cap, (head & ~0x700000u) | 0x200000u | 0x10000u);
    }
    gChip->rd = [](void *, uint32_t at, uint32_t *value) {
        uint64_t esr = 0;
        return yoga_safe_mmio_rd32(gCard + at / 4, value, &esr) ? 0 : 1;
    };
    gChip->wr = [](void *, uint32_t at, uint32_t value) {
        uint64_t esr = 0;
        (void)yoga_safe_mmio_wr32(gCard + at / 4, value, &esr);
        __asm__ volatile("dsb sy" ::: "memory");
    };
    gChip->wait_ms = [](void *, uint32_t ms) { IOSleep(ms); };
    gChip->say = say;
    gChip->publish = [](void *) { __asm__ volatile("dsb sy" ::: "memory"); };
    gChip->memory = static_cast<uint8_t *>(gMemory->getBytesNoCopy()) + (physical - start);
    gChip->address = window.memory;
    gChip->bytes = bytes;
    gChip->window = window.bytes;
    const int started = wcn_start(gChip, image, static_cast<uint32_t>(size));
    IOFreeData(image, (size + 4095) & ~size_t(4095));
    IOLog("Surface Wi-Fi: firmware %s (%d): stage=%u events=%u faults=%u\n", started ? "did not start" : "runs", started, gChip->boot.ee, gChip->events, gChip->faults);
    if (started) write(nullptr, PCIE_CONFIG, 4, 2);         // whatever it does now, not in this machine's memory
    return started;
}

// surface-wifi=4: the whole driver (SurfaceWifiStack.cpp) instead of the firmware alone. It starts the firmware itself. Its memory is one block, taken when the
// system starts, while there is one of that size: the rings, the frames and what the firmware asks for.
constexpr uint32_t kStackBytes = 64u << 20, kStackAlign = 0x10000;
IOBufferMemoryDescriptor *gStack;
void takeStackMemory()
{
    gStack = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMemoryMapperNone), kStackBytes + kStackAlign, kStackAlign);
    if (gStack && gStack->prepare() != kIOReturnSuccess) OSSafeReleaseNULL(gStack);
    IOLog("Surface Wi-Fi: %u MiB for the driver: %s\n", kStackBytes >> 20, gStack ? "taken" : "not to be had");
}
int startStack(pcie_port &port, const pcie_card &card)
{
    if (!gStack) return -20;
    IOByteCount run = 0;
    const uint64_t start = gStack->getPhysicalSegment(0, &run, kIOMemoryMapperNone), physical = (start + kStackAlign - 1) & ~uint64_t(kStackAlign - 1);
    if (!start || run < kStackBytes + (physical - start)) return -21;
    pcie_window window;
    surface_pcie_take();
    const int opened = pcie_card_open(&port, &card, physical, kStackBytes, &window);
    surface_pcie_give();
    IOLog("Surface Wi-Fi: opened: %s (%d): registers=%llx+%x memory=%llx for %llx+%x smmu=%x gbpa=%x\n", opened ? pcie_step(opened) : "yes", opened, window.registers, window.bytes,
          window.memory, physical, kStackBytes, window.smmu, window.gbpa);
    if (opened) return -30 - opened;
    IODeviceMemory *memory = IODeviceMemory::withRange(window.registers, window.bytes);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (!map || !window.pcie_cap || !window.msi_cap) return -22;
    surface_wifi_board board = {};
    board.registers = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    board.config = gAt[PCIE_CONFIG];
    board.length = window.bytes;
    board.memory = static_cast<uint8_t *>(gStack->getBytesNoCopy()) + (physical - start);
    board.address = window.memory;
    board.bytes = kStackBytes;
    board.pcie = window.pcie_cap;
    board.msi = window.msi_cap;
    const int ended = surface_wifi_stack(&board);           // comes back only when it cannot start
    write(nullptr, PCIE_CONFIG, 4, 2);
    return ended;
}

void body(void *argument, wait_result_t)
{
    if (reinterpret_cast<uintptr_t>(argument) == 4) takeStackMemory();
    IOSleep(reinterpret_cast<uintptr_t>(argument) == 4 ? 12000 : 40000);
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
        port.layout = &pcie_port_wireless;
        port.smallest = 0x200000;
        port.rd = read;
        port.wr = write;
        port.wait_us = nap;
        port.say = say;
        port.drive_pins = reinterpret_cast<uintptr_t>(argument) != 2;
        surface_pcie_take();
        const int result = pcie_card_find(&port, &card);
        surface_pcie_give();
        IOLog("Surface Wi-Fi: %s (%d): id=%x class=%x subsystem=%x link=%x bar=%x/%x pcie=%x msi=%x control=%x\n", pcie_step(result), result, card.id, card.class_revision,
              card.subsystem, card.link, card.bar0, card.bar1, card.pcie_cap, card.msi_cap, card.msi_control);
        if (!result && reinterpret_cast<uintptr_t>(argument) == 3) {
            IOSleep(2200);
            const int firmware = card.id == 0x110717cb ? startFirmware(port, card) : -1;
            IOLog("Surface Wi-Fi: firmware step: %d\n", firmware);
        }
        if (!result && reinterpret_cast<uintptr_t>(argument) == 4) {
            const int stack = card.id == 0x110717cb ? startStack(port, card) : -1;
            IOLog("Surface Wi-Fi: driver: %d\n", stack);
        }
    } else IOLog("Surface Wi-Fi: registers cannot be mapped\n");
    thread_terminate(current_thread());
}
}  // namespace

// The two ports share clock votes, a power register and the SMMU: one at a time.
static volatile int gPortsBusy;
extern "C" void surface_pcie_take(void) { while (__atomic_exchange_n(&gPortsBusy, 1, __ATOMIC_ACQUIRE)) IOSleep(5); }
extern "C" void surface_pcie_give(void) { __atomic_store_n(&gPortsBusy, 0, __ATOMIC_RELEASE); }

extern "C" void surface_wifi_probe(void)
{
    const unsigned wanted = surfaceSwitch("wifi");
    if (wanted < 1 || wanted > 4) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, reinterpret_cast<void *>(uintptr_t(wanted)), &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
