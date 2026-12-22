// SPDX-License-Identifier: MIT
// The kernel's log over a USB cable while the machine runs (surface-ulog=1), so that it can be read on another computer without moving the
// system disk, and up to the last line before a hang. The USB-C port that does not carry the system disk stops being a host and becomes a
// serial device (CDC ACM, USB 2 speed, vendor 1209 product 316d); the other computer sees a serial port and tools/capture-surface-log.py
// writes what comes out of it to a file. Output only. Mice, keyboards and docks cannot be used on that port meanwhile
// (SurfaceUsbInput.cpp stands back). The whole log is sent again from its start whenever the cable is plugged in.
//
// The device side of the controller is qcom-dwc3.c, as inherited from the Yoga Slim 7x port (Snapintosh-X1E's q1n1), only its name strings changed. What is
// the Surface's own is here: which controller, where its registers are (Linux glymur.dtsi: usb_0 0x0a600000, usb_1 0x0a800000, Qualcomm's
// wrapper 0xf8800 above), memory the controller can reach, and no start while something is plugged into the port as a device.
// The cable has to make the other computer the host: a USB-A plug at its end (through an adapter or a hub if it has only USB-C sockets).
// With USB-C at both ends the two decide between themselves who is host, and the Surface's side of that is not driven by this kernel.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "SurfaceSwitch.h"

extern "C" {
#include "qcom-dwc3.h"
size_t yoga_bootlog_read(uint64_t *cursor, uint8_t *out, size_t capacity);
uintptr_t yoga_cdc_map_mmio(uintptr_t base, size_t size);
bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
bool surface_usb_input_controller(unsigned *index, uint64_t *physical);     // YogaUsbTransport.cpp: the controller without the disk
void yoga_cdc_start(void);
bool yoga_cdc_active(void);
bool yoga_cdc_panic(void);
}

namespace {
constexpr uintptr_t kWrapper = 0xf8000, kScratch = 0x800;                   // QSCRATCH: 0xf8800 above the core
constexpr uintptr_t kGlobalControl = 0xc110;
constexpr uintptr_t kCoreId = 0xc120;
constexpr uint32_t kRoleMask = 3u << 12;
constexpr uint32_t kHost = 1u << 12, kPeripheral = 2u << 12;
constexpr unsigned kPageBytes = 4096;
constexpr unsigned kBulkIn = 5;     // qcom-dwc3.c: the endpoint the log goes out on (0x82). Its pipe[].ep_in is never filled in, so the inherited
                                    // wait for the last bytes looked at the control endpoint and always ran its full three seconds.

IOBufferMemoryDescriptor *arena;
qdwc3 gadget;
qdwc3_saved saved;
uintptr_t core, scratch;
uint32_t hs, ss;
uint64_t cursor, resets, disconnects;
bool active, polling;
unsigned port;

uint32_t readCore(uintptr_t offset) { return qdwc3_rd(core + offset); }
void writeCore(uintptr_t offset, uint32_t value) { qdwc3_wr(core + offset, value); }

uint64_t ticks()
{
    uint64_t value;
    asm volatile("mrs %0, cntvct_el0" : "=r"(value));
    return value;
}

// guarded: a controller whose power or clock went away stops this, not the system. Not while the system is going down: nothing may wait then.
void poll(bool guarded)
{
    uint32_t control = 0;
    uint64_t fault = 0;
    if (!guarded) control = readCore(kGlobalControl);
    else if (!yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(core + kGlobalControl), &control, &fault)) control = 0;
    if ((control & kRoleMask) != kPeripheral) {
        __atomic_store_n(&active, false, __ATOMIC_RELEASE);
        return;
    }
    qdwc3_poll(&gadget);
    if (gadget.stats.command_failures || gadget.stats.dma_mismatch || gadget.stats.overflow) {
        __atomic_store_n(&active, false, __ATOMIC_RELEASE);
        return;
    }
    if (resets != gadget.stats.resets || disconnects != gadget.stats.disconnects) {
        cursor = 0;
        auto &tx = gadget.pipe[0].device2host;              // what was waiting to go out belongs to the old connection
        tx.tail = tx.head;
        resets = gadget.stats.resets;
        disconnects = gadget.stats.disconnects;
    }
    // Output only: what the other computer sends is dropped.
    auto &rx = gadget.pipe[0].host2device;
    rx.tail = rx.head;
    if (!qdwc3_ready(&gadget, 0) || qdwc3_link_down(&gadget)) return;
    uint8_t chunk[2048];
    uint64_t next = cursor;
    const size_t count = yoga_bootlog_read(&next, chunk, sizeof(chunk));
    if (count) cursor = next - count + qdwc3_write(&gadget, 0, chunk, count);
}

