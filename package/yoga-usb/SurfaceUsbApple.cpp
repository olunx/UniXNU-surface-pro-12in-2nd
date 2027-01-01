// SPDX-License-Identifier: BSD-2-Clause-Patent
// The USB-C port without the system disk under macOS's own USB driver (Surface Pro 12-inch 2nd Edition), 2026-12-30. Written without
// a run on the device.
//
// Until now this port is run by this repository's own small driver (SurfaceUsbInput.cpp over usb_hid.c): mice, keyboards, hubs and
// sticks, looked at by a thread. With macOS's driver (AppleUSBXHCI, and IOUSBHostFamily above it) every kind of USB device macOS has
// a driver for works there - sound, network adapters, cameras, phones - and the system itself sees what is plugged in.
//
// How: the way UniXNU's QcomDwc3 component goes for its host mode (QcomDwc3Nub and QcomDwc3Xhci, f5edd26, BSD-2-Clause-Patent) and
// yzddmr6/onepluspad-2pro-macos runs on its tablets (Sm8750UsbHostNub and Sm8750XhciHost, 4c19514f, same licence). A nub gives the
// driver what a PCI device or an Apple SoC's node gives it: the controller's registers as memory 0, a name, a bus number, interrupt
// sources. A class on top of AppleUSBXHCI changes four of its 427 methods, by the table of this very kernel collection
// (abi/26C91/usb-xhci-26C91.json; scripts/surface-usb-xhci-abi.py makes the declarations, scripts/build-yoga-display.py checks the
// compiled class against the table, entry by entry):
//   - the power the controller asks for while it exists: on (the family would let an idle one fall to off, and nothing here tells it
//     of a cable);
//   - a 64-bit register read and written as two 32-bit ones, the high half written first (SurfaceUsbSources.h);
//   - the highest power after a sleep of the system: off once, so that the driver starts the controller afresh (its saved state does
//     not come back right on this kind of controller, as the second project found).
// Nothing of Apple's code is changed. That project sets the interrupters in Apple's code to 0, because its controller's line carries
// interrupter 0 alone; here the nub has three interrupt sources instead (SurfaceUsbSources.h). Should the driver not take the second
// and third (the first log tells: "sources registered"), a timer on the driver's own work loop asks it to look at its event rings
// itself whenever an interrupter says something is pending (the method that project names manuallyProcessInterrupts).
//
// Turned on while the system runs, so that a mistake costs no start: sudo sysctl kern.surface_usb_apple=1 hands the port over (what
// was plugged in is given up by the old driver and found again by macOS), 0 takes it back. SurfaceUsbInput.cpp's thread does both.
#include <stdint.h>
extern "C" {
int surface_usb_apple_start(unsigned index, uint64_t physical);
int surface_usb_apple_stop(void);
void surface_usb_apple_report(void);
}
#if SURFACE_USB_APPLE_NONE                                // the class did not build (scripts/build-yoga-display.py): the port stays as it was
int surface_usb_apple_start(unsigned, uint64_t) { return -100; }
int surface_usb_apple_stop(void) { return 0; }
void surface_usb_apple_report(void) {}
#else
#include "OriginalUsbXhciABI.h"
#include "SurfaceUsbSources.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern IOReturn armcpu_spi_share(uint32_t intid, void (*handler)(void *), void *context);
extern IOReturn armcpu_spi_mask(uint32_t intid, bool masked);
extern boolean_t ml_set_interrupts_enabled(boolean_t enable);
void surface_usb_apple_static_init(void) __asm__("__GLOBAL__sub_I_SurfaceUsbApple.cpp");
}

