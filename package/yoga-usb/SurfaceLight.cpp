// SPDX-License-Identifier: BSD-2-Clause-Patent
// The light sensor for macOS (Surface Pro 12-inch 2nd Edition), 2026-12-29, switch sens. macOS's own brightness program (CoreBrightness) looks
// for an input service of Apple's kind "ambient light sensor" and turns the panel's light up and down by what it says, by its own curve and by
// what the user has set at which light; its switch is "Automatically adjust brightness" in System Settings, Displays. This is that service: a class
// on top of IOHIDFamily's IOHIDEventService that passes on the values SurfaceSensorData.h takes from the audio processor. It exists from the first
// value on, so in a start without the sensors macOS has none, as before.
//
// The way is that of yzddmr6/onepluspad-2pro-macos (Sm8750Sensors.cpp, Sm8750AlsService, BSD-2-Clause-Patent, running on its device). Compiled
// against Apple's public headers of the family and bound to the one in the system's own collection by scripts/build-yoga-display.py, as
// SurfaceUsbInput.cpp is. No colour is given: the sensor's colours are not calibrated here, and with wrong ones "True Tone" would tint the picture.
#include <stdint.h>
extern "C" {
void surface_light_set(uint32_t millilux);
int surface_light_get(void);
}
static volatile int gMillilux = -1;
static void note(uint32_t millilux) { __atomic_store_n(&gMillilux, static_cast<int>(millilux > 0x7fffffffu ? 0x7fffffffu : millilux), __ATOMIC_RELAXED); }
int surface_light_get(void) { return __atomic_load_n(&gMillilux, __ATOMIC_RELAXED); }
#if SURFACE_LIGHT_NONE                                      // the service did not build (scripts/build-yoga-display.py): the value for sysctl alone
void surface_light_set(uint32_t millilux) { note(millilux); }
#else
#include <IOKit/IOService.h>
// Of the family's event class only what is used here: its own header asks for one more that Apple does not publish with the family
// (IOKit/hid/IOHIDEventTypes.h). This guard is that header's, so the service's header does not take it in.
#define _IOKIT_IOHIDEVENT_H
class IOHIDEvent : public OSObject {
public:
    static IOHIDEvent *ambientLightSensorEvent(UInt64 timeStamp, UInt32 level, UInt32 channel0 = 0, UInt32 channel1 = 0, UInt32 channel2 = 0, UInt32 channel3 = 0,
                                               IOOptionBits options = 0);
};
enum { kLightEvent = 12 };                                  // kIOHIDEventTypeAmbientLightSensor
#include <IOKit/hid/IOHIDEventService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
void surface_light_static_init(void) __asm__("__GLOBAL__sub_I_SurfaceLight.cpp");
}

// The instance size of the class in the collection (abi/26C91/hid-event-26C91.json), which this one extends.
static_assert(sizeof(IOHIDEventService) == 0xc8, "IOHIDEventService's size in this build of IOHIDFamily");

class SurfaceLight : public IOHIDEventService {
    OSDeclareDefaultStructors(SurfaceLight)
    IOWorkLoop *loop = nullptr;
    OSString *way = nullptr, *maker = nullptr, *name = nullptr;
    OSArray *pairs = nullptr;
    uint32_t lux = 0;

    // Apple's own page for its built-in sensors, and the light sensor on it (kHIDPage_AppleVendor, kHIDUsage_AppleVendor_AmbientLightSensor's).
    static constexpr uint32_t kPage = 0xff00, kUsage = 4;

    IOHIDEvent *event() const { return IOHIDEvent::ambientLightSensorEvent(mach_absolute_time(), lux); }

    static IOReturn take(OSObject *owner, void *value, void *, void *, void *)
    {
        SurfaceLight *self = static_cast<SurfaceLight *>(owner);
        if (self->isInactive()) return kIOReturnOffline;
        self->lux = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(value));
        self->setProperty("CurrentLuxValue", self->lux, 32);
        if (IOHIDEvent *e = self->event()) {
            self->dispatchEvent(e, 0);
            e->release();
        }
        return kIOReturnSuccess;
    }
    static IOReturn hand(OSObject *owner, void *out, void *, void *, void *)
    {
        *static_cast<IOHIDEvent **>(out) = static_cast<SurfaceLight *>(owner)->event();
        return kIOReturnSuccess;
    }
    IOHIDEvent *present()
    {
        IOHIDEvent *e = nullptr;
        if (loop) loop->runAction(&SurfaceLight::hand, this, &e);
        return e;
    }

