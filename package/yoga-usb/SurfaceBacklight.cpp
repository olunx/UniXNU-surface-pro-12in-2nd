// SPDX-License-Identifier: BSD-2-Clause-Patent
// Panel brightness for the Surface Pro 12-inch 2nd Edition (switch surface-backlight, or backlight in surface-on):
//   1  look: the power chip's pulse-width output as the firmware left it, in one log line. Nothing is written.
//   2  and set it: sysctl kern.surface_brightness (0 to 100, changing needs root; surface_backlight_ctl.c).
//   3  and for macOS: a service CoreBrightness takes for the built-in display's backlight, so the slider and the keys work.
// The output and the bus are in surface_backlight.c (host test tests/surface-backlight.c). The clock, divider, resolution and switches the
// firmware set are kept; a brightness is the pulse width alone, never below a hundredth of the range, so the panel does not go dark here.
// A request to turn the light off (macOS sends one when the display sleeps) is answered with the least brightness and counted; since
// round 84 the sleep driver is told as well, which puts the panel's light out by its pin and on again at the next brightness
// (SurfaceSleep.cpp, surface_sleep_light; where that driver does not run nothing more happens).
//
// What macOS needs of the service is taken from UniXNU-sheng's package/AppleARMBacklight.cpp (BSD-2-Clause-Patent), which found it on its
// own board: CoreBrightness looks for backlight-control = true and takes the service for the built-in display's only if it conforms to
// AppleARMBacklight, a class of AppleARMPlatform that is in this kernel without a device; the sandbox decides who may set the brightness
// keys by the same class name. So the service's getMetaClass answers that class once it is published. Publishing backlight-control
// without the conformance stopped the screen there, so neither is published if the class is not found. The processes that set the keys are
// named by NativeSandboxGrantProcess (the framework's patches/xnu/zzwb-native-sandbox-grant-set-properties.patch). The luminances are a
// scale for the slider, not measurements: 400 nits stands for the whole pulse width, which is what the panel is sold as.
#include "SurfaceSwitch.h"
#include "surface_backlight.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" {
void surface_backlight_static_init(void) __asm__("__GLOBAL__sub_I_SurfaceBacklight.cpp");
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
void surface_backlight_probe(void);
int surface_backlight_get(void);
int surface_backlight_ask(int percent);
void surface_backlight_resized(void);                       // the display driver (scripts/build-yoga-display.py): a size has just been chosen
void surface_sleep_light(int on);                           // SurfaceSleep.cpp: the panel's light by its pin
uint32_t surface_sleep_display_dark(void);                  // and whether it is out for the display's own sleep
}