namespace {
// The two controllers' interrupt lines: usb_0 (0x0a600000) and usb_1 (0x0a800000) of mainline's glymur.dtsi, "dwc_usb3", SPI 140 and
// 875; the interrupt controller numbers shared lines from 32. A wrong number costs speed alone: the look serves every source.
constexpr uint32_t kLine[2] = {32 + 140, 32 + 875};
constexpr IOByteCount kWindow = 0x8000;                    // the host's registers, below the DWC3's own (UniXNU's QcomDwc3: DWC3_XHCI_REGS_END)

using Set = surfaceUsb::Sources<IOInterruptAction, OSObject, IOService>;
struct State {
    Set set;
    IOMemoryMap *map;
    volatile uint32_t *registers;                          // the mapped window
    uint32_t operational, runtime, interrupters, ports;    // offsets and counts from the capability words
    uint32_t line;                                         // 0: none
    volatile uint32_t lineShared, polling;
    unsigned index;
    uint64_t reads, writes, manual, lineUnmasks;
    IOService *nub, *host;
    IOTimerEventSource *timer;
    bool classes, thread, running;
    uint32_t known[24];                                    // devices whose name is in the log already: maker and product
    unsigned knownCount;
};
State *gApple;                                             // allocated: the kernel's own data has no room to spare
#define A (*gApple)

uint32_t pendingNow()
{
    uint32_t iman[surfaceUsb::kSources];
    for (unsigned n = 0; n < surfaceUsb::kSources; ++n) iman[n] = n < A.interrupters ? A.registers[(A.runtime + 0x20 + 0x20 * n) / 4] : 0;
    return surfaceUsb::pending(iman, A.registers[(A.operational + 4) / 4]);
}
void lineMask(bool masked)
{
    if (A.line && A.lineShared) (void)armcpu_spi_mask(A.line, masked);
}
// The interrupt line, in interrupt context.
void lineIn(void *)
{
    if (!gApple || !A.registers) return;
    if (!__atomic_load_n(&A.set.open, __ATOMIC_SEQ_CST)) {
        lineMask(true);
        return;
    }
    if (A.set.line(pendingNow)) lineMask(true);
}
// The look, every millisecond while the driver has the port.
void lookThread(void *, wait_result_t)
{
    unsigned hot = 0;
    for (;;) {
        if (!__atomic_load_n(&A.polling, __ATOMIC_ACQUIRE)) {
            IOSleep(50);
            continue;
        }
        const uint64_t before = A.set.source[0].byLook + A.set.source[1].byLook + A.set.source[2].byLook;
        const boolean_t were = ml_set_interrupts_enabled(FALSE);
        const bool unmask = __atomic_load_n(&A.set.open, __ATOMIC_SEQ_CST) && A.set.look(pendingNow);
        (void)ml_set_interrupts_enabled(were);
        if (unmask) {
            ++A.lineUnmasks;
            lineMask(false);
        }
        // Where the look is what serves a source (the line does not carry its interrupter), a millisecond between two transfers of a
        // disk would be long: for two milliseconds after it served one it looks every 50 microseconds, then every millisecond again.
        if (A.set.source[0].byLook + A.set.source[1].byLook + A.set.source[2].byLook != before) hot = 40;
        if (hot) {
            --hot;
            IODelay(50);
        } else IOSleep(1);
    }
}
void waitMs(unsigned ms) { IOSleep(ms); }
}  // namespace

