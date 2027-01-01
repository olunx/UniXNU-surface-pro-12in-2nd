// SPDX-License-Identifier: BSD-2-Clause-Patent
// Mice and keyboards on the USB-C port that does not carry the system disk (Surface Pro 12-inch 2nd Edition). usb_hid.c runs the
// port's own xHCI controller; every HID interface it finds becomes one IOHIDDevice here, with the device's own report descriptor and
// reports, so the system's HID event driver handles it as it would behind Apple's USB stack. The class is compiled against Apple's
// public IOHIDFamily headers and bound to the family of the system's own collection by scripts/build-yoga-display.py, in the way
// UniXNU-sheng's KeyboardCover.cpp is.
#include <IOKit/hid/IOHIDDevice.h>
#include "SurfaceInput.h"
#include "SurfaceSwitch.h"
#include "SurfaceUsb3.h"
#include "../snap-touchpad/hid-mt2.h"
#include "usb_hid.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern "C" bool surface_usb_disk_serve(void);
extern "C" void surface_usb_disk_wait(uint32_t milliseconds);
extern "C" void surface_usb_disk_report(void);
extern "C" {
extern kmod_info_t g_kernel_kmod_info;
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern bool surface_usb_input_controller(unsigned *index, uint64_t *physical);
// macOS's own USB driver on this port (SurfaceUsbApple.cpp).
extern int surface_usb_apple_start(unsigned index, uint64_t physical);
extern int surface_usb_apple_stop(void);
extern void surface_usb_apple_report(void);
int surface_usb_apple_set(int on);
int surface_usb_apple_now(void);
void surface_usb_input_static_init(void) __asm__("__GLOBAL__sub_I_SurfaceUsbInput.cpp");
}

// The instance size of the class in the collection (the reference's hid-device-26C5035r.json), which this one extends.
static_assert(sizeof(IOHIDDevice) == 0xd0, "IOHIDDevice's size in this build of IOHIDFamily");
class SurfaceUsbHid;

namespace {
constexpr IOByteCount kRegisterBytes = 0x10000;      // the xHCI block and the DWC3 globals behind it
constexpr IOByteCount kArenaBytes = 1024 * 1024;

usb_hid *gUsbState;                                  // allocated, not static: the kernel's own data has no room to spare
#define gUsb (*gUsbState)
IOMemoryMap *gRegisters;
IOBufferMemoryDescriptor *gArena;
unsigned gIndex, gAttached;
uint64_t gPhysical;
// kern.surface_usb_apple: who runs this port. Wanted is what was asked; On is what the thread has done about it (2: it was refused, and
// the reason is kept for the reading).
volatile int gAppleWanted, gAppleOn, gAppleWhy;
// Switch ua (2027-01-01): 1 hands the port to macOS's own driver by itself, half a minute after this thread's start (the desktop
// first), once; kern.surface_usb_apple takes it back and hands it over as before. Without the word: 1 in a start whose external
// display is macOS's second screen (dp at 5: the start without a key), because a display's own USB devices - its camera, speakers,
// brightness - are for macOS's drivers, and 0 in every other start. The hand-over by the sysctl ran on the device on 2026-12-31
// (build 02de268 and later: a stick at 5 Gbit/s, through a sleep); by itself it has not run yet.
unsigned gAppleByItself;
uint64_t gAppleDue;
bool gClassReady;
volatile int gState;                                 // 0 not asked for, 1 running, negative: why it ended
uint32_t gFirstReports;

// One output report on its way from a HID client's thread to the thread that owns the controller (the keyboard's LEDs).
IOLock *gOutputLock;
struct { void *client; uint32_t type, id, length; uint8_t bytes[16]; } gOutput;
}

class SurfaceUsbHid : public IOHIDDevice {
    OSDeclareDefaultStructors(SurfaceUsbHid)
    IOWorkLoop *inputLoop = nullptr;
    IOCommandGate *gate = nullptr;
    IOBufferMemoryDescriptor *inputReport = nullptr;
    uint8_t *descriptor = nullptr;
    uint32_t descriptorLength = 0, longest = 0, vendor = 0, product = 0, location = 0;
    char name[48] = {};
    bool gateAdded = false, stopping = false, reporting = false;
    hid_mt2 *apple = nullptr;                            // a touchpad shown as one of Apple's own (surface_trackpad_publish)
public:
    char screen[40] = {};                                // a touch screen of the display with this identifier (surface_screen_publish)
protected:
    uint8_t query = 0;
    surface_hid_output_t output = nullptr;               // where output reports go; none: to the USB controller's thread
    void *outputContext = nullptr;