// One line whenever the other end's state changes, so that the log on the disk says how far a cable got: plugged in, numbered, set up, port opened.
void tell()
{
    static uint32_t last = ~0u;
    static unsigned lines;
    const qdwc3_stats &s = gadget.stats;
    const uint32_t now = (s.connects ? 1u : 0) | (s.address ? 2u : 0) | (s.configured ? 4u : 0) | (qdwc3_ready(&gadget, 0) ? 8u : 0) |
                         (qdwc3_link_down(&gadget) ? 16u : 0);
    if (now == last || lines >= 40) return;
    last = now;
    ++lines;
    IOLog("Surface USB log: %s%s%s%s%s; resets %llu, bytes sent %llu\n", now & 16 ? "no cable or no host" : "host there", now & 1 ? ", connected" : "",
          now & 2 ? ", numbered" : "", now & 4 ? ", set up" : "", now & 8 ? ", port opened" : "", static_cast<unsigned long long>(s.resets), static_cast<unsigned long long>(s.tx_bytes));
}

void worker(void *, wait_result_t)
{
    unsigned turn = 0;
    while (__atomic_load_n(&active, __ATOMIC_ACQUIRE)) {
        if (!__atomic_exchange_n(&polling, true, __ATOMIC_ACQUIRE)) {
            poll(true);
            __atomic_store_n(&polling, false, __ATOMIC_RELEASE);
        }
        if (++turn % 100 == 0) tell();
        IOSleep(5);
    }
    tell();
    const qdwc3_stats &s = gadget.stats;
    IOLog("Surface USB log: stopped: command failures %u (%x), memory %u, overflow %u, role %x\n", unsigned(s.command_failures), s.last_command_status,
          unsigned(s.dma_mismatch), unsigned(s.overflow), readCore(kGlobalControl) & kRoleMask);
    thread_terminate(current_thread());
}

void restoreController()
{
    if (gadget.stats.init_step >= 2) qdwc3_stop(&gadget);
    qdwc3_wr(scratch + 0x10, hs);
    qdwc3_wr(scratch + 0x30, ss);
    writeCore(kGlobalControl, saved.gctl);
}
}

extern "C" uint32_t qdwc3_rd(uintptr_t address)
{
    const uint32_t value = *reinterpret_cast<volatile uint32_t *>(address);
    asm volatile("dsb osh" ::: "memory");
    return value;
}

extern "C" void qdwc3_wr(uintptr_t address, uint32_t value)
{
    asm volatile("dsb oshst" ::: "memory");
    *reinterpret_cast<volatile uint32_t *>(address) = value;
    asm volatile("dsb osh" ::: "memory");
}

extern "C" void qdwc3_delay_us(uint64_t microseconds)
{
    const uint64_t start = ticks();
    const uint64_t duration = (microseconds * 96 + 4) / 5; // 19.2 MHz
    while (ticks() - start < duration) asm volatile("yield");
}