namespace {
// Linux glymur.dtsi: arbiter@c400000 (core, chnl_map, obsrvr, chnls) and its spmi@c426000 (chnl_owner). The observer window is this
// side's part of it.
constexpr uint64_t kWindows[SURFACE_SPMI_WINDOWS][2] = {
    {0x0c400000, 0x1000}, {0x0c403000, 0x8000}, {0x0c42a000, 0x8000}, {0x0c4c0000, 0x40000}, {0x0c900000, 0x400000}};
constexpr uint32_t kTopNits = 400, kMiddleNits = 126;
// The slider's seventeen equally spaced positions as signed 16.16 nits: from 4 to 400, each 100^(1/16) times the one before.
const int32_t kPositions[17] = {
    0x00040000, 0x00055587, 0x00071cf5, 0x00097c49, 0x000ca62c, 0x0010de2c, 0x00167e60, 0x001dfeeb, 0x00280000,
    0x00355742, 0x00472195, 0x005edade, 0x007e7db9, 0x00a8adb9, 0x00e0efc0, 0x012bf52b, 0x01900000};
enum Asker : uint32_t { Terminal, System };
const char *const kAskers[] = {"sysctl", "macOS"};

volatile uint32_t *gAt[SURFACE_SPMI_WINDOWS];
surface_spmi gBus;
surface_backlight gLight;                                   // after the look: the worker's alone, but for most and least, which stay
IOLock *gLock;
uint64_t gPending;                                          // under gLock: bit 63 until taken, the asker above the pulse width
unsigned gLevel;
volatile uint32_t gReady, gShown, gDark, gAsked, gStayed;
volatile uint64_t gResized;                                 // when a size was chosen last, ms

uint32_t windowRead(void *, unsigned window, uint32_t offset) { return gAt[window][offset / 4]; }
void windowWrite(void *, unsigned window, uint32_t offset, uint32_t value)
{
    gAt[window][offset / 4] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint64_t microseconds(void *)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}

bool openWindows()
{
    for (unsigned n = 0; n < SURFACE_SPMI_WINDOWS; ++n) {
        IODeviceMemory *memory = IODeviceMemory::withRange(kWindows[n][0], kWindows[n][1]);
        IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;     // registers, read and written whole
        if (memory) memory->release();
        uint32_t value = 0;
        uint64_t esr = 0;
        gAt[n] = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
        if (!gAt[n] || !yoga_safe_mmio_rd32(gAt[n], &value, &esr)) {
            IOLog("Surface backlight: %llx does not answer (%llx)\n", kWindows[n][0], esr);
            return false;
        }
    }
    return true;
}

// The display's own sleep, the rest of it (2027-01-01). Build 41acc4f, the owner: with `pmset displaysleepnow` the built-in screen only went
// dimmer and its picture stayed, though the pin had been set low: most likely the pin does not put this panel's light out and what he saw is the least
// brightness. So while the display sleeps the pulse goes to nothing and the picture to black, and both come back with the light. The picture
// is macOS's last one, kept in ordinary memory. What macOS has drawn by then stays: its pixels are never all zero (the fourth byte is ff),
// so a word that is still zero is one of these, and gets what was there.
struct Panel { uint32_t *kept; volatile uint32_t *screen; IOMemoryMap *map; uint64_t bytes; bool out, pulse; } gPanel;
void panelOut()
{
    Panel &p = gPanel;
    PE_Video v = {};
    p.out = true;
    p.pulse = surface_backlight_out(&gLight) == SURFACE_BACKLIGHT_OK;
    if (!PE_current_console(&v) && v.v_baseAddr && !(v.v_baseAddr & 4095) && v.v_depth == 32 && v.v_rowBytes >= v.v_width * 4 && v.v_height && v.v_height <= 8192 && v.v_rowBytes <= 32768) {
        p.bytes = (static_cast<uint64_t>(v.v_rowBytes) * v.v_height + 4095) & ~4095ull;
        IODeviceMemory *memory = IODeviceMemory::withRange(v.v_baseAddr, p.bytes);
        p.map = memory ? memory->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
        if (memory) memory->release();
        p.screen = p.map ? reinterpret_cast<volatile uint32_t *>(p.map->getVirtualAddress()) : nullptr;
        p.kept = p.screen ? static_cast<uint32_t *>(IOMallocData(p.bytes)) : nullptr;
    }
    if (p.kept) {
        memcpy(p.kept, const_cast<const uint32_t *>(p.screen), p.bytes);
        bzero(const_cast<uint32_t *>(p.screen), p.bytes);
        __asm__ volatile("dsb sy" ::: "memory");
    }
    static uint32_t told;
    if (++told <= 4) IOLog("Surface backlight: the display sleeps: the panel's pulse %s, its picture %s (%u times)\n", p.pulse ? "off" : "NOT off", p.kept ? "black" : "left as it is", told);
}
void panelBack()
{
    Panel &p = gPanel;
    bool drawn = false;
    if (p.kept) {
        for (uint64_t at = 0; at < p.bytes / 4 && !drawn; at += 509) drawn = p.screen[at] != 0;                   // a prime: every column and row is met
        if (!drawn) memcpy(const_cast<uint32_t *>(p.screen), p.kept, p.bytes);
        else for (uint64_t at = 0; at < p.bytes / 4; ++at) if (!p.screen[at]) p.screen[at] = p.kept[at];
        __asm__ volatile("dsb sy" ::: "memory");
        IOFreeData(p.kept, p.bytes);
    }
    if (p.map) p.map->release();
    const int lit = surface_backlight_set(&gLight, gLight.value);
    static uint32_t told;
    if (++told <= 4) IOLog("Surface backlight: the display is awake: the panel's picture %s, its pulse %u of %u (%d) (%u times)\n", !p.kept ? "was left as it is" : drawn ? "is a new one of macOS's" : "is back",
                           gLight.value, gLight.most, lit, told);
    p = Panel{};
}

void ask(uint32_t width, Asker who)
{
    IOLockLock(gLock);
    gPending = 1ull << 63 | uint64_t(who) << 16 | (width & 0xffff);
    IOLockWakeup(gLock, &gPending, true);
    IOLockUnlock(gLock);
}
}  // namespace