    static IOReturn submitAction(OSObject *owner, void *bytes, void *length, void *, void *)
    {
        SurfaceUsbHid *self = OSDynamicCast(SurfaceUsbHid, owner);
        const uintptr_t count = reinterpret_cast<uintptr_t>(length);
        if (!self || self->stopping || self->reporting || !self->inputReport || !count || count > self->longest) return kIOReturnNotReady;
        self->reporting = true;
        self->inputReport->setLength(count);
        const IOReturn result = self->inputReport->writeBytes(0, bytes, count) == count
            ? self->handleReport(self->inputReport, kIOHIDReportTypeInput, 0) : kIOReturnNoSpace;
        self->reporting = false;
        return result;
    }

public:
    using IOHIDDevice::getReport;
    using IOHIDDevice::setReport;
    bool describe(const usb_hid_node *node, const usb_hid_interface *interface, const uint8_t *bytes, uint32_t length)
    {
        descriptor = static_cast<uint8_t *>(IOMalloc(length));
        if (!descriptor) return false;
        descriptorLength = length;
        for (uint32_t n = 0; n < length; ++n) descriptor[n] = const_cast<const volatile uint8_t *>(bytes)[n];
        longest = interface->length;
        vendor = node->vendor;
        product = node->product;
        location = 0x10000000u | (node->device.route & 0xfffffu) << 4 | (interface->number & 15u);
        strlcpy(name, node->name[0] ? node->name : "USB input device", sizeof(name));
        return true;
    }
    // A device that is not on USB: the keyboard cover, the touchscreen (SurfaceInput.cpp).
    bool describe(const char *title, uint32_t vendorId, uint32_t productId, uint32_t place, const uint8_t *bytes, uint32_t length,
                  uint32_t input, surface_hid_output_t sink, void *context)
    {
        descriptor = static_cast<uint8_t *>(IOMalloc(length));
        if (!descriptor) return false;
        descriptorLength = length;
        memcpy(descriptor, bytes, length);
        longest = input;
        vendor = vendorId;
        product = productId;
        location = place;
        output = sink;
        outputContext = context;
        strlcpy(name, title, sizeof(name));
        return longest != 0;
    }
    bool describe(const hid_mt2 *geometry, uint32_t place)
    {
        uint32_t length = 0;
        const uint8_t *bytes = hid_mt2_report_descriptor(&length);
        apple = static_cast<hid_mt2 *>(IOMalloc(sizeof(hid_mt2)));
        if (!apple) return false;
        *apple = *geometry;
        return describe("Surface Touchpad", HID_MT2_VENDOR, HID_MT2_PRODUCT, place, bytes, length, HID_MT2_MAX_REPORT, nullptr, nullptr);
    }
    IOReturn submit(const uint8_t *bytes, uint32_t length)
    {
        return gate ? gate->runAction(&SurfaceUsbHid::submitAction, const_cast<uint8_t *>(bytes),
                                      reinterpret_cast<void *>(uintptr_t(length))) : kIOReturnNotReady;
    }
    IOWorkLoop *getWorkLoop() const override { return inputLoop; }
    OSString *newTransportString() const override { return OSString::withCString(apple || screen[0] ? "I2C" : "USB"); }
    OSString *newProductString() const override { return OSString::withCString(name); }
    OSNumber *newVendorIDNumber() const override { return OSNumber::withNumber(vendor, 32); }
    OSNumber *newProductIDNumber() const override { return OSNumber::withNumber(product, 32); }
    OSNumber *newLocationIDNumber() const override { return OSNumber::withNumber(location, 32); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override
    {
        if (!out || !descriptor) return kIOReturnBadArgument;
        *out = IOBufferMemoryDescriptor::withBytes(descriptor, descriptorLength, kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    // Only the questions of Apple's touchpad driver are answered, from memory, with the buffer's length set to the answer's: it reads that back.
    IOReturn getReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override
    {
        if (!apple || !report || type != kIOHIDReportTypeFeature) return kIOReturnUnsupported;
        uint8_t bytes[HID_MT2_MAX_FEATURE];
        const uint32_t length = hid_mt2_feature(apple, static_cast<uint8_t>(options), __atomic_load_n(&query, __ATOMIC_RELAXED), bytes, sizeof(bytes));
        if (!length) return kIOReturnUnsupported;
        if (auto *buffer = OSDynamicCast(IOBufferMemoryDescriptor, report)) {
            if (length > buffer->getCapacity()) return kIOReturnNoSpace;
            buffer->setLength(length);
        } else if (length > report->getLength()) return kIOReturnNoSpace;
        return report->writeBytes(0, bytes, length) == length ? kIOReturnSuccess : kIOReturnNoSpace;
    }
    IOReturn setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) override
    {
        const IOByteCount length = report ? report->getLength() : 0;
        if (apple) {                                     // it is no Apple sensor: accepted and left alone, but for the question before a getReport
            uint8_t bytes[2] = {};
            if (type == kIOHIDReportTypeFeature && (options & 0xff) == 1 && length >= 2 && report->readBytes(0, bytes, 2) == 2)
                __atomic_store_n(&query, bytes[0] == 1 ? bytes[1] : bytes[0], __ATOMIC_RELAXED);
            return kIOReturnSuccess;
        }
        if (outputContext || output) {
            uint8_t bytes[32];
            if (!output || type != kIOHIDReportTypeOutput || !length || length > sizeof(bytes)) return kIOReturnUnsupported;
            if (report->readBytes(0, bytes, length) != length) return kIOReturnNoSpace;
            return output(outputContext, this, bytes, static_cast<uint32_t>(length)) ? kIOReturnSuccess : kIOReturnBusy;
        }
        if (type != kIOHIDReportTypeOutput || !length || length > sizeof(gOutput.bytes) || !gOutputLock) return kIOReturnUnsupported;
        IOLockLock(gOutputLock);
        const bool copied = report->readBytes(0, gOutput.bytes, length) == length;
        gOutput.client = copied ? this : nullptr;
        gOutput.type = 2;
        gOutput.id = options & 0xff;
        gOutput.length = static_cast<uint32_t>(length);
        IOLockUnlock(gOutputLock);
        return copied ? kIOReturnSuccess : kIOReturnNoSpace;
    }
    bool start(IOService *provider) override
    {
        inputLoop = IOWorkLoop::workLoop();
        gate = inputLoop ? IOCommandGate::commandGate(this) : nullptr;
        if (!gate || inputLoop->addEventSource(gate) != kIOReturnSuccess) return false;
        gateAdded = true;
        inputReport = IOBufferMemoryDescriptor::withCapacity(longest, kIODirectionNone);
        if (apple) {
            setProperty("VersionNumber", HID_MT2_VERSION, 32);
            setProperty("ReportInterval", 8000, 32);
            return inputReport && setProperty("Built-In", true) && IOHIDDevice::start(provider);
        }
        // A touch screen of the built-in display (surface_screen.h): macOS 27 routes its fingers to the display named here. Not the
        // generic pointer behaviour. After onepluspad-2pro-macos's ErhaiTouchHID::publishNative (BSD-2-Clause-Patent).
        if (screen[0])
            return inputReport && setProperty("Built-In", true) && setProperty("DisplayIntegrated", true) && setProperty("DigitizerCollectionDispatch", true) &&
                   setProperty("displayUUID", screen) && IOHIDDevice::start(provider);
        // The generic HID event personality, as for any USB mouse or keyboard.
        return inputReport && setProperty("HIDDefaultBehavior", true) && IOHIDDevice::start(provider);
    }
    void stop(IOService *provider) override
    {
        if (gateAdded) gate->runAction([](OSObject *owner, void *, void *, void *, void *) -> IOReturn {
            static_cast<SurfaceUsbHid *>(owner)->stopping = true;
            return kIOReturnSuccess;
        });
        IOHIDDevice::stop(provider);
    }
    void free() override
    {
        if (gateAdded) inputLoop->removeEventSource(gate);
        OSSafeReleaseNULL(inputReport);
        OSSafeReleaseNULL(gate);
        OSSafeReleaseNULL(inputLoop);
        if (descriptor) IOFree(descriptor, descriptorLength);
        descriptor = nullptr;
        if (apple) IOFree(apple, sizeof(hid_mt2));
        apple = nullptr;
        IOHIDDevice::free();
    }
};
OSDefineMetaClassAndStructors(SurfaceUsbHid, IOHIDDevice)

namespace {

bool registerClass()
{
    // Asked for by the USB, the cover's and the touchscreen's thread, whichever comes first.
    static volatile int busy;
    while (__sync_lock_test_and_set(&busy, 1)) IOSleep(5);
    struct Leave { ~Leave() { __sync_lock_release(&busy); } } leave;
    if (gClassReady) return true;
    const kern_return_t loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily");
    void *handle = loaded ? nullptr : OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (handle) {
        surface_usb_input_static_init();
        gClassReady = OSMetaClass::postModLoad(handle) == kOSReturnSuccess;
    }
    if (!gClassReady) IOLog("Surface input: HID class not registered (load=%x)\n", unsigned(loaded));
    return gClassReady;
}

// Read-only, and only after a failure: did the controller's own bus accesses fail, and how does the system memory-management unit
// treat this port's stream (0x1420 and 0x1460 in Linux's glymur.dtsi)? The unit serves the running disk, so it is powered.
void explain()
{
    const uintptr_t base = gRegisters->getVirtualAddress();
    uint32_t cap = 0, command = 0, state = 0, port = 0, gsts = 0, low = 0, high = 0;
    uint64_t esr = 0;
    auto rd = [&](uintptr_t at, uint32_t &out) { return yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(at), &out, &esr); };
    rd(base, cap);
    rd(base + (cap & 0xff), command);
    rd(base + (cap & 0xff) + 4, state);
    rd(base + (cap & 0xff) + 0x400, port);
    rd(base + 0xc118, gsts);
    rd(base + 0xc130, low);
    rd(base + 0xc134, high);
    IOLog("Surface input: controller %u step=%u init=%u usbcmd=%x usbsts=%x portsc=%x gsts=%x buserr=%x:%x last=%u\n", gIndex, gUsb.step,
          gUsb.controller.stats.init_step, command, state, port, gsts, high, low, gUsb.controller.stats.last_completion);
    static bool looked;
    if (looked) return;
    looked = true;
    IOSleep(8000);                                       // the lines above reach the disk's log first
    IODeviceMemory *memory = IODeviceMemory::withRange(0x15000000, 0x1000);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly) : nullptr;
    if (memory) memory->release();
    if (!map) return;
    const uintptr_t smmu = map->getVirtualAddress();
    uint32_t cr0 = 0, id0 = 0, fault = 0, stream = 0;
    if (rd(smmu, cr0) && rd(smmu + 0x20, id0)) {
        rd(smmu + 0x48, fault);
        rd(smmu + 0x50, stream);
        IOLog("Surface input: smmu cr0=%x id0=%x gfsr=%x gfsynr0=%x\n", cr0, id0, fault, stream);
        const unsigned groups = (id0 & 0xff) < 128 ? id0 & 0xff : 128;
        for (unsigned n = 0; n < groups; ++n) {
            uint32_t match = 0, route = 0;
            if (!rd(smmu + 0x800 + 4 * n, match) || !rd(smmu + 0xc00 + 4 * n, route)) break;
            const uint32_t mask = (match >> 16) & 0x7fff, ident = match & 0x7fff;
            if ((match >> 31) && (((0x1420u ^ ident) & ~mask & 0x7fff) == 0 || ((0x1460u ^ ident) & ~mask & 0x7fff) == 0))
                IOLog("Surface input: smmu group %u smr=%x s2cr=%x\n", n, match, route);
        }
    }
    map->release();
}

void sendOutput()
{
    uint8_t bytes[sizeof(gOutput.bytes)];
    IOLockLock(gOutputLock);
    void *client = gOutput.client;
    const uint32_t type = gOutput.type, id = gOutput.id, length = gOutput.length;
    if (client) memcpy(bytes, gOutput.bytes, length);
    gOutput.client = nullptr;
    IOLockUnlock(gOutputLock);
    if (client) usb_hid_set_report(&gUsb, client, type, id, bytes, length);
}

int prepare()
{
    gUsbState = static_cast<usb_hid *>(IOMallocZero(sizeof(usb_hid)));
    if (!gUsbState) return -8;
    uint64_t physical = 0;
    if (!surface_usb_input_controller(&gIndex, &physical)) return -1;
    gPhysical = physical;
    IODeviceMemory *memory = IODeviceMemory::withRange(physical, kRegisterBytes);
    gRegisters = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (!gRegisters) return -2;
    // The same kind of arena the disk's controller works with: contiguous, uncached, addressed without a mapper.
    gArena = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
        static_cast<IOOptionBits>(kIOMapInhibitCache) | static_cast<IOOptionBits>(kIOMemoryMapperNone), kArenaBytes, 65536);
    if (!gArena || gArena->prepare() != kIOReturnSuccess) return -3;
    IOByteCount contiguous = 0;
    const uint64_t bus = gArena->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
    gOutputLock = IOLockAlloc();
    if (!bus || (bus & 4095) || contiguous < kArenaBytes || !gOutputLock) return -4;
    if (!registerClass()) return -5;
    usb_hid_prepare(&gUsb, gRegisters->getVirtualAddress(), static_cast<uint8_t *>(gArena->getBytesNoCopy()), bus, kArenaBytes);
    // 2026-12-28, switch ss (written without a device run): a SuperSpeed disk or stick plugged into this port while the machine runs
    // gets the port's fast lanes (usb_hid.c tells how; usb_hid_lanes below is this machine's side of it). Without the switch
    // everything on this port is on the USB 2 pins, as before.
    // 2026-12-31: without a switch, in every start (surface-ss=0 is as before). Under this port's own driver the link never came up on
    // these lanes; under macOS's own driver (kern.surface_usb_apple=1) a stick ran at 5 Gbit/s in starts that had the switch (builds 2dcf9b2, a042203).
    gUsb.fast_wanted = surfaceSwitch("ss", 1) == 1u;
    return 0;
}