protected:
    void free() override
    {
        OSSafeReleaseNULL(pairs);
        OSSafeReleaseNULL(name);
        OSSafeReleaseNULL(maker);
        OSSafeReleaseNULL(way);
        OSSafeReleaseNULL(loop);
        IOHIDEventService::free();
    }
    bool handleStart(IOService *provider) override
    {
        return IOHIDEventService::handleStart(provider) && setProperty("HIDServiceSupport", true) && setProperty("Built-In", true) && setProperty("CurrentLuxValue", lux, 32);
    }
    OSString *getTransport() override { return way; }
    OSString *getManufacturer() override { return maker; }
    OSString *getProduct() override { return name; }
    OSArray *getDeviceUsagePairs() override { return pairs; }
    UInt32 getPrimaryUsagePage() override { return kPage; }
    UInt32 getPrimaryUsage() override { return kUsage; }
    IOHIDEvent *copyMatchingEvent(OSDictionary *) override { return present(); }

public:
    using IOHIDEventService::copyEvent;
    bool make(uint32_t first)
    {
        if (!init()) return false;
        lux = first;
        loop = IOWorkLoop::workLoop();
        way = OSString::withCString("SSC");                 // Qualcomm's name for the sensor part, as on the device this way is known to work on
        maker = OSString::withCString("ams OSRAM");
        name = OSString::withCString("Ambient Light Sensor");
        OSDictionary *pair = OSDictionary::withCapacity(2);
        OSNumber *page = OSNumber::withNumber(uint64_t(kPage), 32), *usage = OSNumber::withNumber(uint64_t(kUsage), 32);
        if (pair && page && usage && pair->setObject("DeviceUsagePage", page) && pair->setObject("DeviceUsage", usage)) {
            const OSObject *one = pair;
            pairs = OSArray::withObjects(&one, 1, 1);
        }
        OSSafeReleaseNULL(usage);
        OSSafeReleaseNULL(page);
        OSSafeReleaseNULL(pair);
        return loop && way && maker && name && pairs;
    }
    IOWorkLoop *getWorkLoop() const override { return loop; }
    IOHIDEvent *copyEvent(IOHIDEventType type, IOHIDEvent *, IOOptionBits) override { return type == kLightEvent ? present() : nullptr; }
    void pass(uint32_t value) { loop->runAction(&SurfaceLight::take, this, reinterpret_cast<void *>(uintptr_t(value))); }
};
OSDefineMetaClassAndStructors(SurfaceLight, IOHIDEventService)

namespace {
SurfaceLight *gLight;
bool gTried;

SurfaceLight *publish(uint32_t lux)
{
    const kern_return_t loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily");
    void *handle = loaded ? nullptr : OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (handle) surface_light_static_init();
    const bool ready = handle && OSMetaClass::postModLoad(handle) == kOSReturnSuccess;
    IOService *platform = IOService::getPlatform();
    SurfaceLight *service = ready ? new SurfaceLight : nullptr;
    const bool made = service && service->make(lux);
    const bool attached = made && service->attach(platform);
    const bool started = attached && service->start(platform);
    IOLog("Surface light: service for macOS's automatic brightness: %s (family %x, class %u, made %u, attached %u); %u lux\n", started ? "started" : "NOT started", unsigned(loaded),
          unsigned(ready), unsigned(made), unsigned(attached), lux);
    if (started) return service;
    if (attached) service->detach(platform);
    OSSafeReleaseNULL(service);
    return nullptr;
}
}  // namespace

// On the sound driver's thread, with every new value (about five a second at most).
extern "C" void surface_light_set(uint32_t millilux)
{
    note(millilux);
    const uint32_t lux = (millilux + 500) / 1000;
    static uint32_t passed;
    if (!gTried) {
        gTried = true;
        gLight = publish(lux);
        passed = lux;
    } else if (gLight && lux != passed) {
        gLight->pass(lux);
        passed = lux;
    }
}
#endif