class SurfaceBacklight : public IOService {
    OSDeclareDefaultStructors(SurfaceBacklight)
public:
    static inline const OSMetaClass *gApple = nullptr;
    static inline bool gAsApple = false;

    void state(uint32_t width)
    {
        OSDictionary *brightness = OSDictionary::withCapacity(3), *milli = OSDictionary::withCapacity(3), *parameters = OSDictionary::withCapacity(2);
        OSNumber *low = OSNumber::withNumber(0ULL, 32), *high = OSNumber::withNumber(gLight.most, 32), *now = OSNumber::withNumber(width, 32);
        OSNumber *lowMilli = OSNumber::withNumber(surface_backlight_millinits(&gLight, gLight.least, kTopNits), 32);
        OSNumber *highMilli = OSNumber::withNumber(kTopNits * 1000ULL, 32), *nowMilli = OSNumber::withNumber(surface_backlight_millinits(&gLight, width, kTopNits), 32);
        if (brightness && milli && parameters && low && high && now && lowMilli && highMilli && nowMilli) {
            brightness->setObject("min", low); brightness->setObject("max", high); brightness->setObject("value", now);
            milli->setObject("min", lowMilli); milli->setObject("max", highMilli); milli->setObject("value", nowMilli);
            parameters->setObject("brightness", brightness);
            parameters->setObject("BrightnessMilliNits", milli);
            setProperty("IODisplayParameters", parameters);
        }
        OSSafeReleaseNULL(low); OSSafeReleaseNULL(high); OSSafeReleaseNULL(now); OSSafeReleaseNULL(lowMilli); OSSafeReleaseNULL(highMilli);
        OSSafeReleaseNULL(nowMilli); OSSafeReleaseNULL(brightness); OSSafeReleaseNULL(milli); OSSafeReleaseNULL(parameters);
    }

    // CoreBrightness wants the slider's table and the product's luminances, each in the form it reads them in (sheng's notes): the table and
    // LmaxProduct as 16.16 data, LminProduct and LmidProduct as plain numbers, and the calibration dictionary as 16.16 numbers.
    void scale()
    {
        if (OSData *table = OSData::withBytes(kPositions, sizeof(kPositions))) {
            setProperty("backlight-marketing-table", table);
            table->release();
        }
        if (OSData *top = OSData::withBytes(&kPositions[16], sizeof(kPositions[16]))) {
            setProperty("LmaxProduct", top);
            top->release();
        }
        const struct { const char *key; uint32_t value; } products[] = {{"LminProduct", uint32_t(kPositions[0] >> 16)}, {"LmidProduct", kMiddleNits}};
        for (const auto &product : products) {
            if (OSNumber *n = OSNumber::withNumber(product.value, 32)) {
                setProperty(product.key, n);
                n->release();
            }
        }
        OSDictionary *calibration = OSDictionary::withCapacity(6);
        if (!calibration) return;
        const struct { const char *key; int32_t value; } fields[] = {
            {"lMinProduct", kPositions[0]}, {"lMidProduct", kPositions[12]}, {"lMaxProduct", kPositions[16]},
            {"lMinPanel", kPositions[0]}, {"lMidPanel", kPositions[12]}, {"lMaxPanel", kPositions[16]}};
        for (const auto &field : fields) {
            if (OSNumber *n = OSNumber::withNumber(uint32_t(field.value), 32)) {
                calibration->setObject(field.key, n);
                n->release();
            }
        }
        setProperty("backlight-calibration-parameters", calibration);
        calibration->release();
    }