// The fast lanes of this port for usb_hid.c, which calls with the controller halted. Which way round the plug is, nothing tells this
// port (the port controller's reports do not arrive here), so the way the lane PHY was left is tried first and then the other; a
// cable without the fast wires fails both ways, and the lanes go down again.
unsigned gLanesWay;

// SuperSpeed tried out on this port (surface-usb3 bit 1), where a failure costs nothing: the system disk and its log are on the other
// one. Mice and keyboards stay on USB 2 whatever comes of it; the lanes stay up only if a link did.
void tryLanes()
{
    if (!(surface_usb3_wanted() & 2u)) return;
    IOSleep(6000);                                       // the hand-off state reaches the disk's log first
    const unsigned first = surface_usb3_orientation(gIndex);
    uint32_t port = 0;
    for (unsigned attempt = 0; attempt < 2 && !port; ++attempt) {
        const unsigned reversed = first ^ attempt;
        struct xhci &x = gUsb.controller;
        IOLog("Surface USB3: port %u, orientation %u: starting the lane PHY\n", gIndex, reversed);
        IOSleep(2500);
        x.base = gUsb.base;
        x.op = x.base + (xhci_rd32(x.base) & 0xff);
        xhci_stop(&x);
        const int step = surface_usb3_start(gIndex, reversed);
        IOLog("Surface USB3: port %u, orientation %u: %s (%d)\n", gIndex, reversed, step ? "PHY not ready" : "PHY ready", step);
        if (step) continue;
        const int init = xhci_init(&x, gUsb.base, gUsb.dma, gUsb.bus, gUsb.bytes);
        port = init ? 0 : xhci_wait_superspeed(&x, 3000);
        surface_usb3_describe(gIndex, port ? "link up" : "no link");
        IOLog("Surface USB3: port %u, orientation %u: controller=%d link port=%u portsc=%x %x, link states seen %x %x\n", gIndex, reversed, init, port,
              init ? 0 : xhci_portsc(&x, 1), init ? 0 : xhci_portsc(&x, 2), xhci_link_seen[0], xhci_link_seen[1]);
        xhci_stop(&x);
    }
    if (!port) surface_usb3_stop(gIndex);
    IOLog("Surface USB3: port %u: %s\n", gIndex, port ? "SuperSpeed works" : "no SuperSpeed link");
}

