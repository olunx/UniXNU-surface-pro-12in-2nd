// SPDX-License-Identifier: BSD-2-Clause-Patent
// The battery as macOS reads it: an IOPMPowerSource with the values the Surface controller gives (surface_sam.c). powerd finds every
// such service; the menu bar and System Settings follow from it. The keys are those UniXNU-sheng's ShengBattery.cpp sets for the same
// system. Nothing here controls charging: that stays with the controller's firmware.
#include "SurfaceInput.h"
#include "surface_sam.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void surface_battery_static_init(void) __asm__("__GLOBAL__sub_I_SurfaceBattery.cpp");

class SurfaceBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(SurfaceBattery)
    bool published = false;
    int lastExternal = -1;
    void number(const char *key, int64_t value)
    {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        OSNumber *n = OSNumber::withNumber(static_cast<unsigned long long>(value), 32);
        if (symbol && n) setPSProperty(symbol, n);
        OSSafeReleaseNULL(n);
        OSSafeReleaseNULL(symbol);
    }
    void flag(const char *key, bool value)
    {
        const OSSymbol *symbol = OSSymbol::withCString(key);
        if (symbol) setPSProperty(symbol, value ? kOSBooleanTrue : kOSBooleanFalse);
        OSSafeReleaseNULL(symbol);
    }
public:
    void update(const sam_battery &b)
    {
        const bool charging = b.state >> 1 & 1u, known = b.voltage && b.voltage != ~0u && b.full && b.full != ~0u && b.remaining != ~0u;
        if (!b.present || !known) return;
        const uint32_t percent = b.remaining >= b.full ? 100u : static_cast<uint32_t>((uint64_t(b.remaining) * 100u + b.full / 2u) / b.full);
        const auto charge = [&](uint32_t v) { return b.unit ? v : static_cast<uint32_t>(uint64_t(v) * 1000u / b.voltage); };        // mWh to mAh
        const uint32_t rate = b.rate == ~0u ? 0 : charge(b.rate);
        const int current = charging ? int(rate) : -int(rate);
        setBatteryInstalled(true);
        setExternalConnected(b.external);
        setExternalChargeCapable(b.external);
        flag("AppleRawExternalConnected", b.external);
        setIsCharging(charging && percent < 100);
        flag("FullyCharged", b.external && percent >= 100);
        setAtWarnLevel(!b.external && percent <= 10);
        setAtCriticalLevel(!b.external && percent <= 5);
        setCurrentCapacity(percent);
        setMaxCapacity(100);
        setVoltage(b.voltage);
        setAmperage(current);
        if (b.cycles && b.cycles < 10000) setCycleCount(b.cycles);
        uint32_t minutes = 0xffff;
        if (b.rate && b.rate != ~0u) {
            const uint64_t left = charging ? (b.full > b.remaining ? b.full - b.remaining : 0) : b.remaining;
            const uint64_t m = left * 60u / b.rate;
            if (m < 6000 && (charging || !b.external)) minutes = static_cast<uint32_t>(m);
        }
        setTimeRemaining(int(minutes));
        setAdapterInfo(b.external ? 1 : 0);
        number("PermanentFailureStatus", 0);
        number("InstantAmperage", current);
        number("AppleRawCurrentCapacity", charge(b.remaining));
        number("AppleRawMaxCapacity", charge(b.full));
        number("NominalChargeCapacity", charge(b.full));
        if (b.design && b.design != ~0u) number("DesignCapacity", charge(b.design));
        // The kernel takes external power for connected until it is told.
        if (lastExternal != int(b.external)) {
            lastExternal = int(b.external);
            if (IOPMrootDomain *root = IOService::getPMRootDomain())
                root->receivePowerNotification(b.external ? (kIOPMSetACAdaptorConnected | kIOPMSetValue) : kIOPMSetACAdaptorConnected);
        }
        if (!published) {                                   // the properties are in place before anyone finds the service
            published = true;
            registerService();
            IOLog("Surface battery: published, %u%% of %u (new %u), external=%u\n", percent, b.full, b.design, b.external);
        }
        updateStatus();
    }
};
OSDefineMetaClassAndStructors(SurfaceBattery, IOPMPowerSource)

// The newest reading, for the sleep driver's line on what a sleep cost. Returns how many readings there have been.
static volatile uint32_t gReadings, gReading[4];
extern "C" uint32_t surface_battery_reading(uint32_t out[4])
{
    if (out) for (unsigned i = 0; i < 4; ++i) out[i] = gReading[i];
    return gReadings;
}

extern "C" void surface_battery_update(const sam_battery *b)
{
    if (b->full && b->full != ~0u && b->remaining != ~0u) {
        gReading[0] = b->remaining; gReading[1] = b->full; gReading[2] = b->external; gReading[3] = b->unit;
        gReadings = gReadings + 1;
    }
    static SurfaceBattery *battery;
    static bool failed;
    if (failed) return;
    if (!battery) {
        void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if (handle) surface_battery_static_init();
        const bool ready = handle && OSMetaClass::postModLoad(handle) == kOSReturnSuccess;
        battery = ready ? new SurfaceBattery : nullptr;
        if (!battery || !battery->init() || !battery->attach(IOService::getPlatform())) {
            IOLog("Surface battery: not published (class=%u)\n", unsigned(ready));
            failed = true;
            return;
        }
    }
    battery->update(*b);
}