class SurfaceUsbNub : public IOService {
    OSDeclareDefaultStructors(SurfaceUsbNub)
public:
    IOReturn getInterruptType(int source, int *type) override
    {
        if (!gApple || !A.set.valid(source) || !type) return kIOReturnNoInterrupt;
        *type = kIOInterruptTypeLevel;
        return kIOReturnSuccess;
    }
    IOReturn registerInterrupt(int source, OSObject *target, IOInterruptAction handler, void *context) override
    {
        if (!gApple || !A.set.valid(source) || !handler) return kIOReturnNoInterrupt;
        auto &s = A.set.source[source];
        if (!s.install(target, handler, context, this)) return kIOReturnNoResources;
        if (s.registered <= 2)
            IOLog("Surface USB, macOS's driver: interrupt source %d registered by %s\n", source, target ? target->getMetaClass()->getClassName() : "?");
        return kIOReturnSuccess;
    }
    IOReturn unregisterInterrupt(int source) override
    {
        if (!gApple || !A.set.valid(source)) return kIOReturnNoInterrupt;
        auto &s = A.set.source[source];
        if (s.nub != this) return kIOReturnSuccess;
        return s.remove(waitMs, 1000) ? kIOReturnSuccess : kIOReturnBusy;
    }
    IOReturn enableInterrupt(int source) override
    {
        if (!gApple || !A.set.valid(source)) return kIOReturnNoInterrupt;
        if (!A.set.source[source].there()) return kIOReturnNoInterrupt;
        if (A.set.enabled(source)) lineMask(false);
        return kIOReturnSuccess;
    }
    IOReturn disableInterrupt(int source) override
    {
        if (!gApple || !A.set.valid(source)) return kIOReturnNoInterrupt;
        A.set.source[source].disable();
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(SurfaceUsbNub, IOService)

namespace {
struct Window {
    volatile uint32_t *at;
    uint32_t load(uint32_t offset) { return at[offset / 4]; }
    void store(uint32_t offset, uint32_t value) { at[offset / 4] = value; }
    void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }
};
}  // namespace

class SurfaceXhci : public AppleUSBXHCI {
    OSDeclareDefaultStructors(SurfaceXhci)
public:
    // A controller still in its sleep state (1) while its power domain is on again has lost what it knew: off once, and the driver
    // starts it afresh.
    unsigned long maxCapabilityForDomainState(IOPMPowerFlags domain) override
    {
        if ((domain & kIOPMPowerOn) && getPowerState() == 1) return 0;
        return AppleUSBXHCI::maxCapabilityForDomainState(domain);
    }
    uint32_t XHCI_DESIRED_POWER() override { return 3; }
    // The base is the mapped address of the register window; the first accesses are counted for the log, nothing is printed here
    // (the interrupt handlers come this way too).
    uint64_t XHCI_READ64(void *base, uint32_t offset) override
    {
        Window w = {static_cast<volatile uint32_t *>(base)};
        if (gApple) ++A.reads;
        return surfaceUsb::read64(w, offset);
    }
    void XHCI_WRITE64(void *base, uint32_t offset, uint64_t value) override
    {
        Window w = {static_cast<volatile uint32_t *>(base)};
        if (gApple) ++A.writes;
        surfaceUsb::write64(w, offset, value);
    }
    // The driver's own look at its event rings, on its work loop (see the head of this file): only when it took no interrupt source
    // for the transfers' interrupters.
    void manual() { XHCI_MANUAL(); }
};
OSDefineMetaClassAndStructors(SurfaceXhci, AppleUSBXHCI)
static_assert(sizeof(SurfaceXhci) == sizeof(AppleUSBXHCI), "nothing is added to the original's instance");

namespace {
void manualTimer(OSObject *owner, IOTimerEventSource *sender)
{
    SurfaceXhci *host = OSDynamicCast(SurfaceXhci, owner);
    static uint32_t idle;
    if (host && gApple && A.running) {
        // Every millisecond when an interrupter of the transfers asks, and every eighth without, in case it never says so.
        if ((pendingNow() & 6u) || ++idle >= 8) {
            idle = 0;
            ++A.manual;
            host->manual();
        }
        sender->setTimeoutMS(1);
    }
}

bool classesReady()
{
    if (A.classes) return true;
    const kern_return_t loaded = OSKextLoadKextWithIdentifier("com.apple.driver.usb.AppleUSBXHCI");
    void *handle = loaded ? nullptr : OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (handle) surface_usb_apple_static_init();
    A.classes = handle && OSMetaClass::postModLoad(handle) == kOSReturnSuccess;
    IOLog("Surface USB, macOS's driver: its extension %s (%x), this port's classes %s\n", loaded ? "did NOT load" : "is loaded", unsigned(loaded),
          A.classes ? "registered" : "NOT registered");
    return A.classes;
}

unsigned devices(uint32_t *last)
{
    unsigned count = 0;
    OSDictionary *match = IOService::serviceMatching("IOUSBHostDevice");
    OSIterator *found = match ? IOService::getMatchingServices(match) : nullptr;
    while (OSObject *o = found ? found->getNextObject() : nullptr) {
        IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, o);
        bool ours = false;
        for (IORegistryEntry *up = entry; up && !ours; up = up->getParentEntry(gIOServicePlane)) ours = up == A.nub;
        if (!ours) continue;
        ++count;
        OSNumber *vendor = OSDynamicCast(OSNumber, entry->getProperty("idVendor")), *product = OSDynamicCast(OSNumber, entry->getProperty("idProduct"));
        if (!vendor || !product) continue;
        *last = vendor->unsigned32BitValue() << 16 | (product->unsigned32BitValue() & 0xffffu);
        // Each kind of device once by name: what a dock is made of is told by these. Never the serial number.
        bool known = A.knownCount >= sizeof(A.known) / sizeof(A.known[0]);
        for (unsigned k = 0; k < A.knownCount && !known; ++k) known = A.known[k] == *last;
        if (known) continue;
        A.known[A.knownCount++] = *last;
        OSString *name = OSDynamicCast(OSString, entry->getProperty("USB Product Name")), *maker = OSDynamicCast(OSString, entry->getProperty("USB Vendor Name"));
        OSNumber *kind = OSDynamicCast(OSNumber, entry->getProperty("bDeviceClass")), *speed = OSDynamicCast(OSNumber, entry->getProperty("Device Speed"));
        IOLog("Surface USB, macOS's driver: device %04x:%04x \"%.40s\" by \"%.40s\", class %u, speed %u\n", *last >> 16, *last & 0xffffu, name ? name->getCStringNoCopy() : "",
              maker ? maker->getCStringNoCopy() : "", kind ? kind->unsigned32BitValue() : 0u, speed ? speed->unsigned32BitValue() : 99u);
    }
    OSSafeReleaseNULL(found);
    OSSafeReleaseNULL(match);
    return count;
}
}  // namespace