// Called once the system disk runs (YogaUsbTransport.cpp), on a thread.
extern "C" void yoga_cdc_start(void)
{
    if (surfaceSwitch("ulog") != 1 || core) return;
    uint64_t physical = 0;
    if (!surface_usb_input_controller(&port, &physical)) {
        IOLog("Surface USB log: no second controller that is powered\n");
        return;
    }
    core = yoga_cdc_map_mmio(physical, 0x10000);
    scratch = yoga_cdc_map_mmio(physical + kWrapper, kPageBytes);
    uint32_t id = 0;
    uint64_t fault = 0;
    if (!core || !scratch || !yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(core + kCoreId), &id, &fault)) {
        IOLog("Surface USB log: controller %u cannot be read (%llx)\n", port, static_cast<unsigned long long>(fault));
        return;
    }
    scratch += kScratch;
    const uint32_t gctl = readCore(kGlobalControl);
    const uint32_t role = gctl & kRoleMask;
    // DWC_usb3 ("U3"), DWC_usb31 ("31") or DWC_usb32 ("32"), as a host or already a device.
    const uint32_t family = id >> 16;
    if ((family != 0x5533 && family != 0x3331 && family != 0x3332) || (role != kPeripheral && role != kHost)) {
        IOLog("Surface USB log: controller %u not known: id=%x role=%u\n", port, id, role >> 12);
        return;
    }

    // Memory the controller shares: one piece, its bus address its physical one, not cached. Ordinary uncached memory (write-combined), not
    // device memory: qcom-dwc3.c copies bytes to odd addresses in it, which device memory answers with a fault. Every register write
    // below is preceded by a barrier (qdwc3_wr), so what was written here has arrived before the controller is told to look.
    arena = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMapWriteCombineCache) | static_cast<IOOptionBits>(kIOMemoryMapperNone), QDWC3_ARENA_SIZE, kPageBytes);
    IOByteCount piece = 0;
    const uint64_t bus = arena && arena->prepare() == kIOReturnSuccess ? arena->getPhysicalSegment(0, &piece, kIOMemoryMapperNone) : 0;
    if (!bus || (bus & (kPageBytes - 1)) || piece < QDWC3_ARENA_SIZE) {
        IOLog("Surface USB log: no memory in one piece\n");
        return;
    }
    auto *memory = static_cast<uint8_t *>(arena->getBytesNoCopy());

    saved = {readCore(0xc100), readCore(0xc104), gctl, readCore(0xc12c),
             readCore(0xc11c), readCore(0xc19c), readCore(0xc200), readCore(0xc2c0),
             readCore(0xc630), readCore(0xc700), id};
    hs = qdwc3_rd(scratch + 0x10);
    ss = qdwc3_rd(scratch + 0x30);
    if (role != kPeripheral) {
        // Not while something is plugged in as a device of this machine: a mouse, a dock, a disk.
        const uint32_t cap = readCore(0) & 0xff, ports = readCore(4) >> 24;
        uint32_t attached = 0;
        for (uint32_t n = 0; n < ports && n < 8; ++n) attached |= readCore(cap + 0x400 + 0x10 * n) & 1u;
        if (cap < 0x20 || !ports || attached) {
            IOLog("Surface USB log: controller %u is in use as a host (ports %u, attached %u), left alone\n", port, ports, attached);
            return;
        }
        const uint32_t command = readCore(cap);
        writeCore(cap, command & ~1u);
        for (unsigned i = 0; i < 1000 && !(readCore(cap + 4) & 1u); ++i) qdwc3_delay_us(100);
        if (!(readCore(cap + 4) & 1u)) {
            writeCore(cap, command);
            IOLog("Surface USB log: controller %u did not stop as a host\n", port);
            return;
        }
        writeCore(kGlobalControl, (gctl & ~kRoleMask) | kPeripheral);
        qdwc3_delay_us(50000);
    }
    const int status = qdwc3_takeover(&gadget, core, scratch, &saved, memory, bus, QDWC3_ARENA_SIZE);
    if (status) {
        restoreController();
        IOLog("Surface USB log: controller %u: device start failed at step %u (%d)\n", port, gadget.stats.init_step, status);
        return;
    }
    __atomic_store_n(&active, true, __ATOMIC_RELEASE);
    thread_t thread;
    if (kernel_thread_start(worker, nullptr, &thread) != KERN_SUCCESS) {
        __atomic_store_n(&active, false, __ATOMIC_RELEASE);
        restoreController();
        IOLog("Surface USB log: no thread\n");
        return;
    }
    thread_deallocate(thread);
    IOLog("Surface USB log: controller %u is a serial device now (id=%x, was %s, restored %x)\n", port, id, role == kHost ? "host" : "device", gadget.stats.restored);
}

extern "C" bool yoga_cdc_active(void)
{
    return __atomic_load_n(&active, __ATOMIC_ACQUIRE);
}

// The system is going down with an error: what is left of the log is sent, for three seconds at most.
extern "C" bool yoga_cdc_panic(void)
{
    if (!yoga_cdc_active() ||
        __atomic_exchange_n(&polling, true, __ATOMIC_ACQUIRE)) return false;
    const uint64_t start = ticks();
    bool drained = false;
    while (__atomic_load_n(&active, __ATOMIC_RELAXED) && ticks() - start < 57600000) {
        poll(false);
        uint8_t next;
        uint64_t probe = cursor;
        const auto &pipe = gadget.pipe[0];
        if (qdwc3_ready(&gadget, 0) && !qdwc3_link_down(&gadget) &&
            !yoga_bootlog_read(&probe, &next, 1) &&
            pipe.device2host.head == pipe.device2host.tail && !gadget.ep[kBulkIn].in_progress) {
            drained = true;
            break;
        }
        qdwc3_delay_us(1000);
    }
    __atomic_store_n(&polling, false, __ATOMIC_RELEASE);
    return drained;
}