// The port handed to macOS's own driver and taken back, on the thread that owns the controller. True: macOS's driver has it now.
bool appleTurn()
{
    const int wanted = __atomic_load_n(&gAppleWanted, __ATOMIC_ACQUIRE);
    if (wanted && !gAppleOn) {
        IOLog("Surface input: the port is handed to macOS's own USB driver: %u devices given up here first\n", gAttached);
        usb_hid_release(&gUsb);
        while (surface_usb_disk_serve()) {}                  // whoever waits for a stick hears that it is gone
        const int result = surface_usb_apple_start(gIndex, gPhysical);
        gAppleWhy = result;
        if (result) {
            IOLog("Surface input: macOS's own USB driver did not start (%d): this port's own driver goes on\n", result);
            __atomic_store_n(&gAppleWanted, 0, __ATOMIC_RELEASE);
        } else gAppleOn = 1;
    } else if (!wanted && gAppleOn) {
        const int result = surface_usb_apple_stop();
        gAppleWhy = result;
        gAppleOn = 0;
        IOLog("Surface input: the port is taken back from macOS's own USB driver (%d); this port's own driver starts the controller anew\n", result);
    }
    return gAppleOn != 0;
}

void worker(void *, wait_result_t)
{
    int failure = prepare();
    if (failure) {
        gState = failure;
        IOLog("Surface input: not started (%d)\n", failure);
        thread_terminate(current_thread());
    }
    gState = 1;
    IOLog("Surface input: USB controller %u taken for input devices\n", gIndex);
    tryLanes();
    gAppleByItself = surfaceSwitch("ua", surfaceSwitch("dp", 5) >= 5u ? 1u : 0u) == 1u;
    if (gAppleByItself) {
        clock_interval_to_deadline(30, NSEC_PER_SEC, &gAppleDue);
        IOLog("Surface input: the port goes to macOS's own USB driver by itself in half a minute (sudo sysctl kern.surface_usb_apple=0 takes it back)\n");
    }
    unsigned failed = 0;
    for (;;) {
        if (gState == -9) thread_terminate(current_thread());   // its clocks did not come back after a sleep (surface_usb_port_rest)
        if (gAppleByItself && mach_absolute_time() >= gAppleDue) {
            gAppleByItself = 0;                              // once: what the sysctl has asked since is not overruled
            if (!gAppleOn && !__atomic_load_n(&gAppleWanted, __ATOMIC_ACQUIRE)) {
                IOLog("Surface input: half a minute on: the port is handed to macOS's own USB driver by itself\n");
                __atomic_store_n(&gAppleWanted, 1, __ATOMIC_RELEASE);
            }
        }
        if (appleTurn()) {
            IOSleep(200);
            continue;
        }
        const uint32_t pause = usb_hid_service(&gUsb);
        if (!pause) {
            explain();
            if (++failed >= 3) break;
            IOSleep(5000);
            continue;
        }
        sendOutput();
        // Sticks and disks (SurfaceUsbDisk.cpp): with requests waiting, no rest between two looks at the port.
        if (!surface_usb_disk_serve()) surface_usb_disk_wait(pause / 1000 ? pause / 1000 : 1);
    }
    while (surface_usb_disk_serve()) {}                      // whoever still waits for a stick hears that it is gone
    gState = -6;
    IOLog("Surface input: the controller does not start, given up\n");
    thread_terminate(current_thread());
}

}  // namespace