// The old driver has stopped the controller and given up what was plugged in. 0: macOS's driver runs the port. Negative: which step
// failed; everything made is taken back and the old driver goes on.
int surface_usb_apple_start(unsigned index, uint64_t physical)
{
    if (!gApple) gApple = static_cast<State *>(IOMallocZero(sizeof(State)));
    if (!gApple) return -1;
    if (A.running) return 0;
    if (index > 1) return -2;
    if (!classesReady()) return -3;
    A.index = index;
    if (!A.map) {
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, kWindow);
        A.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        OSSafeReleaseNULL(memory);
        if (!A.map) return -4;
        A.registers = reinterpret_cast<volatile uint32_t *>(A.map->getVirtualAddress());
    }
    const uint32_t first = A.registers[0], structure = A.registers[1], runtime = A.registers[6] & ~0x1fu;
    A.operational = first & 0xffu;
    A.runtime = runtime;
    A.interrupters = structure >> 8 & 0x7ffu;
    A.ports = structure >> 24;
    const bool sane = first != 0xffffffffu && A.operational >= 0x20 && !(A.operational & 3u) && runtime && runtime + 0x20 + 0x20 * surfaceUsb::kSources <= kWindow && A.ports &&
                      A.interrupters;
    IOLog("Surface USB, macOS's driver: controller %u: version %x, %u ports, %u interrupters, operational registers at %x, runtime at %x: %s\n", index, first >> 16,
          A.ports, A.interrupters, A.operational, A.runtime, sane ? "as an xHCI" : "NOT as an xHCI");
    if (!sane) return -5;
    if (A.registers[A.operational / 4] & 1u) return -6;        // still running: the old driver did not stop it

    A.set.begin();
    A.line = kLine[index];
    if (!A.lineShared) {
        const IOReturn shared = armcpu_spi_share(A.line, lineIn, nullptr);
        A.lineShared = shared == kIOReturnSuccess;
        IOLog("Surface USB, macOS's driver: interrupt line %u: %s (%x)\n", A.line, A.lineShared ? "taken" : "NOT to be had, the look every millisecond does it all", unsigned(shared));
    }
    lineMask(true);
    if (!A.thread) {
        thread_t thread = nullptr;
        A.thread = kernel_thread_start(lookThread, nullptr, &thread) == KERN_SUCCESS;
        if (A.thread) thread_deallocate(thread);
    }
    if (!A.thread) return -7;

    SurfaceUsbNub *nub = OSTypeAlloc(SurfaceUsbNub);
    IODeviceMemory *range = IODeviceMemory::withRange(physical, kWindow);
    const OSObject *one = range;
    OSArray *ranges = range ? OSArray::withObjects(&one, 1) : nullptr;
    OSData *zero = OSData::withBytes("\0\0\0\0", 4);
    int failed = 0;
    SurfaceXhci *host = nullptr;
    if (!nub || !nub->init() || !ranges || !zero) failed = -8;
    if (!failed) {
        nub->setDeviceMemory(ranges);
        nub->setName("usb-host0");
        nub->setProperty("bus-number", zero);
        // No USB 2 link power management by the driver: this core's settings for it (Linux's device tree gives it several) are not made here.
        nub->setProperty("UsbHostControllerUSB2LPMPolicy", uint64_t(0), 32);
        if (!nub->attach(IOService::getPlatform())) failed = -9;
    }
    if (!failed) {
        nub->registerService();
        A.nub = nub;
        __atomic_store_n(&A.polling, 1u, __ATOMIC_RELEASE);
        host = OSTypeAlloc(SurfaceXhci);
        if (!host || !host->init()) failed = -10;
        else if (!host->attach(nub)) failed = -11;
        else if (!host->start(nub)) {
            host->detach(nub);
            failed = -12;
        }
    }
    OSSafeReleaseNULL(ranges);
    OSSafeReleaseNULL(range);
    OSSafeReleaseNULL(zero);
    if (failed) {
        __atomic_store_n(&A.polling, 0u, __ATOMIC_RELEASE);
        (void)A.set.end(waitMs, 1000);
        lineMask(true);
        OSSafeReleaseNULL(host);
        if (A.nub) A.nub->terminate(kIOServiceSynchronous);
        A.nub = nullptr;
        OSSafeReleaseNULL(nub);
        IOLog("Surface USB, macOS's driver: NOT started (%d); the port goes back to this port's own driver\n", failed);
        return failed;
    }
    A.host = host;
    A.running = true;
    const bool second = A.set.source[1].there(), third = A.set.source[2].there();
    IOLog("Surface USB, macOS's driver: started on controller %u; sources registered: 0 %s, 1 %s, 2 %s; 64-bit registers: %llu read, %llu written\n", index,
          A.set.source[0].there() ? "yes" : "NO", second ? "yes" : "NO", third ? "yes" : "NO", static_cast<unsigned long long>(A.reads),
          static_cast<unsigned long long>(A.writes));
    if (!second || !third) {
        IOWorkLoop *loop = host->getWorkLoop();
        A.timer = loop ? IOTimerEventSource::timerEventSource(host, manualTimer) : nullptr;
        const bool added = A.timer && loop->addEventSource(A.timer) == kIOReturnSuccess;
        if (added) A.timer->setTimeoutMS(1);
        IOLog("Surface USB, macOS's driver: it took no source for its transfers: its own look at the event rings is asked for by a timer on its work loop: %s\n",
              added ? "running" : "NOT running, transfers will end by their time limits alone");
    }
    return 0;
}

