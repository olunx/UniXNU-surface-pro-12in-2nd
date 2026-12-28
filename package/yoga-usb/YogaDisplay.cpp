// SPDX-License-Identifier: BSD-2-Clause-Patent
// Board lifecycle for UniXNU GopFramebuffer on macOS 26C5035r.
// Based on UniXNU-sheng LegacyDisplayProbe.cpp, without the SM8550 DPU.
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <pexpert/pexpert.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
#include <sys/proc.h>
#include "SurfaceSwitch.h"
#include "SurfaceScale.h"

namespace {
IOService *pending;
bool initialized;
PE_Video panel;
unsigned offered, retired, copied, rejected, faults, clients, stage, lastHz;
unsigned opens, validated, invalidSurfaces, powerEvents, vsyncs, missed;
unsigned lastPower = UINT32_MAX;
unsigned gaveUp, blanks, blanksKept;
uint64_t lastFrame;
bool valid(const PE_Video &v) {
    return v.v_baseAddr && v.v_width && v.v_height && v.v_depth == 32 &&
           !v.v_rotate && v.v_width <= 16384 && v.v_height <= 16384 &&
           v.v_rowBytes >= 4 * v.v_width && v.v_rowBytes <= 131072 &&
           v.v_baseAddr <= UINT64_MAX - uint64_t(v.v_rowBytes) * v.v_height;
}
unsigned count(unsigned &counter) { return __atomic_add_fetch(&counter, 1u, __ATOMIC_RELAXED); }
unsigned sample(const unsigned &counter) { return __atomic_load_n(&counter, __ATOMIC_RELAXED); }

// The OS profile describes the panel of Mac17,11, which has a camera housing in it: macOS makes the menu bar as tall as that and draws a black pill at
// its middle. This panel has none, so the property that says so is taken out before user space starts (MobileGestalt reads IODeviceTree:/product).
// That alone was not enough (round 40); without the panel geometry the artwork is chosen by, too, the menu bar is right (menu entry 9, owner, 2026-12-22).
// surface-notch=1 leaves the Mac's description alone.
void describePanel()
{
    const unsigned mode = surfaceSwitch("notch", 2);
    auto *product = IORegistryEntry::fromPath("/product", gIODTPlane);
    if (!product) { IOLog("Surface panel: no /product\n"); return; }
    const bool had = product->getProperty("partially-occluded-display") != nullptr;
    if (mode != 1) product->removeProperty("partially-occluded-display");
    if (mode == 2) product->removeProperty("artwork-device-subtype");
    IOLog("Surface panel: notch switch=%u described=%u now=%u\n", mode, unsigned(had), unsigned(product->getProperty("partially-occluded-display") != nullptr));
    product->release();
}
}

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern volatile int native_iogpu_load_status;
extern bool yoga_gpu_live_is_active(void);
extern volatile uint32_t native_legacy_direct[14];
extern void yoga_software_aes_probe(void);
extern void yoga_ethernet_probe(void);
extern void surface_usb_input_probe(void);
extern void surface_input_probe(void);
extern void surface_clock_probe(void);
extern void surface_perf_probe(void);
extern void surface_dp_probe(void);
extern void surface_look_probe(void);
extern void surface_probe_probe(void);
extern void surface_wifi_probe(void);
extern void surface_modem_probe(void);
extern void surface_audio_probe(void);
extern void surface_sleep_probe(void);
extern void surface_ufs_probe(void);
extern void surface_backlight_probe(void);
extern void surface_camera_service_probe(void);
void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
IOService *native_legacy_display_allocate(void);

void native_legacy_display_probe(void) {
    if (initialized) return;
    initialized = true;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) { IOLog("Yoga FB: no loader context\n"); return; }
    native_legacy_display_static_init();
    auto rc = OSMetaClass::postModLoad(handle);
    if (rc || PE_current_console(&panel) || !valid(panel)) {
        IOLog("Yoga FB: registration=%x or unsupported GOP\n", (unsigned)rc);
        return;
    }
    IOService *display = native_legacy_display_allocate();
    if (!display || !display->metaCast("IOMobileFramebufferLegacy") ||
        !display->metaCast("IOMobileFramebuffer") || !display->init()) {
        if (display) display->release();
        IOLog("Yoga FB: display init failed\n");
        return;
    }
    pending = display;
    IOLog("Yoga FB: pending %ux%u stride=%u\n", (unsigned)panel.v_width,
          (unsigned)panel.v_height, (unsigned)panel.v_rowBytes);
}