template <typename Describe> static void *publish(const char *name, uint32_t vendor, uint32_t product, Describe describe)
{
    if (!registerClass()) return nullptr;
    OSDictionary *match = IOService::serviceMatching("IOHIDResource");
    IOService *resource = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
    SurfaceUsbHid *device = resource ? new SurfaceUsbHid : nullptr;
    bool attached = false, started = false;
    if (device && device->init() && describe(device)) {
        attached = device->attach(resource);
        started = attached && device->start(resource);
    }
    IOLog("Surface input: \"%s\" %04x:%04x: resource=%u attached=%u started=%u\n", name, vendor, product, unsigned(resource != nullptr),
          unsigned(attached), unsigned(started));
    if (!started && device) {
        if (attached) device->detach(resource);
        OSSafeReleaseNULL(device);
    }
    OSSafeReleaseNULL(resource);
    OSSafeReleaseNULL(match);
    return device;
}

extern "C" void *surface_hid_publish(const char *name, uint32_t vendor, uint32_t product, uint32_t location, const uint8_t *descriptor,
                                      uint32_t length, uint32_t longest, surface_hid_output_t output, void *context)
{
    return publish(name, vendor, product, [&](SurfaceUsbHid *d) { return d->describe(name, vendor, product, location, descriptor, length, longest, output, context); });
}