// 0: the port is free again, the controller left to whoever starts it next.
int surface_usb_apple_stop(void)
{
    if (!gApple || !A.running) return 0;
    A.running = false;
    if (A.timer) {
        A.timer->cancelTimeout();
        if (IOWorkLoop *loop = A.host ? A.host->getWorkLoop() : nullptr) loop->removeEventSource(A.timer);
        OSSafeReleaseNULL(A.timer);
    }
    // The nub goes as a controller taken out of a slot does (UniXNU's QcomDwc3 leaves its host role so): the family stops the devices
    // and the driver. The sources stay served until it has let go of them.
    const bool gone = A.nub && A.nub->terminate(kIOServiceSynchronous);
    const bool idle = A.set.end(waitMs, 1000);
    __atomic_store_n(&A.polling, 0u, __ATOMIC_RELEASE);
    lineMask(true);
    const uint32_t command = A.registers[A.operational / 4], status = A.registers[(A.operational + 4) / 4];
    IOLog("Surface USB, macOS's driver: stopped: nub gone %u, sources idle %u, controller command %x status %x (%s)\n", unsigned(gone), unsigned(idle), command, status,
          status & 1u ? "halted" : "NOT halted");
    OSSafeReleaseNULL(A.host);
    OSSafeReleaseNULL(A.nub);
    return (status & 1u) || !(command & 1u) ? 0 : -1;
}

// With the other reports of the port, every half minute.
void surface_usb_apple_report(void)
{
    if (!gApple || !A.running) return;
    uint32_t last = 0;
    const unsigned count = devices(&last);
    const auto &s = A.set.source;
    IOLog("Surface USB, macOS's driver: devices %u (last %04x:%04x), power state %lu; line: %llu entries, %llu for nobody, %llu too many, unmasked by the look %llu\n", count,
          last >> 16, last & 0xffffu, A.host ? static_cast<unsigned long>(A.host->getPowerState()) : 0ul, static_cast<unsigned long long>(A.set.entries), static_cast<unsigned long long>(A.set.strays),
          static_cast<unsigned long long>(A.set.storms), static_cast<unsigned long long>(A.lineUnmasks));
    IOLog("Surface USB, macOS's driver: handlers called by the line / by the look: commands and ports %llu / %llu, transfers %llu / %llu, isochronous %llu / %llu; its own look asked %llu "
          "times; 64-bit registers %llu read, %llu written\n",
          static_cast<unsigned long long>(s[0].byLine), static_cast<unsigned long long>(s[0].byLook), static_cast<unsigned long long>(s[1].byLine),
          static_cast<unsigned long long>(s[1].byLook), static_cast<unsigned long long>(s[2].byLine), static_cast<unsigned long long>(s[2].byLook),
          static_cast<unsigned long long>(A.manual), static_cast<unsigned long long>(A.reads), static_cast<unsigned long long>(A.writes));
}
#endif