    bool present(uint32_t width)
    {
        const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
        gApple = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
        OSSafeReleaseNULL(name);
        if (!gApple) return false;
        __atomic_store_n(&gAsApple, true, __ATOMIC_RELEASE);
        setProperty("NativeSandboxGrantProcess", "backboardd,WindowServer,corebrightnessd");
        setProperty("backlight-control", true);
        // macOS's BrightnessControl refuses to write to an AppleARMBacklight without this one non-zero byte (sheng's note).
        const uint8_t force = 1;
        if (OSData *data = OSData::withBytes(&force, sizeof(force))) {
            setProperty("force-brightness-control", data);
            data->release();
        }
        scale();
        state(width);
        registerService();
        return true;
    }

    // macOS 27 sends luminance as signed 16.16 nits and fades by itself; older systems send a level with a fade period, which is not
    // followed: the level is set at once. Never waits: the worker thread does the transfer.
    IOReturn setProperties(OSObject *properties) override
    {
        OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
        if (!dictionary) return kIOReturnBadArgument;
        uint32_t width;
        if (OSNumber *nits = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits"))) {
            const int32_t wanted = int32_t(nits->unsigned32BitValue());
            if (wanted <= 0) __atomic_add_fetch(&gDark, 1, __ATOMIC_RELAXED);
            surface_sleep_light(wanted > 0);
            width = surface_backlight_for_nits(&gLight, wanted, kTopNits);
        } else if (OSNumber *level = OSDynamicCast(OSNumber, dictionary->getObject("brightness"))) {
            const int32_t wanted = int32_t(level->unsigned32BitValue());
            if (wanted <= 0) __atomic_add_fetch(&gDark, 1, __ATOMIC_RELAXED);
            surface_sleep_light(wanted > 0);
            width = wanted < int32_t(gLight.least) ? gLight.least : wanted > int32_t(gLight.most) ? gLight.most : uint32_t(wanted);
        } else {
            return kIOReturnSuccess;
        }
        const uint32_t set = __atomic_load_n(&gShown, __ATOMIC_ACQUIRE);
        if (surface_backlight_stays(&gLight, width, set, __atomic_load_n(&gResized, __ATOMIC_ACQUIRE), microseconds(nullptr) / 1000)) {
            if (__atomic_add_fetch(&gStayed, 1, __ATOMIC_RELAXED) <= 8) IOLog("Surface backlight: full brightness asked for by a change of size: stays at %u of %u\n", set, gLight.most);
            width = set;
        }
        ask(width, System);
        state(width);
        return kIOReturnSuccess;
    }
};

// OSDefineMetaClassAndStructors(SurfaceBacklight, IOService), but for getMetaClass.
SurfaceBacklight::MetaClass SurfaceBacklight::gMetaClass;
const OSMetaClass * const SurfaceBacklight::metaClass = &SurfaceBacklight::gMetaClass;
const OSMetaClass * const SurfaceBacklight::superClass = &IOService::gMetaClass;
SurfaceBacklight::SurfaceBacklight(const OSMetaClass *meta) : IOService(meta) {}
SurfaceBacklight::~SurfaceBacklight() {}
const OSMetaClass *SurfaceBacklight::getMetaClass() const
{
    return __atomic_load_n(&gAsApple, __ATOMIC_ACQUIRE) && gApple ? gApple : &gMetaClass;
}
OSMetaClassConstructorInit(SurfaceBacklight, IOService, )
OSDefineDefaultStructors(SurfaceBacklight, IOService)