// ---- a touch screen of the built-in display -----------------------------------------------------------------------------------------
static volatile uint32_t gScreenState;
static SurfaceUsbHid *gScreen;
// macOS's event driver on the touch screen, as it is first published: the display's identifier goes onto it before WindowServer
// reads it, and what it says of itself is noted for the log.
static bool screenDriver(void *, void *, IOService *service, IONotifier *)
{
    for (IOService *provider = service->getProvider(); provider; provider = provider->getProvider()) {
        if (provider != gScreen || !gScreen) continue;
        uint32_t bits = 1;
        if (service->getProperty("DisplayIntegrated") == kOSBooleanTrue) bits |= 2;
        if (service->getProperty("Built-In") == kOSBooleanTrue) bits |= 4;
        const OSDictionary *digitizer = OSDynamicCast(OSDictionary, service->getProperty("Digitizer"));
        if (digitizer && digitizer->getObject("collectionDispatch") == kOSBooleanTrue) bits |= 8;
        if (service->setProperty("displayUUID", gScreen->screen) && OSDynamicCast(OSString, service->getProperty("displayUUID"))) bits |= 16;
        __atomic_or_fetch(&gScreenState, bits, __ATOMIC_RELEASE);
        IOLog("Surface input: touch screen: macOS's driver %s is on it: display integrated %u, built in %u, finger collections %u, the display's identifier on it %u\n",
              service->getMetaClass()->getClassName(), unsigned(bits >> 1 & 1), unsigned(bits >> 2 & 1), unsigned(bits >> 3 & 1), unsigned(bits >> 4 & 1));
        break;
    }
    return true;
}
extern "C" uint32_t surface_screen_state(void) { return __atomic_load_n(&gScreenState, __ATOMIC_ACQUIRE); }
extern "C" void *surface_screen_publish(const char *name, uint32_t vendor, uint32_t product, uint32_t location, const uint8_t *descriptor, uint32_t length,
                                         uint32_t longest, uint32_t wait_ms)
{
    // The display's driver gives the identifier WindowServer knows the panel by (IOMFBUUID; scripts/build-yoga-display.py).
    char uuid[40] = {};
    OSDictionary *match = IOService::serviceMatching("NativeLegacyDisplay");
    IOService *display = match ? IOService::waitForMatchingService(match, uint64_t(wait_ms) * 1000000ull) : nullptr;
    for (uint32_t waited = 0; display && !uuid[0] && waited <= 5000; waited += 100) {
        OSObject *o = display->copyProperty("IOMFBUUID");
        if (const OSString *text = OSDynamicCast(OSString, o)) strlcpy(uuid, text->getCStringNoCopy(), sizeof(uuid));
        OSSafeReleaseNULL(o);
        if (!uuid[0]) IOSleep(100);
    }
    OSSafeReleaseNULL(display);
    OSSafeReleaseNULL(match);
    if (strlen(uuid) != 36) {
        IOLog("Surface input: touch screen: no display with an identifier (%u characters): not published\n", unsigned(strlen(uuid)));
        return nullptr;
    }
    static IONotifier *watch;
    if (!watch) {
        OSDictionary *drivers = IOService::serviceMatching("IOHIDEventService");
        watch = drivers ? IOService::addMatchingNotification(gIOFirstPublishNotification, drivers, &screenDriver, nullptr) : nullptr;
        OSSafeReleaseNULL(drivers);
    }
    void *device = publish(name, vendor, product, [&](SurfaceUsbHid *d) {
        strlcpy(d->screen, uuid, sizeof(d->screen));
        gScreen = d;                                        // before its start: the driver's notification can come during it
        return d->describe(name, vendor, product, location, descriptor, length, longest, nullptr, nullptr);
    });
    if (!device) gScreen = nullptr;
    return device;
}

extern "C" void *surface_trackpad_publish(const hid_mt2 *geometry, uint32_t location)
{
    return publish("Surface Touchpad, as Apple's", HID_MT2_VENDOR, HID_MT2_PRODUCT, [&](SurfaceUsbHid *d) { return d->describe(geometry, location); });
}

// What the system has built on the device, by class name (the classes are Apple's, not linked): after Snapdragon-Hackintosh's
// SnapI2CHID/multitouch.cpp (MIT). Bits: 1 an interface, 2 Apple's touchpad driver, 4 another driver, 8 its device, 16 somebody reads the touches.
static void above(IORegistryEntry *entry, unsigned depth, uint32_t &bits)
{
    OSIterator *children = entry->getChildIterator(gIOServicePlane);
    if (!children) return;
    while (OSObject *o = children->getNextObject()) {
        IORegistryEntry *child = OSDynamicCast(IORegistryEntry, o);
        if (!child) continue;
        const char *name = child->getMetaClass()->getClassName();
        if (!depth) bits |= 1;
        else if (depth == 1) bits |= strncmp(name, "AppleMultitouch", 15) ? 4 : 2;
        else if (!strcmp(name, "AppleMultitouchDevice")) bits |= 8;
        else if (!strcmp(name, "AppleMultitouchDeviceUserClient")) bits |= 16;
        if (depth < 3) above(child, depth + 1, bits);
    }
    children->release();
}
extern "C" uint32_t surface_trackpad_stack(void *client)
{
    uint32_t bits = 0;
    above(static_cast<SurfaceUsbHid *>(client), 0, bits);
    return bits;
}