void native_legacy_display_late_probe(void) {
    describePanel();
    IOService *display = pending;
    if (!display) { IOLog("Yoga FB: no pending display at IOBSD\n"); return; }
    pending = nullptr;
    auto rc = OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
    auto *match = IOService::serviceMatching("IOSurfaceRoot");
    auto *root = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
    if (match) match->release();
    PE_Video v = {};
    if (rc || !root || PE_current_console(&v) || !valid(v) ||
        panel.v_baseAddr != v.v_baseAddr || panel.v_rowBytes != v.v_rowBytes ||
        panel.v_width != v.v_width || panel.v_height != v.v_height) {
        IOLog("Yoga FB: check IOSurface=%x root=%u and GOP handoff\n", (unsigned)rc, unsigned(root != nullptr));
        if (root) root->release();
        display->release();
        return;
    }
    root->release();
    // Report stock IOGPUFamily load status (AppleDisplayManager is not in the
    // 26C5035r prelinked closure; never manufacture a synthetic manager).
    IOLog("Yoga panel: IOGPUFamily load=%x\n", (unsigned)native_iogpu_load_status);
    auto *parent = IOService::getResourceService();
    auto *tree = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
    auto *nub = new IOService;
    auto *mem = IODeviceMemory::withRange(v.v_baseAddr, uint64_t(v.v_rowBytes) * v.v_height);
    auto *array = OSArray::withCapacity(1);
    const char type[] = "display-subsystem";
    auto *data = OSData::withBytes(type, sizeof(type));
    bool attached = false, running = false, dt = false, matched = false, linked = false;
    if (parent && tree && nub && mem && array && data && nub->init() &&
        array->setObject(mem) && nub->setProperty("device_type", data)) {
        nub->setDeviceMemory(array);
        nub->setName("NativeGOPFramebuffer");
        if (v.v_width == 2944 && v.v_height == 1840) {
            uint32_t dpi = 239;
            nub->setProperty("dot-pitch", &dpi, sizeof(dpi));
        }
        // The Surface's panel: 12 inches across 2196 x 1464, which is 220 dots per inch. The framebuffer turns the density into the
        // display's physical size. Without one WindowServer takes the panel for 0 x 0 inches and makes the unscaled mode the default,
        // with everything half the size it is meant to have (UniXNU-sheng's LegacyDisplayProbe.cpp notes the same of its panel); with
        // it the default is the 2x mode, 1098 x 732 points on the same 2196 x 1464 pixels. surface-dpi=0 leaves it out, as before
        // round 52. Boot 32 (2026-12-22): that default is sharp; the sizes in between came as plain modes, stretched, not as
        // high-density ones. For those there is surface-looks (SurfaceScale.h): macOS is told a larger panel of the same physical
        // size, so the density given here grows by the same factor.
        if (v.v_width == 2196 && v.v_height == 1464) {
            uint32_t dpi = 220, points = 0, scaling = 1, toldWidth = 0, toldHeight = 0;
            PE_parse_boot_argn("surface-dpi", &dpi, sizeof(dpi));
            points = surfaceScale::looksUsual(uint32_t(v.v_width), uint32_t(v.v_height));
            PE_parse_boot_argn("surface-looks", &points, sizeof(points));
            PE_parse_boot_argn("surface-fb-scale", &scaling, sizeof(scaling));
            const bool given = dpi >= 72 && dpi <= 600;
            if (given && points && scaling && surfaceScale::looks(uint32_t(v.v_width), uint32_t(v.v_height), points, &toldWidth, &toldHeight))
                dpi = uint32_t((uint64_t(dpi) * toldWidth + v.v_width / 2) / v.v_width);
            if (given) nub->setProperty("dot-pitch", &dpi, sizeof(dpi));
            IOLog("Yoga panel: density %u dots per inch%s%s\n", dpi, given ? "" : ", not given to macOS", toldWidth ? ", for the size macOS is told" : "");
        }
        attached = nub->attach(parent);
        running = attached && nub->start(parent);
        if (running) {
            nub->setName("gop-display", gIODTPlane);
            dt = nub->attachToParent(tree, gIODTPlane);
            SInt32 score = 0;
            matched = dt && display->probe(nub, &score) == display;
            linked = matched && display->attach(nub);
        }
    }
    bool started = linked && display->start(nub);
    if (started) {
        // Publish the fully attached DT provider for catalogue matching.
        nub->registerService();
    }
    IOLog("Yoga FB: IOSurface ready nub=%u dt=%u match=%u start=%u\n",
          unsigned(running), unsigned(dt), unsigned(matched), unsigned(started));
    if (!started) {
        if (linked) display->detach(nub);
        if (dt) nub->detachFromParent(tree, gIODTPlane);
        if (running) nub->stop(parent);
        if (attached) nub->detach(parent);
        display->release();
        if (nub) nub->release();
    }
    if (tree) tree->release();
    if (mem) mem->release();
    if (array) array->release();
    if (data) data->release();
    // Unblock AppleImage4 (/defaults expert lock) and IOTimeSyncFamily/clocksyncd (WindowServer).
    yoga_software_aes_probe();
    yoga_ethernet_probe();
    surface_usb_input_probe();
    surface_clock_probe();
    surface_input_probe();
    surface_perf_probe();
    surface_dp_probe();
    surface_look_probe();
    surface_probe_probe();
    surface_wifi_probe();
    surface_modem_probe();
    surface_audio_probe();
    surface_sleep_probe();
    surface_ufs_probe();
    surface_backlight_probe();
    surface_camera_service_probe();
}