namespace {
// The service is never freed: once it answers for another class, nothing may take it for its own again.
void publish()
{
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (handle) surface_backlight_static_init();
    const bool ready = handle && OSMetaClass::postModLoad(handle) == kOSReturnSuccess;
    SurfaceBacklight *service = ready ? new SurfaceBacklight : nullptr;
    if (!service || !service->init() || !service->attach(IOService::getPlatform())) {
        IOLog("Surface backlight: no service for macOS (class=%u)\n", unsigned(ready));
        return;
    }
    const bool taken = service->present(gLight.value);
    IOLog("Surface backlight: %s\n", taken ? "published for macOS" : "macOS's backlight class is not in this kernel: the sysctl only");
}

void body(void *, wait_result_t)
{
    if (!openWindows()) thread_terminate(current_thread());
    gBus.io = {windowRead, windowWrite, microseconds, nullptr};
    const int bus = surface_spmi_open(&gBus);
    const int looked = bus ? bus : surface_backlight_look(&gLight, &gBus);
    IOLog("Surface backlight: arbiter %x, %u channels; output on channel %d (owner %d): kind %x, %u bits, clock %u Hz, period %u ns, width %u of %u, "
          "switches %x; pin on channel %d: mode %x, source %x; %s (%d, status %x)\n",
          gBus.version, gBus.count, gLight.channel, gLight.owner, gLight.kind, gLight.bits, gLight.clock_hz, gLight.period_ns, gLight.found,
          gLight.most, gLight.control, gLight.pin, gLight.pin_mode, gLight.pin_source, looked ? "left alone" : "can be set", looked, gBus.status);
    if (looked || gLevel < 2) thread_terminate(current_thread());
    __atomic_store_n(&gShown, gLight.value, __ATOMIC_RELEASE);
    __atomic_store_n(&gReady, 1u, __ATOMIC_RELEASE);
    if (gLevel >= 3) publish();
    for (;;) {
        IOLockLock(gLock);
        while (!(gPending >> 63) && !gPanel.out) IOLockSleep(gLock, &gPending, THREAD_UNINT);
        const uint64_t taken = gPending;
        gPending = 0;
        IOLockUnlock(gLock);
        if (gPanel.out && !surface_sleep_display_dark()) panelBack();      // whoever put the light on again: macOS, a key, a wake of the system
        if (!(taken >> 63)) {                                   // dark, and nothing asked: looked at ten times a second
            IOSleep(100);
            continue;
        }
        // Dark already: macOS's requests on the way (its light would be on again before a brightness above nothing) light nothing.
        const int result = gPanel.out ? SURFACE_BACKLIGHT_OK : surface_backlight_set(&gLight, uint32_t(taken & 0xffff));
        __atomic_store_n(&gShown, gLight.value, __ATOMIC_RELEASE);
        const uint32_t n = __atomic_add_fetch(&gAsked, 1, __ATOMIC_RELAXED);
        if (n <= 8 || !(n & (n - 1)) || (result && (gLight.failures <= 8 || !(gLight.failures & (gLight.failures - 1)))))
            IOLog("Surface backlight: request %u, by %s: width %u, now %u of %u, result %d (status %x); set %u, failed %u, asked to go dark %u\n", n,
                  kAskers[taken >> 16 & 1], unsigned(taken & 0xffff), gLight.value, gLight.most, result, gBus.status, gLight.sets, gLight.failures,
                  __atomic_load_n(&gDark, __ATOMIC_RELAXED));
        // macOS asks for nothing (surface_sleep_light has noted it before this request) or for another brightness while it is dark.
        if (!gPanel.out && surface_sleep_display_dark()) panelOut();
    }
}
}  // namespace

extern "C" int surface_backlight_get(void)
{
    if (!__atomic_load_n(&gReady, __ATOMIC_ACQUIRE)) return -1;
    surface_backlight now = {};                             // most and least do not change; the width is the one last set
    now.most = gLight.most;
    now.least = gLight.least;
    now.value = uint16_t(__atomic_load_n(&gShown, __ATOMIC_ACQUIRE));
    return int(surface_backlight_percent(&now));
}

extern "C" int surface_backlight_ask(int percent)
{
    if (!__atomic_load_n(&gReady, __ATOMIC_ACQUIRE)) return 1;
    ask(surface_backlight_for_percent(&gLight, percent < 0 ? 0u : uint32_t(percent)), Terminal);
    return 0;
}

extern "C" void surface_backlight_resized(void) { __atomic_store_n(&gResized, microseconds(nullptr) / 1000, __ATOMIC_RELEASE); }

extern "C" void surface_backlight_probe(void)
{
    gLevel = surfaceSwitch("backlight", 3);                 // on since round 58: slider and keys worked on the device (owner, 2026-12-22, build 81d2cbc)
    if (!gLevel || !(gLock = IOLockAlloc())) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