extern "C" bool surface_hid_report(void *client, const uint8_t *bytes, uint32_t length)
{
    return static_cast<SurfaceUsbHid *>(client)->submit(bytes, length) == kIOReturnSuccess;
}

extern "C" void surface_hid_withdraw(void *client)
{
    auto *device = static_cast<SurfaceUsbHid *>(client);
    device->terminate();
    device->release();
}

extern "C" void *usb_hid_attach(const usb_hid_node *node, const usb_hid_interface *interface, const uint8_t *bytes, uint32_t length)
{
    OSDictionary *match = IOService::serviceMatching("IOHIDResource");
    IOService *resource = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
    SurfaceUsbHid *device = resource ? new SurfaceUsbHid : nullptr;
    bool attached = false, started = false;
    if (device && device->init() && device->describe(node, interface, bytes, length)) {
        attached = device->attach(resource);
        started = attached && device->start(resource);
    }
    IOLog("Surface input: %04x:%04x \"%s\" interface %u: resource=%u attached=%u started=%u\n", node->vendor, node->product, node->name,
          interface->number, unsigned(resource != nullptr), unsigned(attached), unsigned(started));
    if (!started && device) {
        if (attached) device->detach(resource);
        OSSafeReleaseNULL(device);
    }
    OSSafeReleaseNULL(resource);
    OSSafeReleaseNULL(match);
    if (device) ++gAttached;
    return device;
}

extern "C" void usb_hid_input(void *client, const uint8_t *bytes, uint32_t length)
{
    const IOReturn result = static_cast<SurfaceUsbHid *>(client)->submit(bytes, length);
    // The first few reports only, by length and result: a report's bytes can be keystrokes and are not logged.
    if (gFirstReports < 4) {
        ++gFirstReports;
        IOLog("Surface input: report %u, %u bytes, result=%x\n", gFirstReports, length, unsigned(result));
    }
}

extern "C" void usb_hid_detach(void *client)
{
    IOLockLock(gOutputLock);
    if (gOutput.client == client) gOutput.client = nullptr;
    IOLockUnlock(gOutputLock);
    SurfaceUsbHid *device = static_cast<SurfaceUsbHid *>(client);
    device->terminate();
    device->release();
    --gAttached;
}

extern "C" void usb_hid_log(const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    IOLog("Surface input: %s: %x %x %x %x\n", what, a, b, c, d);
}

extern "C" int usb_hid_lanes(int on, uint32_t other_way)
{
    if (!on) {
        surface_usb3_stop(gIndex);
        IOLog("Surface USB3: port %u: the lanes are down\n", gIndex);
        return 0;
    }
    if (!other_way) gLanesWay = surface_usb3_orientation(gIndex);
    const unsigned reversed = gLanesWay ^ (other_way & 1u);
    const int step = surface_usb3_start(gIndex, reversed);
    IOLog("Surface USB3: port %u, orientation %u, for what was plugged in: %s (%d)\n", gIndex, reversed, step ? "PHY not ready" : "PHY ready", step);
    if (step) surface_usb3_describe(gIndex, "not ready");
    return step;
}

// 0 done or under way, 1 not 0 or 1, 2 the port's thread does not run.
extern "C" int surface_usb_apple_set(int on)
{
    if (on != 0 && on != 1) return 1;
    if (gState != 1 || !gUsbState) return 2;
    __atomic_store_n(&gAppleWanted, on, __ATOMIC_RELEASE);
    return 0;
}
// 1: the port is about to go to macOS's driver (by itself, or asked for and not done yet).
extern "C" int surface_usb_apple_due(void) { return gAppleByItself || (!gAppleOn && __atomic_load_n(&gAppleWanted, __ATOMIC_ACQUIRE)); }
// 1 macOS's driver has the port, 0 this port's own; negative: why macOS's did not start the last time it was asked.
extern "C" int surface_usb_apple_now(void) { return gAppleOn ? 1 : gAppleWhy < 0 ? gAppleWhy : 0; }

extern "C" void surface_usb_input_report(void)
{
    surface_usb_disk_report();
    if (!gState || !gUsbState) return;
    if (gAppleOn) {
        surface_usb_apple_report();
        return;
    }
    IOLog("Surface input: state=%d devices=%u reports=%llu errors=%llu starts=%u port=%u transfers_failed=%llu\n", gState, gAttached,
          static_cast<unsigned long long>(gUsb.reports), static_cast<unsigned long long>(gUsb.errors), gUsb.starts, gUsb.root_port,
          static_cast<unsigned long long>(gUsb.controller.stats.transfer_failures));
    if (gUsb.fast_wanted || gUsb.fast_links || gUsb.fast_misses)
        IOLog("Surface input: fast lanes: wanted=%u up=%u links=%u without one=%u lost soon=%u\n", gUsb.fast_wanted, gUsb.lanes, gUsb.fast_links, gUsb.fast_misses,
              gUsb.fast_lost);
}