bool native_legacy_gop_mapping_observed(IOService *, IOMemoryMap *map, uint32_t w, uint32_t h) {
    return map && w == panel.v_width && h == panel.v_height &&
        map->getPhysicalAddress() == panel.v_baseAddr && map->getVirtualAddress() &&
        map->getLength() == uint64_t(panel.v_rowBytes) * h;
}
bool native_legacy_prepare_scanout(void) {
    return !ml_at_interrupt_context() && ml_get_interrupts_enabled();
}
bool native_legacy_gpu_offer(void *, IOMemoryDescriptor *mem, uint64_t stride,
                             uint32_t w, uint32_t h, uint32_t fmt) {
    if (count(offered) == 1)
        IOLog("Yoga GPU: IOSurface %ux%u fmt=%x stride=%llu bytes=%llu no owned ring, CPU fallback\n",
              w, h, fmt, stride, mem ? (uint64_t)mem->getLength() : 0ULL);
    // Never acknowledge a GPU handoff without a mapped surface and a completion path.
    return false;
}
// What scripts/build-yoga-display.py adds to the driver: is the GPU to be waited for before a frame is copied (not before it runs)?
bool surface_display_waits(void)
{
    static int on = -1;
    if (on < 0) on = surfaceSwitch("fbwait", 1) != 0;
    return on && yoga_gpu_live_is_active();
}
void surface_display_gave_up(void) { count(gaveUp); }
// A swap without a picture: black, unless a frame was shown in the half second before it.
bool surface_display_blank(void)
{
    uint64_t passed = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - __atomic_load_n(&lastFrame, __ATOMIC_RELAXED), &passed);
    count(blanks);
    if (passed >= 500000000ull) return true;
    count(blanksKept);
    return false;
}
void native_legacy_transfer_observed(IOReturn rc, const void *, uint64_t bytes) {
    if (rc || !bytes) {
        if (count(faults) <= 3) IOLog("Yoga FB: transfer=%x bytes=%llu\n", (unsigned)rc, bytes);
    } else if (count(copied) == 1) IOLog("Yoga FB: first GOP copy bytes=%llu\n", bytes);
}
void native_legacy_registration_observed(IOService *) { IOLog("Yoga FB: registered\n"); }
void native_legacy_swap_stage(unsigned s) { __atomic_store_n(&stage, s, __ATOMIC_RELAXED); }
void native_legacy_client_enter(task_t, uint32_t type) {
    if (count(opens) <= 12)
        IOLog("Yoga FB: request pid=%d type=%u\n", (int)proc_selfpid(), (unsigned)type);
}
void native_legacy_client_observed(IOReturn rc, IOUserClient *) {
    if (!rc) count(clients);
    if (sample(opens) <= 12) IOLog("Yoga FB: open=%x pid=%d\n", (unsigned)rc, (int)proc_selfpid());
}
void native_legacy_pm_observed(unsigned event, IOReturn rc, unsigned long ordinal) {
    if (event == 4 && !rc) __atomic_store_n(&lastPower, (unsigned)ordinal, __ATOMIC_RELAXED);
    if (count(powerEvents) <= 8)
        IOLog("Yoga FB: pm event=%u ordinal=%lu result=%x\n", event, ordinal, (unsigned)rc);
}
void native_legacy_frame_observed(unsigned,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t) {}
void native_legacy_frame_colors_observed(const uint32_t *,const uint64_t *,uint64_t) {}
void native_legacy_swap_validation_observed(bool ok,unsigned why,const void *,const void *) {
    if (ok) count(validated);
    if (!ok && count(rejected) <= 3) IOLog("Yoga FB: rejected swap reason=%u\n", why);
}
void native_legacy_surface_rejected(uint64_t w, uint64_t h, uint32_t fmt, uint32_t planes,
                                    uint64_t stride, uint64_t allocation, uint64_t bytes) {
    if (count(invalidSurfaces) <= 3)
        IOLog("Yoga FB: rejected surface %llux%llu fmt=%x planes=%u stride=%llu allocation=%llu bytes=%llu\n",
              w, h, fmt, planes, stride, allocation, bytes);
}
// How long each frame's copy into the scanout took (counter ticks from the driver), for the report below.
static uint64_t copyTicksTotal, copyTicksWindow, copyTicksMax, copyCountWindow, copyCountTotal;
void native_legacy_copy_timing_observed(uint64_t ticks,uint64_t) {
    __atomic_store_n(&lastFrame, mach_absolute_time(), __ATOMIC_RELAXED);
    __atomic_add_fetch(&copyTicksTotal, ticks, __ATOMIC_RELAXED);
    __atomic_add_fetch(&copyTicksWindow, ticks, __ATOMIC_RELAXED);
    __atomic_add_fetch(&copyCountWindow, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&copyCountTotal, 1, __ATOMIC_RELAXED);
    uint64_t seen = __atomic_load_n(&copyTicksMax, __ATOMIC_RELAXED);
    while (ticks > seen && !__atomic_compare_exchange_n(&copyTicksMax, &seen, ticks, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}
void native_legacy_retirement_observed(IOService *) { count(retired); }
void native_legacy_gpu_fallback_observed(int) { count(faults); }
void native_legacy_vsync_observed(unsigned event,unsigned hz) {
    if (event == 1) count(vsyncs);
    if (event == 3) count(missed);
    __atomic_store_n(&lastHz,hz,__ATOMIC_RELAXED);
}
__attribute__((noreturn)) void native_legacy_backend_guard(unsigned slot,void *,void *) {
    panic("Yoga FB: unsupported Legacy slot %u", slot);
}
// Live Adreno740 (libAdreno740.a) provides native_adreno_fences*, display watch,
// and native_gpu_trace_* hooks. GPU direct-scanout handoff stays disabled until
// NativeGOPPresenter + AdrenoMetal userland bundle arrive in the next round.
IOReturn native_gop_handoff_call(uint32_t, task_t, const void *, size_t, void *, size_t) {
    return kIOReturnUnsupported;
}
IOMemoryDescriptor *native_gop_handoff_memory(void) { return nullptr; }
void yoga_display_report(void) {
    IOLog("Yoga FB: clients=%u offers=%u copies=%u retired=%u rejected=%u errors=%u stage=%u hz=%u\n",
          sample(clients),sample(offered),sample(copied),sample(retired),sample(rejected),sample(faults),sample(stage),sample(lastHz));
    IOLog("Yoga FB: requests=%u power=%u vsync=%u late=%u validated=%u invalidSurfaces=%u\n",
          sample(opens),sample(lastPower),sample(vsyncs),sample(missed),sample(validated),sample(invalidSurfaces));
    IOLog("Surface display: frames held for the GPU=%u us=%u longest=%u gave up=%u blank=%u not shown=%u\n", native_legacy_direct[9], native_legacy_direct[10],
          native_legacy_direct[11], sample(gaveUp), sample(blanks), sample(blanksKept));
    // Copy cost since the previous report and over the whole boot; the window's maximum is cleared with it.
    uint64_t hz;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    const uint64_t n = __atomic_exchange_n(&copyCountWindow, 0, __ATOMIC_RELAXED);
    const uint64_t ticks = __atomic_exchange_n(&copyTicksWindow, 0, __ATOMIC_RELAXED);
    const uint64_t worst = __atomic_exchange_n(&copyTicksMax, 0, __ATOMIC_RELAXED);
    const uint64_t all = __atomic_load_n(&copyCountTotal, __ATOMIC_RELAXED);
    if (hz && all)
        IOLog("Yoga FB: copy window n=%llu mean_us=%llu max_us=%llu | boot n=%llu mean_us=%llu\n",
              (unsigned long long)n, n ? ticks * 1000000ull / hz / n : 0ull, worst * 1000000ull / hz, (unsigned long long)all,
              __atomic_load_n(&copyTicksTotal, __ATOMIC_RELAXED) * 1000000ull / hz / all);
}
}