// ---- This port at rest for a sleep of the system (kern.surface_sleep_save=2 and up, SurfaceSave.cpp) -----------------------------------------------
// Only with nothing plugged in: the controller is stopped, both of its PHYs may suspend, and its two fast clocks go off (Linux's gcc-glymur.c:
// the core's and the one to memory). Its power domain and so its registers stay, and after the wake it runs on where it was. Called on
// the last core with interrupts masked; the thread above stands still meanwhile. While the clocks are off nothing may touch the registers.
namespace {
constexpr uint64_t kGcc = 0x00100000;
struct PortClocks { uint32_t core, bus; };
constexpr PortClocks kPortClocks[] = {{0x3f030, 0x3f00c}, {0xe2024, 0xe2004}};
constexpr uint32_t kUsb2Phy = 0xc200, kUsb3Phy = 0xc2c0, kUsb2Suspend = 1u << 6, kUsb3Suspend = 1u << 17;
volatile uint32_t *gPortClocks;
struct PortNap { int why; uint32_t usb2, usb3; unsigned us; bool down; } gPortNap;
bool branch(uint32_t offset, bool on)
{
    volatile uint32_t *at = gPortClocks + (offset & 0xfff) / 4;
    *at = on ? *at | 1u : *at & ~1u;
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned n = 0; n < 200; ++n) {
        if (((*at >> 31) == 0) == on) return true;
        IODelay(5);
    }
    return false;
}
}
extern "C" int surface_usb_port_rest_ready(void)
{
    if (gPortClocks) return 0;
    if (gState != 1 || gIndex > 1) return -1;
    IODeviceMemory *memory = IODeviceMemory::withRange(kGcc + (kPortClocks[gIndex].core & ~0xfffu), 0x1000);
    IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    if (!map) return -1;
    gPortClocks = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    return 0;
}
// 0 done, -1 not running or not made ready, -2 something is plugged in, -3 it did not stop, -4 a clock did not come back (told; tried twice),
// -5 macOS's own driver has the port.
extern "C" int surface_usb_port_rest(int rest)
{
    PortNap &n = gPortNap;
    if (rest) {
        n.down = false;
        // Build 02de268: the start under test sets its level before this port's controller runs, so "made ready" failed (-1) and the
        // port was left on at every sleep of that start. It is made ready here if it was not.
        if (!gPortClocks) (void)surface_usb_port_rest_ready();
        // macOS's own driver has the port: its controller keeps its clocks, and what it does at a sleep is its own (not tried yet).
        if (gAppleOn || __atomic_load_n(&gAppleWanted, __ATOMIC_ACQUIRE)) return n.why = -5;
        if (gState != 1 || !gUsbState || !gPortClocks || !gUsb.running) return n.why = -1;
        if (gAttached || gUsb.root_port || gUsb.lanes) return n.why = -2;
        struct xhci &x = gUsb.controller;
        xhci_stop(&x);
        if (xhci_running(&x)) return n.why = -3;
        const uintptr_t base = gRegisters->getVirtualAddress();
        n.usb2 = xhci_rd32(base + kUsb2Phy);
        n.usb3 = xhci_rd32(base + kUsb3Phy);
        xhci_wr32(base + kUsb2Phy, n.usb2 | kUsb2Suspend);
        xhci_wr32(base + kUsb3Phy, n.usb3 | kUsb3Suspend);
        (void)xhci_rd32(base + kUsb3Phy);
        IODelay(50);
        (void)branch(kPortClocks[gIndex].bus, false);
        (void)branch(kPortClocks[gIndex].core, false);
        n.down = true;
        return n.why = 0;
    }
    if (!n.down) return 0;
    n.down = false;
    const bool core = branch(kPortClocks[gIndex].core, true) || branch(kPortClocks[gIndex].core, true);
    const bool bus = branch(kPortClocks[gIndex].bus, true) || branch(kPortClocks[gIndex].bus, true);
    if (!core || !bus) {                                     // its registers must not be touched: the port is given up until the next start
        gState = -9;
        return n.why = -4;
    }
    const uintptr_t base = gRegisters->getVirtualAddress();
    xhci_wr32(base + kUsb2Phy, n.usb2);
    xhci_wr32(base + kUsb3Phy, n.usb3);
    struct xhci &x = gUsb.controller;
    xhci_wr32(x.op, xhci_rd32(x.op) | 1u);
    return 0;
}
extern "C" void surface_usb_port_rest_report(void)
{
    IOLog("Surface save: the other USB port: %s (%d)\n", gPortNap.why == -4 ? "ITS CLOCKS DID NOT COME BACK" : gPortNap.why == -5 ? "left on, macOS's own driver has it" : gPortNap.why ? "left on" : "rested and runs again", gPortNap.why);
}

extern "C" void surface_usb_input_probe(void)
{
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("surface-usb-input", &enabled, sizeof(enabled)) || enabled != 1) return;
    if (surfaceSwitch("ulog") == 1) {                       // the port sends the log to another computer (package/yoga-cdc)
        IOLog("Surface input: the second port is the log's, no USB mouse or keyboard\n");
        return;
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else gState = -7;
}
