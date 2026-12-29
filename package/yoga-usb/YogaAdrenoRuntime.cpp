// SPDX-License-Identifier: MIT
// Live EL1 Adreno X1-85 (X1E-78-100, chip_id 0x43050c01, gen70500 / ADRENO_7XX_GEN2)
// runtime glue: keeps the verified Yoga X1E GPUCC/SMMU-CB1/GMU/HFI/OOB GX power-on
// live and hands the active GPU directly to upstream UniXNU/Adreno740 (SMMU CB0 +
// per-process TTBR0 switching + NativeAdrenoRing + NativeAdrenoSubmit +
// native_adreno_publish + AGXAccelerator/IOAccelerator).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

#include "AdrenoPM4.h"
#include "NativeAdrenoA740HwInit.h"
#include "NativeAdrenoABI.h"
#include "NativeAdrenoCpInit.h"
#include "NativeAdrenoGpuContext.h"
#include "NativeAdrenoIrq.h"
#include "NativeAdrenoKernelTime.h"
#include "NativeAdrenoMemory.h"
#include "NativeAdrenoPwrup.h"
#include "NativeAdrenoRing.h"
#include "NativeAdrenoSubmit.h"
#include "NativeAdrenoTimer.h"
#include "NativeAdrenoUserClient.h"
#include "SurfaceSwitch.h"

#include "YogaGpuBringup.h"
#include "SurfaceGpuGmu.h"
extern "C" unsigned surface_switch_get(const char *name, unsigned otherwise);     // SurfaceWifiStack.cpp: surface-on / surface-<name>
extern "C" unsigned surface_llcc_gpu_start(void);                                  // SurfaceLlcc.cpp

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
extern kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t val, uint64_t *fault_esr);
extern const uint8_t *yoga_gen70500_gmu_fw(uint32_t *len);
extern const uint8_t *yoga_gen70500_sqe_fw(uint32_t *len);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern void ml_io_unmap(vm_offset_t addr, vm_size_t size);
extern bool yoga_usb_read_zap(uint8_t *buf, uint32_t maxBytes, uint32_t *outBytes);
// Surface: the gen80100 images of the generated firmware header (0 GMU, 1 SQE, 2 AQE), kept in one object.
extern const uint8_t *surface_gen80100_fw(unsigned which, uint32_t *len);
extern IOReturn NativeAdrenoGpuContextBringupGen8(volatile uint8_t *smmu, size_t bytes, unsigned bank, unsigned asid,
                                                  unsigned slot0, unsigned sid0, unsigned slot1, unsigned sid1,
                                                  void (*progress)(uint32_t), NativeAdrenoGmuContextReport *report);

// Defined here so NativeAdrenoService.cpp (SM8550-specific) is not needed.
volatile uint64_t native_adreno_fence_phys = 0;

// Hidden weak stubs for optional sheng/XNU-level hooks referenced by upstream Adreno740.
// Hidden visibility keeps ld64 -fixup_chains from emitting DYLD_CHAINED_IMPORT entries
// (which XnuPrelink/kc_image.py rejects as "Chained fixup imports are not supported").
__attribute__((weak, visibility("hidden"))) volatile uint32_t native_gpu_dcvs[15] = {};
__attribute__((weak, visibility("hidden"))) unsigned int native_pmap_user_mappings(ppnum_t, void **, uint64_t *, char *) { return 0; }
__attribute__((weak, visibility("hidden"))) void sheng_sched_note_gpu_client_thread(void) {}
__attribute__((weak, visibility("hidden"))) int boot_log_export_put(uint32_t, uint32_t, uint32_t, const void *, uint32_t) { return -1; }

// Symbols from NativeAdrenoPublish.cpp, NativeAdrenoUserClient.cpp, NativeAdrenoVm.cpp, NativeAdrenoSubmit.cpp
extern volatile uint32_t native_adreno_wc_enabled;
extern volatile uint32_t native_adreno_owned_coherent;
extern volatile uint32_t native_adreno_io_coherent;
extern volatile uint32_t native_adreno_walk_coherent[3];
extern volatile uint32_t native_adreno_diag;
extern uint64_t (*native_adreno_vm_now_us)(void);
extern volatile uint32_t native_adreno_table_switches[8];
extern volatile uint32_t native_adreno_cp_aperture[4];
extern volatile uint32_t native_adreno_method_stats[20][4];
extern volatile uint64_t native_adreno_import_diag[10];
extern "C" volatile uint64_t native_adreno_fence_wake[8];
extern "C" volatile uint64_t native_adreno_wait_outer[5];
extern "C" volatile uint64_t native_adreno_cache_stats[5];          // ticks, bytes, longest pass in ticks, passes, WC pages
extern "C" volatile uint64_t native_adreno_maint_phase[8][2];        // per phase: passes, KiB
extern "C" volatile uint64_t native_adreno_retire_unlocked[4];
extern "C" volatile uint64_t native_adreno_import_acquire_skip[3];  // patches/adreno740/0002: switch, passes left out, their KiB
extern "C" volatile uint64_t native_adreno_submit_phase[6];  // patches/adreno740/0003: dependency waits n, us, longest; ring submits n, us, longest
extern volatile uint32_t native_adreno_map_fail[7][2];
extern volatile uint32_t native_adreno_window_overflow[4][3];
extern volatile uint64_t native_adreno_import_fail_pa;
extern volatile uint64_t native_adreno_import_fail_offset;
extern void native_adreno_gpu_interrupt(uint32_t status);
extern IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context,
                                  uint32_t *readback, uint64_t *router);
extern int get_preemption_level(void);

struct YogaAdrenoMetalDiagView {
    uint32_t opens, busy, bad, closes, reports, property_reads, foreign_opens, foreign_type;
    uint32_t name_reads, calls, last_selector, last_status, ext_entries, ext_selector;
    uint32_t ext_status, ext_in, ext_out, tunnel_calls, probes, sel_bits[8], mb_maps;
    uint32_t mb_calls, marks_total, marks[16], chk_macf, chk_res, chk_type;
    uint32_t type_pass_lo, type_pass_hi, attach_status, inflight, inflight_since_calls, forced_unmaps;
    char opener[3][17];
    char reader[3][17];
    char name_reader[17];
    char starter[3][17];
    char report[64];
    char report2[64];
    uint32_t grants;
};
extern YogaAdrenoMetalDiagView native_adreno_metal_diag;

extern IOReturn native_adreno_publish(NativeAdrenoVm *vm, NativeAdrenoSubmit *submit, NativeAdrenoRing *ring,
    const NativeAdrenoRingClock *clock, const NativeAdrenoTimer *timer, const NativeAdrenoAbiDeviceInfo *info,
    uint32_t input_bits, uint32_t output_bits);
extern void native_adreno_set_restart(NativeAdrenoRestart restart, void *cookie);
extern uint32_t native_adreno_publish_stats(uint32_t *closed);
extern IOService *native_adreno_published_service(void);
extern bool native_adreno_fences(uint32_t *submitted, uint32_t *retired);

// Staged AGXAccelerator (build-adreno740-accelerator.py -> libAdreno740.a)
void native_adreno_accelerator_static_init(void) __asm__("__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp");
IOService *native_adreno_accelerator_allocate(void);
unsigned native_adreno_accelerator_instance_size(void);
}

namespace {

constexpr uint32_t kGpuBase = 0x03d00000u;
constexpr uint32_t kGpuSize = 0x00090000u;
constexpr uint32_t kGpuccBase = 0x03d90000u;
constexpr uint32_t kGpuccSize = 0x00010000u;
constexpr uint32_t kSmmuBase = 0x03da0000u;
constexpr uint32_t kSmmuSize = 0x00040000u;
constexpr uint32_t kCmdDbBase = 0x81c60000u;
constexpr uint32_t kCmdDbSize = 0x00020000u;
constexpr uint32_t kGmuSptpracPwr = 0x1f8d0u;

struct LiveDmaBuf {
    IOBufferMemoryDescriptor *desc = nullptr;
    uint8_t *va = nullptr;
    uint64_t pa = 0;
    uint32_t bytes = 0;

    bool alloc(uint32_t size, bool contiguous) {
        IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone);
        if (contiguous) opts |= static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
        desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, opts, size, UINT64_C(0xfffffffff000));
        if (!desc) return false;
        if (desc->prepare() != kIOReturnSuccess) {
            desc->release();
            desc = nullptr;
            return false;
        }
        va = static_cast<uint8_t *>(desc->getBytesNoCopy());
        if (!va || (reinterpret_cast<uintptr_t>(va) & 4095u) || desc->getLength() != size) {
            free();
            return false;
        }
        bytes = size;
        if (contiguous) {
            IOByteCount segLen = 0;
            pa = desc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone);
            if (!pa || (pa & 4095u) || segLen < size || pa + size > (1ULL << 40)) {
                free();
                return false;
            }
        }
        return true;
    }

    uint64_t pagePa(uint32_t off) const {
        if (!desc || off >= bytes) return 0;
        IOByteCount segLen = 0;
        const uint64_t p = desc->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
        return (p && !(p & 4095u) && segLen >= 4096u && p < (1ULL << 40)) ? p : 0;
    }

    void free() {
        if (desc) {
            desc->complete();
            desc->release();
            desc = nullptr;
        }
        va = nullptr;
        pa = 0;
        bytes = 0;
    }
};

IOMemoryMap *mapRange(uint32_t base, uint32_t size, IOOptionBits cacheMode, IOOptionBits opts) {
    auto *page = IODeviceMemory::withRange(base, size);
    auto *map = page ? page->map(kIOMapAnywhere | cacheMode | opts) : nullptr;
    if (page) page->release();
    if (!map || !map->getVirtualAddress() || map->getLength() != size ||
        map->getPhysicalAddress() != base) {
        if (map) map->release();
        return nullptr;
    }
    return map;
}

void cleanVa(const void *va, size_t len) {
    uintptr_t p = reinterpret_cast<uintptr_t>(va) & ~uintptr_t(63);
    const uintptr_t end = (reinterpret_cast<uintptr_t>(va) + len + 63u) & ~uintptr_t(63);
    while (p < end) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
        p += 64u;
    }
    __asm__ volatile("dsb sy; isb" ::: "memory");
}

uint64_t readParEl1(const volatile void *va) {
    const uintptr_t addr = reinterpret_cast<uintptr_t>(va);
    uint64_t daif = 0;
    uint64_t par = 1ull;
    __asm__ volatile(
        "mrs %0, daif\n"
        "msr daifset, #2\n"
        "at s1e1r, %2\n"
        "isb\n"
        "mrs %1, par_el1\n"
        "msr daif, %0\n"
        : "=&r"(daif), "=&r"(par)
        : "r"(addr)
        : "memory");
    return par;
}

// Persistent live GPU state (must outlive bringup for the lifetime of the kernel).
// Set by the Surface bring-up: the shared helpers below then use the A8xx register addresses (a6xx.xml).
bool gSurface = false;
bool gAttempted = false;
bool gLiveActive = false;
bool gPublished = false;
uint32_t gMetalStage = 0;
uint32_t gMetalRegistered = 0;
int gMetalKext = -99;
IOReturn gMetalStatus = kIOReturnNotReady;
uint32_t gRestartCount = 0;
bool gZapLoaded = false;
NativeAdrenoMemory gZapMetadata;

IOMemoryMap *gCcMap = nullptr;
IOMemoryMap *gSmmuMap = nullptr;
IOMemoryMap *gGpuMap = nullptr;
volatile uint32_t *gCc = nullptr;
volatile uint32_t *gSmmu = nullptr;
volatile uint32_t *gGpu = nullptr;

LiveDmaBuf gCb1Pt;
LiveDmaBuf gGmuMisc;
LiveDmaBuf gIcache;

NativeAdrenoGmuContextReport gCtxReport{};
NativeAdrenoGpuBuffer gGpuBuffers[GpuBufferCount]{};
IOMemoryMap *gGpuMaps[GpuBufferCount]{};
volatile uint8_t *gGpuCpu[GpuBufferCount]{};

NativeAdrenoRing gRing;
NativeAdrenoCpInit gCpInit;
NativeAdrenoIrq gIrq;
NativeAdrenoTimer gTimer;
NativeAdrenoSubmit gSubmit;

// Adreno X1-85 (0x43050c01, ADRENO_7XX_GEN2): Linux a7xx_catalog.c + ubwc_config.c (x1e80100).
// 3 MiB GMEM, UBWC 4.0, swizzle levels 2+3 (0x6), highest bank bit 16, 8-channel macrotile.
NativeAdrenoAbiDeviceInfo gYogaDeviceInfo = {
    0x43050c01u,
    3u << 20,
    0x1000000ull,
    0x1fffffffff000ull,
    GpuClientVaStart,
    0,
    16u,
    6u,
    1u,
    4u,
    NativeAdrenoDeviceClientIova,
    0u,
};

uint32_t gpuRd(uint32_t dw) {
    if (!gGpu || (dw * 4u) >= kGpuSize) return 0xffffffffu;
    uint32_t v = 0xffffffffu;
    uint64_t esr = 0;
    (void)yoga_safe_mmio_rd32(gGpu + dw, &v, &esr);
    return v;
}

void gpuWr(uint32_t dw, uint32_t v) {
    if (!gGpu || (dw * 4u) >= kGpuSize) return;
    uint64_t esr = 0;
    (void)yoga_safe_mmio_wr32(gGpu + dw, v, &esr);
}

void gpuWr64(uint32_t dw, uint64_t v) {
    gpuWr(dw, static_cast<uint32_t>(v & 0xffffffffu));
    gpuWr(dw + 1u, static_cast<uint32_t>(v >> 32));
}

int ringWrite(void *, uint32_t reg, uint32_t val) {
    if (!gGpu || (reg * 4u) >= kGpuSize) return 1;
    uint64_t esr = 0;
    return yoga_safe_mmio_wr32(gGpu + reg, val, &esr) ? 0 : 1;
}

int ringRead(void *, uint32_t reg, uint32_t *val) {
    if (!gGpu || !val || (reg * 4u) >= kGpuSize) return 1;
    uint64_t esr = 0;
    return yoga_safe_mmio_rd32(gGpu + reg, val, &esr) ? 0 : 1;
}

int ringBarrier(void *) {
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

int ringPublish(void *, const volatile uint32_t *, size_t) {
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

int ringAcquire(void *, volatile uint32_t *, size_t) {
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

uint64_t ringNow(void *) {
    uint64_t us = 0;
    NativeAdrenoKernelTime::now_us(nullptr, &us);
    return us;
}

uint64_t vmNowUs(void) {
    return ringNow(nullptr);
}

volatile bool gGpuIrqAttached = false;
volatile uint32_t gGpuIrqCount = 0;
volatile uint32_t gGpuIrqSeen = 0;
volatile uint32_t gGpuIrqEmpty = 0;
uint32_t gGpuIrqAttachSt = 0xdead;
uint32_t gGpuIrqReadback = 0;
uint64_t gGpuIrqRouter = ~0ull;

constexpr uint32_t kA8xxRbbmStatus = 0x0012u, kA8xxRbbmInt0Status = 0x006au, kA8xxRbbmIntClear = 0x0061u;
constexpr uint32_t kA8xxRbbmInt0Mask = 0x0062u, kA8xxCpIntStatusGlobal = 0x08b5u;

uint32_t regRbbmStatus() { return gSurface ? kA8xxRbbmStatus : uint32_t(A740_RBBM_STATUS); }
uint32_t regInt0Status() { return gSurface ? kA8xxRbbmInt0Status : uint32_t(A740_RBBM_INT_0_STATUS); }

void yogaGpuIrq(void *) {
    const uint32_t status = gpuRd(regInt0Status());
    if (status) gpuWr(gSurface ? kA8xxRbbmIntClear : uint32_t(A740_RBBM_INT_CLEAR_CMD), status);
    gGpuIrqSeen = gGpuIrqSeen | status;
    gGpuIrqCount = gGpuIrqCount + 1u;
    gGpuIrqEmpty = status ? 0u : (gGpuIrqEmpty + 1u);
    if (gGpuIrqEmpty > 100000u) gpuWr(gSurface ? kA8xxRbbmInt0Mask : uint32_t(A740_RBBM_INT_0_MASK), 0u);
    native_adreno_gpu_interrupt(status);
    thread_wakeup(event_t(&gGpuIrqCount));
}

int ringIdle(void *) {
    if (gGpuIrqAttached && ml_get_interrupts_enabled() && !ml_at_interrupt_context() && get_preemption_level() == 0) {
        assert_wait_timeout(event_t(&gGpuIrqCount), THREAD_UNINT, 1000u, NSEC_PER_USEC);
        (void)thread_block(THREAD_CONTINUE_NULL);
    } else {
        IODelay(25);
    }
    return 0;
}

int timerRead(void *, uint32_t reg, uint32_t *val) {
    return ringRead(nullptr, reg, val);
}

int gmuTimerRead(void *, uint32_t reg, uint32_t *val) {
    // NativeAdrenoTimer GMU offsets (0x14220/0x14224) are byte offsets from GMU base (gpu + 0x6a000).
    if (!gGpu || !val || (reg & 3u) || (0x6a000u + reg + 4u) > kGpuSize) return 1;
    uint64_t esr = 0;
    return yoga_safe_mmio_rd32(gGpu + (0x6a000u + reg) / 4u, val, &esr) ? 0 : 1;
}

bool readDramPage(uint64_t pa, uint32_t *out, uint64_t *parOut = nullptr) {
    const vm_offset_t page = ml_io_map_unmappable(
        static_cast<vm_offset_t>(pa), 0x1000u, 0x7u /* VM_WIMG_IO */);
    if (!page) return false;
    auto *p = reinterpret_cast<const volatile uint32_t *>(page);
    out[0] = p[0];
    if (parOut) *parOut = readParEl1(p);
    for (unsigned i = 1u; i < 1024u; ++i) out[i] = p[i];
    ml_io_unmap(page, 0x1000u);
    return true;
}

bool cpFence(const uint32_t *words, size_t count) {
    static const NativeAdrenoRingClock clk{nullptr, ringNow, ringIdle};
    uint32_t fence = 0, obs = 0;
    if (gRing.submit(words, count, &fence)) return false;
    return gRing.wait(fence, &clk, 200000u, &obs) == NativeAdrenoRingFenceComplete;
}

bool gpuCopyPage(uint64_t src, uint64_t dst) {
    uint32_t words[8] = {};
    if (AdrenoPM4Type7(0x75u, 5u, &words[0]) != AdrenoPM4Success ||
        AdrenoPM4Type7(0x12u, 0u, &words[6]) != AdrenoPM4Success) return false;
    words[1] = 1024u;
    words[2] = static_cast<uint32_t>(src);
    words[3] = static_cast<uint32_t>(src >> 32);
    words[4] = static_cast<uint32_t>(dst);
    words[5] = static_cast<uint32_t>(dst >> 32);
    return cpFence(words, 7u);
}

struct YogaScmRes {
    int64_t a0;
    uint64_t a1;
    uint32_t ms;
    unsigned resumes;
};

YogaScmRes yogaScmCall(uint64_t fn, uint64_t arginfo, uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3 = 0) {
    uint64_t first = fn, a6 = 0;
    const uint64_t start = ringNow(nullptr);
    auto done = [&](int64_t a0, uint64_t a1, unsigned resumes) {
        return YogaScmRes{a0, a1, static_cast<uint32_t>((ringNow(nullptr) - start) / 1000u), resumes};
    };
    for (unsigned resume = 0, busy = 0; resume < 10000u;) {
        register uint64_t x0 asm("x0") = first;
        register uint64_t x1 asm("x1") = arginfo;
        register uint64_t x2 asm("x2") = p0;
        register uint64_t x3 asm("x3") = p1;
        register uint64_t x4 asm("x4") = p2;
        register uint64_t x5 asm("x5") = p3;
        register uint64_t x6 asm("x6") = a6;
        register uint64_t x7 asm("x7") = 0;
        __asm__ volatile("smc #0"
                         : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                         :
                         : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
        if (x0 == 1) {
            first = 1;
            a6 = x6;
            ++resume;
            continue;
        }
        if (static_cast<int64_t>(x0) == -12 && busy++ < 20u) {
            first = fn;
            a6 = 0;
            IOSleep(30);
            continue;
        }
        return done(static_cast<int64_t>(x0), x1, resume);
    }
    return done(-1000, 0, 10000u);
}

uint32_t rd32le(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint16_t rd16le(const uint8_t *p) { return uint16_t(p[0] | (uint16_t(p[1]) << 8)); }

void yogaOpenCpAperture() {
    unsigned wanted = 1u;
    PE_parse_boot_argn("gpu-aperture", &wanted, sizeof(wanted));
    if (!wanted) return;
    // QCOM_SCM_INFO_IS_CALL_AVAIL for SVC_MP(0x0c) / CP_SMMU_APERTURE_ID(0x1b).
    const YogaScmRes avail = yogaScmCall(0x42000601u, 1u, 0x02000000u | (0x0cu << 8) | 0x1bu, 0u, 0u);
    native_adreno_cp_aperture[0] = avail.a0 ? (0x80000000u | static_cast<uint32_t>(avail.a0))
                                            : static_cast<uint32_t>(avail.a1);
    if (avail.a0 || !avail.a1) {
        native_adreno_cp_aperture[1] = 0xffffffffu;
    } else {
        const YogaScmRes r = yogaScmCall(0x42000c1bu, 4u, 0xffff0000u | (0u << 8) | 0u,
                                         0xffffffffu, 0xffffffffu, 0xffffffffu);
        native_adreno_cp_aperture[1] = static_cast<uint32_t>(r.a0);
    }
    IOLog("Yoga GPU aperture: avail=%x res=%x\n",
          native_adreno_cp_aperture[0], native_adreno_cp_aperture[1]);
}

void yogaZapAndSecure() {
    // Lenovo Yoga Slim 7x (83ED / x1e80100): hamoa.dtsi gpu_microcode_mem = 0x8d9fe000, size = 0x2000, PAS 13.
    constexpr uint64_t kZapPhys = 0x8d9fe000ull;
    constexpr uint32_t kZapBytes = 0x2000u;
    constexpr uint32_t kGpuPasId = 13u;
    constexpr uint64_t kScmPilInit = 0x42000201u;
    constexpr uint64_t kScmPilMem  = 0x42000202u;
    constexpr uint64_t kScmPilAuth = 0x42000205u;

    unsigned wanted = 1u;
    PE_parse_boot_argn("gpu-zap", &wanted, sizeof(wanted));
    const uint32_t trustBefore = gpuRd(A740_RBBM_SECVID_TRUST_CNTL);
    static uint8_t zapBuf[16384];
    uint32_t zapLen = 0u;
    if (!wanted || !yoga_usb_read_zap(zapBuf, sizeof(zapBuf), &zapLen) || zapLen < 52u) {
        gpuWr(A740_RBBM_SECVID_TRUST_CNTL, 0u);
        const uint32_t trustAfter = gpuRd(A740_RBBM_SECVID_TRUST_CNTL);
        IOLog("Yoga GPU zap: fallback wanted=%u len=%u trust=%x->%x\n",
              wanted, zapLen, trustBefore, trustAfter);
        return;
    }

    int stg = 1;
    int64_t initA0 = -99, memA0 = -99, authA0 = -99;
    uint64_t initA1 = 0, memA1 = 0, authA1 = 0;
    uint32_t secRes = 99u;
    const uint8_t *fw = zapBuf;
    const uint64_t size = zapLen;
    do {
        if (fw[0] != 0x7f || fw[1] != 'E' || fw[2] != 'L' || fw[3] != 'F' || fw[4] != 1) { stg = -1; break; }
        const uint32_t phoff = rd32le(fw + 28u);
        const unsigned phent = rd16le(fw + 42u), phnum = rd16le(fw + 44u);
        if (phent != 32u || phnum < 2u || phnum > 16u || phoff + uint64_t(phnum) * 32u > size) { stg = -2; break; }
        auto ph = [&](unsigned i, unsigned field) { return rd32le(fw + phoff + i * 32u + field * 4u); };
        if (ph(0u, 0u) == 1u) { stg = -3; break; }
        unsigned hash = 0u;
        for (unsigned i = 1u; i < phnum && !hash; ++i) {
            if (((ph(i, 6u) >> 24) & 7u) == 2u) hash = i;
        }
        if (!hash) { stg = -4; break; }
        uint64_t lo = ~0ull, hi = 0ull;
        bool relocate = false;
        for (unsigned i = 0u; i < phnum; ++i) {
            if (ph(i, 0u) != 1u || ((ph(i, 6u) >> 24) & 7u) == 2u || !ph(i, 5u)) continue;
            if (ph(i, 6u) & (1u << 27)) relocate = true;
            if (ph(i, 3u) < lo) lo = ph(i, 3u);
            const uint64_t end = (uint64_t(ph(i, 3u)) + ph(i, 5u) + 0xfffu) & ~0xfffull;
            if (end > hi) hi = end;
        }
        if (lo >= hi || hi - lo > kZapBytes) { stg = -5; break; }
        const uint64_t ehdr = ph(0u, 4u), hashBytes = ph(hash, 4u), hashOff = ph(hash, 1u);
        if (ehdr > size || hashOff + hashBytes > size || ehdr + hashBytes > 0x4000u) { stg = -6; break; }

        stg = 2;
        const size_t metaBytes = static_cast<size_t>((ehdr + hashBytes + 0xfffu) & ~0xfffull);
        if (gZapMetadata.allocate(metaBytes, 40u, true, metaBytes) || gZapMetadata.spanCount() != 1u) { stg = -7; break; }
        auto *meta = static_cast<uint8_t *>(gZapMetadata.mapping());
        for (uint64_t i = 0; i < ehdr; ++i) meta[i] = fw[i];
        for (uint64_t i = 0; i < hashBytes; ++i) meta[ehdr + i] = fw[hashOff + i];
        if (gZapMetadata.publishForDevice(0u, metaBytes, true)) { stg = -8; break; }

        stg = 3;
        YogaScmRes r = yogaScmCall(kScmPilInit, 2u | (2u << 6), kGpuPasId, gZapMetadata.spans()[0].physical, 0u);
        initA0 = r.a0; initA1 = r.a1;
        if (r.a0 || r.a1) break;

        if (relocate) {
            stg = 4;
            r = yogaScmCall(kScmPilMem, 3u, kGpuPasId, kZapPhys, hi - lo);
            memA0 = r.a0; memA1 = r.a1;
            if (r.a0 || r.a1) break;
        }

        stg = 5;
        {
            IODeviceMemory *m = IODeviceMemory::withRange(kZapPhys, kZapBytes);
            IOMemoryMap *map = m ? m->map(kIOMapAnywhere | kIOMapWriteCombineCache) : nullptr;
            if (m) m->release();
            if (!map) { stg = -9; break; }
            auto *region = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
            const uint64_t base = relocate ? lo : kZapPhys;
            bool copyOk = true;
            for (unsigned i = 0u; i < phnum && copyOk; ++i) {
                if (ph(i, 0u) != 1u || ((ph(i, 6u) >> 24) & 7u) == 2u || !ph(i, 5u)) continue;
                const uint64_t at = uint64_t(ph(i, 3u)) - base;
                const uint64_t file = ph(i, 4u), mem = ph(i, 5u), off = ph(i, 1u);
                if (ph(i, 3u) < base || at + mem > kZapBytes || file > mem || off + file > size) {
                    copyOk = false;
                    break;
                }
                for (uint64_t b = 0; b < file; ++b) region[at + b] = fw[off + b];
                for (uint64_t b = file; b < mem; ++b) region[at + b] = 0u;
            }
            __asm__ volatile("dsb sy" ::: "memory");
            map->release();
            if (!copyOk) { stg = -10; break; }
        }

        stg = 6;
        r = yogaScmCall(kScmPilAuth, 1u, kGpuPasId, 0u, 0u);
        authA0 = r.a0; authA1 = r.a1;
        if (r.a0 || r.a1) break;

        stg = 7;
        uint32_t words[2] = {};
        uint32_t fence = 0u, obs = 0u;
        if (AdrenoPM4Type7(0x66u, 1u, &words[0]) != AdrenoPM4Success || gRing.submit(words, 2u, &fence)) {
            stg = -11;
            break;
        }
        static const NativeAdrenoRingClock clk{nullptr, ringNow, ringIdle};
        secRes = static_cast<uint32_t>(gRing.wait(fence, &clk, 200000u, &obs));
        if (secRes == 0u) {
            stg = 9;
            gZapLoaded = true;
        } else {
            stg = 8;
        }
    } while (false);

    if (!gZapLoaded) {
        gpuWr(A740_RBBM_SECVID_TRUST_CNTL, 0u);
    }
    const uint32_t trustAfter = gpuRd(A740_RBBM_SECVID_TRUST_CNTL);
    IOLog("Yoga GPU zap: len=%u stg=%d init=%lld/%llu mem=%lld/%llu auth=%lld/%llu sec=%u trust=%x->%x\n",
          zapLen, stg,
          static_cast<long long>(initA0), static_cast<unsigned long long>(initA1),
          static_cast<long long>(memA0), static_cast<unsigned long long>(memA1),
          static_cast<long long>(authA0), static_cast<unsigned long long>(authA1),
          secRes, trustBefore, trustAfter);
}

// Prove bidirectional CPU<->GPU hardware IO-coherence on X1-85 (0x43050c01, ADRENO_QUIRK_HAS_CACHED_COHERENT)
// before advertising NativeAdrenoParamsOwnedCoherent (required by Turnip/metal2vulkan SHARED_MEMORY floor).
bool yogaWalkProbe(NativeAdrenoVm *vm) {
    constexpr uint64_t kBase = 0x18100000ull;
    constexpr uint32_t kBytes = 2u * 4096u;
    auto *buf = static_cast<uint8_t *>(IOMallocAligned(kBytes, 4096u));
    if (!buf) return false;
    auto *A = reinterpret_cast<volatile uint32_t *>(buf);
    auto *B = A + 1024u;
    for (unsigned i = 0; i < 1024u; ++i) { A[i] = 0x66660000u | i; B[i] = 0u; }
    (void)NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
    NativeAdrenoMemory mem;
    IOReturn st = mem.importTask(kernel_task, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buf)), kBytes, 40u, kBytes);
    uint64_t phys[2] = {};
    for (size_t j = 0; !st && j < mem.spanCount(); ++j) {
        for (size_t at = 0; at < mem.spans()[j].bytes; at += 4096u) {
            const size_t idx = (mem.spans()[j].offset + at) / 4096u;
            if (idx < 2u) phys[idx] = mem.spans()[j].physical + at;
        }
    }
    static uint32_t words[1024];
    unsigned dirtyAt = 0, copied = 0;
    uint32_t fault[4] = {};
    for (unsigned attempt = 0; attempt < 8u && !st && phys[0] && phys[1] && !dirtyAt; ++attempt) {
        uint64_t handle = 0, pte = 0;
        native_adreno_walk_coherent[0] = 1u;
        st = vm->map(&mem, 0u, kBase + attempt * 0x200000ull, 3u, 1u, 3u, &handle);
        native_adreno_walk_coherent[0] = 0u;
        if (st) break;
        if (vm->leafPhysical(phys[0], &pte) && readDramPage(pte & ~0xfffull, words)) {
            const uint64_t inDram = uint64_t(words[(pte & 0xfffu) / 4u]) |
                                    (uint64_t(words[(pte & 0xfffu) / 4u + 1u]) << 32);
            if ((inDram & 0x0000fffffffff000ull) != phys[0]) {
                dirtyAt = attempt + 1u;
                const uint64_t iova = kBase + attempt * 0x200000ull;
                if (gpuCopyPage(iova, iova + 4096u) && readDramPage(phys[1], words)) {
                    for (unsigned i = 0; i < 1024u; ++i) copied += (words[i] == (0x66660000u | i));
                }
                (void)vm->faultState(fault);
            }
        }
        (void)vm->unmap(handle);
    }
    if (fault[0]) {
        uint32_t far[3] = {};
        if (NativeAdrenoGpuContext *context = NativeAdrenoGpuContextObject()) {
            (void)context->clearFault(fault[0], far);
        }
    }
    const bool pass = !st && dirtyAt && copied == 1024u && !fault[0];
    (void)NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
    (void)mem.release();
    IOFreeAligned(buf, kBytes);
    IOLog("Yoga GPU walk-probe: d=%u copied=%u/1024 fault=%x st=0x%x -> %s\n",
          dirtyAt, copied, fault[0], unsigned(st), pass ? "on" : "off");
    return pass;
}

void yogaCoherenceProbe(NativeAdrenoVm *vm) {
    unsigned wanted = 1u;
    PE_parse_boot_argn("gpu-coherent", &wanted, sizeof(wanted));
    if (!wanted || !vm) {
        IOLog("Yoga GPU coherence: skip wanted=%u vm=%u\n", wanted, unsigned(vm != nullptr));
        return;
    }
    constexpr uint64_t kIovaCoh = 0x18000000ull;
    constexpr uint64_t kIovaNc  = 0x18010000ull;
    constexpr uint32_t kBytes   = 5u * 4096u;
    auto *buf = static_cast<uint8_t *>(IOMallocAligned(kBytes, 4096u));
    NativeAdrenoMemory mem;
    uint64_t hCoh = 0, hNc = 0;
    IOReturn st = buf ? mem.importTask(kernel_task, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buf)), kBytes, 40u, kBytes)
                      : kIOReturnNoMemory;
    unsigned step = 1u, dirtyLines = 0u, dirtyGpu = 0u, rdNew = 0u, rdOld = 0u, rdCpu = 0u, wrCpu = 0u, wrDram = 0u;
    uint64_t bufPar = 0, dramPar = 0;
    uint32_t w0 = 0, dnc0 = 0, d0 = 0, t0 = 0;
    // Map only one cache/shareability class at a time; NativeAdrenoVm::preflight refuses
    // simultaneous cross-class aliases of the same physical pages (kIOReturnBadArgument).
    if (!st) { step = 2u; st = vm->map(&mem, 0u, kIovaNc, 3u, 0u, 2u, &hNc); }
    uint64_t phys[5] = {};
    for (size_t j = 0; !st && j < mem.spanCount(); ++j) {
        for (size_t at = 0; at < mem.spans()[j].bytes; at += 4096u) {
            const size_t idx = (mem.spans()[j].offset + at) / 4096u;
            if (idx < 5u) phys[idx] = mem.spans()[j].physical + at;
        }
    }
    static uint32_t words[1024];
    bool pass = false;
    if (!st && phys[0] && phys[1] && phys[2] && phys[3] && phys[4]) {
        step = 3u;
        auto *S   = reinterpret_cast<volatile uint32_t *>(buf);
        auto *D   = S + 1024u;
        auto *R   = S + 2048u;
        auto *T   = S + 3072u;
        auto *Dnc = S + 4096u;
        // Phase 1 (diagnostic): check whether Oryon Device-GRE (readDramPage) and GPU Normal-NC
        // Outer-Shareable (hNc, wb=0, sh=2) snoop CPU L1/L2 on X1E80100. Run gpuCopyPage(hNc)
        // before readDramPage so Device-GRE cannot disturb S lines first.
        for (unsigned i = 0; i < 1024u; ++i) { S[i] = 0x11110000u | i; Dnc[i] = 0u; }
        st = NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
        for (unsigned i = 0; i < 1024u; ++i) S[i] = 0x22220000u | i;
        __asm__ volatile("dsb sy" ::: "memory");
        bufPar = readParEl1(S);
        if (!st && gpuCopyPage(kIovaNc, kIovaNc + 4u * 4096u)) {
            (void)NativeAdrenoMaintainOwnedPages(buf + 4u * 4096u, 4096u, NativeAdrenoInvalidate);
            dnc0 = Dnc[0];
            for (unsigned i = 0; i < 1024u; i += 16u) dirtyGpu += (Dnc[i] == (0x11110000u | i));
        }
        if (!st && readDramPage(phys[0], words, &dramPar)) {
            w0 = words[0];
            for (unsigned i = 0; i < 1024u; i += 16u) dirtyLines += (words[i] == (0x11110000u | i));
        }
        if (hNc) { IOReturn ust = vm->unmap(hNc); hNc = 0; if (!st) st = ust; }

        // Phase 2: switch exclusively to coherent WB-IS mapping (hCoh, wb=1, sh=3) and always
        // run both directions of the hardware IO-coherence proof:
        //   - Step 4 (CPU -> GPU): CPU writes S=0x2222xxxx without cleaning; GPU copies S -> D.
        //   - Step 5/6 (GPU -> CPU): CPU loads all 64 cache lines of T=0x4444xxxx into hot L1D,
        //     GPU overwrites T with R=0x3333xxxx, and CPU reads T without dc ivac. Only genuine
        //     hardware cache snooping can invalidate CPU L1D so wrCpu == 1024.
        if (!st) st = vm->map(&mem, 0u, kIovaCoh, 3u, 1u, 3u, &hCoh);
        if (!st) {
            for (unsigned i = 0; i < 1024u; ++i) {
                S[i] = 0x11110000u | i;
                D[i] = 0u;
                R[i] = 0x33330000u | i;
                T[i] = 0x44440000u | i;
            }
            st = NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
            for (unsigned i = 0; i < 1024u; ++i) S[i] = 0x22220000u | i;
            __asm__ volatile("dsb sy" ::: "memory");
        }
        if (!st) {
            step = 4u;
            if (gpuCopyPage(kIovaCoh, kIovaCoh + 4096u)) {
                step = 5u;
                d0 = D[0];
                for (unsigned i = 0; i < 1024u; ++i) rdCpu += (D[i] == (0x22220000u | i));
                if (readDramPage(phys[1], words)) {
                    for (unsigned i = 0; i < 1024u; ++i) {
                        rdNew += (words[i] == (0x22220000u | i));
                        rdOld += (words[i] == (0x11110000u | i));
                    }
                }
            }
        }
        if (!st && step == 5u) st = NativeAdrenoMaintainOwnedPages(const_cast<uint32_t *>(T), 4096u, NativeAdrenoClean);
        uint32_t touch = 0u;
        for (unsigned i = 0; i < 1024u; ++i) touch += T[i];
        __asm__ volatile("dsb sy" ::: "memory");
        if (!st && step == 5u && gpuCopyPage(kIovaCoh + 8192u, kIovaCoh + 12288u)) {
            step = 6u;
            t0 = T[0];
            for (unsigned i = 0; i < 1024u; ++i) wrCpu += (T[i] == (0x33330000u | i));
            if (readDramPage(phys[3], words)) {
                for (unsigned i = 0; i < 1024u; ++i) wrDram += (words[i] == (0x33330000u | i));
            }
        }
        (void)touch;
        pass = (step == 6u) && (rdNew == 1024u) && (rdCpu == 1024u) && (wrCpu == 1024u) && (wrDram == 1024u);
    }
    if (hNc) (void)vm->unmap(hNc);
    if (hCoh) (void)vm->unmap(hCoh);
    if (buf) (void)NativeAdrenoMaintainOwnedPages(buf, kBytes, NativeAdrenoCleanInvalidate);
    (void)mem.release();
    if (buf) IOFreeAligned(buf, kBytes);
    native_adreno_io_coherent = pass ? 1u : 0u;
    unsigned walk = 1u;
    PE_parse_boot_argn("gpu-walk", &walk, sizeof(walk));
    native_adreno_walk_coherent[0] = (pass && walk && yogaWalkProbe(vm)) ? 1u : 0u;
    IOLog("Yoga GPU coherence: d=%u/64 dg=%u/64 r=%u/%u rc=%u w=%u/%u st=0x%x k=%u dnc0=%x d0=%x t0=%x w0=%x bpar=%llx dpar=%llx -> io=%u owned=%u walk=%u\n",
          dirtyLines, dirtyGpu, rdNew, rdOld, rdCpu, wrCpu, wrDram, unsigned(st), step,
          dnc0, d0, t0, w0,
          static_cast<unsigned long long>(bufPar), static_cast<unsigned long long>(dramPar),
          native_adreno_io_coherent, native_adreno_owned_coherent, native_adreno_walk_coherent[0]);
}

uint32_t cb0Fsr() {
    if (!gSmmu || !gCtxReport.id1) return 0xffffffffu;
    const uint32_t id1 = gCtxReport.id1;
    const size_t page = (id1 >> 31) ? 0x10000u : 0x1000u;
    const size_t bank0 = page << (((id1 >> 28) & 7u) + 1u);
    if (bank0 + 0x5cu > kSmmuSize) return 0xffffffffu;
    uint32_t v = 0xffffffffu;
    uint64_t esr = 0;
    (void)yoga_safe_mmio_rd32(gSmmu + (bank0 + 0x58u) / 4u, &v, &esr);
    return v;
}

void gpuSetActlr() {
    const uint32_t id1 = gCtxReport.id1;
    if (!gSmmu || !id1) return;
    const size_t page = (id1 >> 31) ? 0x10000u : 0x1000u;
    const size_t bank0 = page << (((id1 >> 28) & 7u) + 1u);
    if (bank0 + 0x800u > kSmmuSize) return;
    uint64_t esr = 0;
    uint32_t v = 0;
    (void)yoga_safe_mmio_wr32(gSmmu + (bank0 + 0x004u) / 4u, 0x301u, &esr);
    (void)yoga_safe_mmio_wr32(gSmmu + (bank0 + 0x618u) / 4u, 0u, &esr);
    (void)yoga_safe_mmio_wr32(gSmmu + (bank0 + 0x7f0u) / 4u, 0u, &esr);
    for (unsigned i = 0; i < 1000u; ++i) {
        if (!yoga_safe_mmio_rd32(gSmmu + (bank0 + 0x7f4u) / 4u, &v, &esr) || !(v & 1u)) break;
        IODelay(1);
    }
}

void yogaGpuHwInit() {
    gpuWr(A740_GBIF_HALT, 0u);
    (void)gpuRd(A740_GBIF_HALT);
    gpuWr(A740_RBBM_GBIF_HALT, 0u);
    (void)gpuRd(A740_RBBM_GBIF_HALT);
    gpuWr(A740_RBBM_SECVID_TSB_CNTL, 0u);
    gpuWr64(A740_RBBM_SECVID_TSB_TRUSTED_BASE, 0ull);
    gpuWr(A740_RBBM_SECVID_TSB_TRUSTED_SIZE, 0u);

    // a6xx_set_hwcg(true): Linux a7xx_catalog.c uses a740_hwcg + 0x00020202 for 0x43050c01.
    gpuWr(A740_GPU_GMU_AO_GMU_CGC_MODE_CNTL, 0x00020202u);
    gpuWr(A740_GPU_GMU_AO_GMU_CGC_DELAY_CNTL, 0x10111u);
    gpuWr(A740_GPU_GMU_AO_GMU_CGC_HYST_CNTL, 0x5555u);
    if (gpuRd(A740_RBBM_CLOCK_CNTL) != 0x8aa8aa82u) {
        for (unsigned i = 0; i < NATIVE_ADRENO_A740_HWCG_COUNT; ++i) {
            gpuWr(NativeAdrenoA740Hwcg[i][0], NativeAdrenoA740Hwcg[i][1]);
        }
        gpuWr(A740_RBBM_CLOCK_CNTL, 0x8aa8aa82u);
    }

    gpuWr(A740_RBBM_GBIF_CLIENT_QOS_CNTL, 0x02120212u);
    gpuWr(A740_UCHE_GBIF_GX_CONFIG, 0x010240e0u);
    gpuWr(A740_RBBM_PERFCTR_GPU_BUSY_MASKED, 0xffffffffu);
    gpuWr64(A740_UCHE_TRAP_BASE, 0x1fffffffff000ull);
    gpuWr64(A740_UCHE_WRITE_THRU_BASE, 0x1fffffffff000ull);
    gpuWr64(A740_UCHE_GMEM_RANGE_MIN, 0x01000000ull);
    gpuWr64(A740_UCHE_GMEM_RANGE_MAX, 0x01000000ull + 3ull * 0x100000ull - 1ull);
    gpuWr(A740_UCHE_CACHE_WAYS, 1u << 23);
    gpuWr(A740_CP_AHB_CNTL, 1u);
    gpuWr(A740_RBBM_PERFCTR_CNTL, 1u);
    gpuWr(0x08d0u /* CP_PERFCTR_CP_SEL(0) */, 0u /* PERF_CP_ALWAYS_COUNT */);
    gpuWr(A740_RBBM_INTERFACE_HANG_INT_CNTL, (1u << 30) | 0x00cfffffu);
    gpuWr(A740_UCHE_CLIENT_PF, (1u << 7) | 1u);
    // Linux a6xx_gpu.c:1364 adreno_is_x185() bicubic weights table (TPL1_BICUBIC_WEIGHTS_TABLE 0..4).
    gpuWr(0xb608u, 0u);
    gpuWr(0xb609u, 0x3fe05ff4u);
    gpuWr(0xb60au, 0x3fa0ebeeu);
    gpuWr(0xb60bu, 0x3f5193edu);
    gpuWr(0xb60cu, 0x3f0243f0u);

    // a6xx_set_cp_protect: Linux a7xx_catalog.c uses a730_protect for 0x43050c01.
    gpuWr(A740_CP_PROTECT_CNTL, (1u << 0) | (1u << 1) | (1u << 3));
    for (unsigned i = 0; i < NATIVE_ADRENO_A740_PROTECT_COUNT; ++i) {
        gpuWr(A740_CP_PROTECT + NativeAdrenoA740Protect[i][0], NativeAdrenoA740Protect[i][1]);
    }
    gpuWr(A740_UCHE_CMDQ_CONFIG, (6u << 16) | (6u << 12) | (9u << 8) | (1u << 3) | (1u << 2) | 2u);
    gpuWr(A740_CP_APRIV_CNTL, 0x6fu);
    gpuWr(A740_CP_BV_APRIV_CNTL, 0x0fu);
    gpuWr(A740_CP_LPAC_APRIV_CNTL, 0x0fu);
    gpuWr(A740_RB_CMP_DBG_ECO_CNTL, gpuRd(A740_RB_CMP_DBG_ECO_CNTL) | (1u << 11));

    // UBWC 4.0, HBB 16, swizzle levels 2+3, macrotile 8-channel (ubwc_config.c x1e80100).
    gpuWr(A740_RB_NC_MODE_CNTL, (1u << 11) | (1u << 4) | (3u << 1));
    gpuWr(A740_TPL1_NC_MODE_CNTL, 3u << 1);
    gpuWr(A740_SP_NC_MODE_CNTL, (2u << 4) | (3u << 1));
    for (uint32_t pipe = 1u; pipe <= 2u; ++pipe) {
        gpuWr(A740_CP_APERTURE_CNTL_HOST, pipe << 12);
        gpuWr(A740_GRAS_NC_MODE_CNTL, 3u << 5);
    }
    gpuWr(A740_CP_APERTURE_CNTL_HOST, 0u);
    gpuWr(A740_UCHE_MODE_CNTL, 3u << 21);
    gpuWr(A740_RBBM_NC_MODE_CNTL, 1u);
    // a6xx_preempt_hw_init baseline (RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE + CP_CONTEXT_SWITCH_SMMU_INFO).
    gpuWr(0x8e50u, 1u);
    gpuWr64(0x08a1u, 0ull);

    gpuWr(A740_RBBM_INT_CLEAR_CMD, 0xffffffffu);
    gpuWr(A740_RBBM_INT_0_MASK, 0x33d283c2u);
    gpuWr64(A740_CP_SQE_INSTR_BASE, gGpuBuffers[0].iova);
}

IOReturn yogaGpuRestart(void *, NativeAdrenoRing *ring, uint32_t completed) {
    ++gRestartCount;
    if (!ring) return kIOReturnBadArgument;
    if ((gpuRd(kGmuSptpracPwr) & 3u) == 0u) gpuWr(A740_CP_SQE_CNTL, 3u);
    IOReturn status = ring->busHalt(true, 1000000u);
    if (status) return status;
    gpuWr(A740_RBBM_SW_RESET_CMD, 1u);
    (void)gpuRd(A740_RBBM_SW_RESET_CMD);
    IODelay(100);
    gpuWr(A740_RBBM_SW_RESET_CMD, 0u);
    (void)gpuRd(A740_RBBM_SW_RESET_CMD);
    IODelay(1);

    yogaGpuHwInit();
    status = ring->restart(completed);
    if (status) return status;
    gpuWr64(A740_CP_BV_RB_RPTR_ADDR, gGpuBuffers[2].iova + 8u);
    gpuWr(A740_CP_SQE_CNTL, 1u);
    const NativeAdrenoRingIo rio{nullptr, ringWrite, ringRead, ringBarrier, nullptr, nullptr};
    const NativeAdrenoCpInitConfig cfg{gGpuBuffers[0].iova, gGpuBuffers[3].iova, 1u};
    const NativeAdrenoRingClock clk{nullptr, ringNow, ringIdle};
    NativeAdrenoCpInit init;
    uint32_t fence = 0;
    status = init.run(&rio, ring, &cfg, &fence, false);
    if (status) return status;
    status = ring->idle(&clk, 1000000u);
    if (!status) {
        if (gZapLoaded) {
            uint32_t secWords[2] = {};
            if (AdrenoPM4Type7(0x66u, 1u, &secWords[0]) != AdrenoPM4Success) return kIOReturnInternalError;
            status = ring->submitUnfenced(secWords, 2u);
            if (!status) status = ring->idle(&clk, 1000000u);
        } else {
            gpuWr(A740_RBBM_SECVID_TRUST_CNTL, 0u);
        }
    }
    return status;
}

IOReturn wcall(IOUserClient *uc, uint32_t method, const void *in, void *out) {
    IOExternalMethodArguments a{};
    a.version = kIOExternalMethodArgumentsCurrentVersion;
    a.selector = method;
    const size_t is = NativeAdrenoUserClient::inputSize(method);
    const size_t os = NativeAdrenoUserClient::outputSize(method);
    a.structureInput = is ? in : nullptr;
    a.structureInputSize = static_cast<uint32_t>(is);
    a.structureOutput = os ? out : nullptr;
    a.structureOutputSize = static_cast<uint32_t>(os);
    return uc->externalMethod(method, &a, nullptr, nullptr, nullptr);
}

// End-to-end kernel verification through the published NativeAdrenoGpu user client:
// exercises per-process SMMU TTBR0 creation/switching, BO alloc/map/CPU-map, IB submit,
// CP_MEM_WRITE execution, fence wait, readback, and clean client teardown.
void runPublishedSelfTest(IOService *svc) {
    if (!svc) return;
    IOUserClient *uc = nullptr;
    // Open with NativeAdrenoPluginOpenType ('AG' = 0x4147), matching NativeAdrenoPublish.cpp.
    IOReturn st = svc->newUserClient(kernel_task, nullptr, 0x4147u, nullptr, &uc);
    if (st || !uc) {
        IOLog("Yoga GPU selftest: newUserClient failed=0x%x\n", unsigned(st));
        return;
    }
    NativeAdrenoAbiParams params{};
    NativeAdrenoAbiDeviceInfo info{};
    NativeAdrenoAbiBoAlloc alloc{4096u, 12u, 0u};
    NativeAdrenoAbiBoAllocReply ib{}, tgt{};
    NativeAdrenoAbiBoMapReply mr{};
    NativeAdrenoAbiBoCpuMapReply crIb{}, crTgt{};
    IOMemoryDescriptor *desc[2] = {};
    IOMemoryMap *maps[2] = {};
    uint32_t got[3] = {};
    uint32_t fence = 0;
    uint64_t boPar = 1ull;
    int stage = 0;

    st = wcall(uc, NativeAdrenoMethodQuery, nullptr, &params);
    if (!st) { stage = 1; st = wcall(uc, NativeAdrenoMethodGetDeviceInfo, nullptr, &info); }
    if (!st) { stage = 2; st = wcall(uc, NativeAdrenoMethodBoAlloc, &alloc, &ib); }
    if (!st) { stage = 3; st = wcall(uc, NativeAdrenoMethodBoAlloc, &alloc, &tgt); }

    const uint64_t ibIova = GpuClientVaStart + 0x4000ull;
    const uint64_t tgtIova = GpuClientVaStart + 0x5000ull;
    if (!st) {
        stage = 4;
        const NativeAdrenoAbiBoMap m{ib.handle, ibIova, 1u, 0u, 2u, 0u};
        st = wcall(uc, NativeAdrenoMethodBoMap, &m, &mr);
    }
    if (!st) {
        stage = 5;
        const NativeAdrenoAbiBoMap m{tgt.handle, tgtIova, 3u, 0u, 2u, 0u};
        st = wcall(uc, NativeAdrenoMethodBoMap, &m, &mr);
    }
    if (!st) {
        stage = 6;
        const NativeAdrenoAbiBoCpuMap cm{ib.handle};
        st = wcall(uc, NativeAdrenoMethodBoCpuMap, &cm, &crIb);
    }
    if (!st) {
        stage = 7;
        const NativeAdrenoAbiBoCpuMap cm{tgt.handle};
        st = wcall(uc, NativeAdrenoMethodBoCpuMap, &cm, &crTgt);
    }
    if (!st) {
        stage = 8;
        const uint32_t tokens[2] = {crIb.token, crTgt.token};
        for (int i = 0; i < 2 && !st; ++i) {
            IOOptionBits opt = 0;
            st = uc->clientMemoryForType(tokens[i], &opt, &desc[i]);
            if (!st && desc[i]) {
                maps[i] = desc[i]->createMappingInTask(kernel_task, 0, opt);
                if (!maps[i]) st = kIOReturnNoMemory;
            }
        }
    }
    if (!st) {
        stage = 9;
        auto *iw = reinterpret_cast<volatile uint32_t *>(maps[0]->getVirtualAddress());
        auto *tw = reinterpret_cast<volatile uint32_t *>(maps[1]->getVirtualAddress());
        tw[0] = 0xdeadbeefu;
        tw[1] = 0xdeadbeefu;
        tw[2] = 0xdeadbeefu;
        uint32_t hdr = 0;
        if (AdrenoPM4Type7(0x3du, 3u, &hdr) != AdrenoPM4Success) {
            st = kIOReturnInternalError;
        } else {
            const uint32_t vals[3] = {0x0badc0deu, 0xfeed0001u, 0x600d0003u};
            for (unsigned i = 0; i < 3u; ++i) {
                iw[i * 4u + 0u] = hdr;
                iw[i * 4u + 1u] = static_cast<uint32_t>((tgtIova + i * 4u) & 0xffffffffu);
                iw[i * 4u + 2u] = static_cast<uint32_t>((tgtIova + i * 4u) >> 32);
                iw[i * 4u + 3u] = vals[i];
            }
            __asm__ volatile("dsb sy" ::: "memory");
            boPar = readParEl1(iw);

            NativeAdrenoAbiSubmit sub{};
            sub.buffer_count = 1u;
            sub.queue = 0u;
            sub.buffers[0] = {ib.handle, ibIova, 12u * 4u};
            NativeAdrenoAbiSubmitReply srep{};
            st = wcall(uc, NativeAdrenoMethodSubmit, &sub, &srep);
            if (!st) {
                stage = 10;
                fence = static_cast<uint32_t>(srep.fence);
                const NativeAdrenoAbiWaitFence wf{srep.fence, 500000000ull};
                st = wcall(uc, NativeAdrenoMethodWaitFence, &wf, nullptr);
            }
            __asm__ volatile("dsb sy" ::: "memory");
            got[0] = tw[0];
            got[1] = tw[1];
            got[2] = tw[2];
            if (st && gSurface) {
                uint32_t stall[NativeAdrenoRingStallWords] = {};
                const IOReturn stallSt = gRing.stallState(stall);
                IOLog("Surface GPU selftest stall: st=%x rbbm=%x/%x int0=%x br_hwf=%x br_pipe=%x r=%x w=%x ib1=%x:%x rem=%x sw=%u/%u/%u\n",
                      unsigned(stallSt), stall[0], stall[1], stall[4], stall[5], stall[6], stall[8], stall[9],
                      stall[11], stall[10], stall[12], native_adreno_table_switches[0],
                      native_adreno_table_switches[1], native_adreno_table_switches[2]);
            } else if (st) {
                gpuWr(A740_CP_SQE_STAT_ADDR, 0u);
                const uint32_t sqePc = gpuRd(A740_CP_SQE_STAT_DATA);
                gpuWr(A740_CP_SQE_STAT_ADDR, 1u);
                const uint32_t sqeOp = gpuRd(A740_CP_SQE_STAT_DATA);
                gpuWr(0x0a87u /* CP_BV_SQE_STAT_ADDR */, 0u);
                const uint32_t bvPc = gpuRd(0x0a88u /* CP_BV_SQE_STAT_DATA */);
                gpuWr(0x0a87u, 1u);
                const uint32_t bvOp = gpuRd(0x0a88u);
                auto *mp = reinterpret_cast<const volatile uint32_t *>(gGpuCpu[2]);
                uint64_t ttbr0 = 0;
                if (NativeAdrenoGpuContext *ctx = NativeAdrenoGpuContextObject()) (void)ctx->readTtbr0(&ttbr0);
                IOLog("Yoga GPU selftest stall: rbbm=%x hwf=%x int0=%x r=%x w=%x bvr=%x mp=%x/%x/%x/%x sqe=%x/%x bv=%x/%x ttbr=%llx sw=%u/%u/%u\n",
                      gpuRd(A740_RBBM_STATUS), gpuRd(A740_CP_HW_FAULT), gpuRd(A740_RBBM_INT_0_STATUS),
                      gpuRd(A740_CP_RB_RPTR), gpuRd(A740_CP_RB_WPTR), gpuRd(0x0a66u),
                      mp[0], mp[1], mp[2], mp[3], sqePc, sqeOp, bvPc, bvOp,
                      static_cast<unsigned long long>(ttbr0),
                      native_adreno_table_switches[0], native_adreno_table_switches[1], native_adreno_table_switches[2]);
                IOLog("Yoga GPU selftest extra: cpint=%x cpst1=%x prot=%x bvprot=%x bvhwf=%x trust=%x ap=%x/%x/%x/%x\n",
                      gpuRd(A740_CP_INTERRUPT_STATUS), gpuRd(0x0825u), gpuRd(0x0824u),
                      gpuRd(0x0a61u), gpuRd(0x0a64u), gpuRd(A740_RBBM_SECVID_TRUST_CNTL),
                      native_adreno_cp_aperture[0], native_adreno_cp_aperture[1],
                      native_adreno_cp_aperture[2], native_adreno_cp_aperture[3]);
            } else {
                stage = 11;
                if (got[0] != vals[0] || got[1] != vals[1] || got[2] != vals[2]) {
                    st = kIOReturnError;
                }
            }
        }
    }

    for (int i = 0; i < 2; ++i) {
        if (maps[i]) maps[i]->release();
        if (desc[i]) desc[i]->release();
    }
    uc->clientClose();
    uc->release();

    IOLog("Yoga GPU selftest: st=0x%x stage=%d chip=%x ias=%u oas=%u fence=%u got=%x/%x/%x tbl=%u fsr=%x bo_par=%llx\n",
          unsigned(st), stage, info.chip_id, params.input_bits, params.output_bits,
          fence, got[0], got[1], got[2], gSubmit.tableMode(), cb0Fsr(),
          static_cast<unsigned long long>(boPar));
}

void publishMetalAccelerator() {
    gMetalStage = 1u;
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
    gMetalKext = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily");
    if (gMetalKext) {
        gMetalStatus = gMetalKext;
        return;
    }
    const OSSymbol *name = OSSymbol::withCString("IOAccelerator");
#else
    gMetalKext = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
    if (gMetalKext) {
        gMetalStatus = gMetalKext;
        return;
    }
    const OSSymbol *name = OSSymbol::withCString("IOAcceleratorES");
#endif
    const OSMetaClass *parent = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!parent || parent->getClassSize() != 136u) {
        gMetalStatus = kIOReturnNotFound;
        return;
    }
    gMetalStage = 2u;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        gMetalStatus = kIOReturnNoResources;
        return;
    }
    native_adreno_accelerator_static_init();
    gMetalStatus = OSMetaClass::postModLoad(handle);
    if (gMetalStatus) return;
    if (native_adreno_accelerator_instance_size() != 136u) {
        gMetalStatus = kIOReturnInvalid;
        return;
    }
    gMetalStage = 3u;
    IOService *accelerator = native_adreno_accelerator_allocate();
    if (!accelerator) {
        gMetalStatus = kIOReturnNoMemory;
        return;
    }
    if (!accelerator->init()) {
        accelerator->release();
        gMetalStatus = kIOReturnError;
        return;
    }
    // Which Metal plugin user space loads. The everyday one is AdrenoMetal over Turnip (NativeAdrenoMetal.bundle). With
    // metal:1 in surface-on (or surface-metal=1) it is the native one, NativeMetal built for the X2-45
    // (NMAdrenoMetal.bundle, tools/build-native-metal.py): the same kernel service and tunnel, another bundle of the
    // same payload, chosen by the start's list. On the device since builds 1621796 and 9366261 (no garbled picture); the start
    // under test names it since 2026-12-29, the everyday entry not yet.
    const bool nativeMetal = surfaceSwitch("metal") == 1u;
    accelerator->setProperty("MetalPluginName", nativeMetal ? "NMAdrenoMetal" : "NativeAdrenoMetal");
    accelerator->setProperty("NativeSandboxGrantProcess", "*");
    accelerator->setProperty("MetalPluginClassName", nativeMetal ? "NMAdrenoMetalDevice" : "NativeAdrenoMetalDevice");
    IOLog("Surface GPU live: Metal plugin %s\n", nativeMetal ? "NMAdrenoMetal (native)" : "NativeAdrenoMetal (Turnip)");
    accelerator->setProperty("IOGLBundleName", "AppleMetalOpenGLRenderer");
    gMetalStage = 4u;
    IOService *attachParent = native_adreno_published_service();
    if (!attachParent) attachParent = IOService::getPlatform();
    if (!accelerator->attach(attachParent)) {
        accelerator->release();
        gMetalStatus = kIOReturnNotAttached;
        return;
    }
    accelerator->registerService();
    gMetalRegistered = 1u;
    gMetalStage = 5u;
    gMetalStatus = kIOReturnSuccess;
}

}  // namespace

// What the GPU's units do with their time. The counters and events are those of Linux's a8xx_perfcntrs (registers in a6xx.xml, A8XX):
// one counter a row, selected once the core runs (selectUnits) and read as a difference by the status report. CP counter 0 counts
// every core cycle (hwInitRegs), so cycles over microseconds is the clock the core really runs at.
struct SurfaceUnitCounter { uint16_t select, counter; uint8_t event, pipe; const char *name; };
static const SurfaceUnitCounter kSurfaceUnits[] = {
    {0xae80u, 0x026eu, 1u, 1u, "sp_busy"},      {0xae81u, 0x0270u, 2u, 1u, "sp_alu"},      {0xae82u, 0x0272u, 4u, 1u, "sp_wait_tp"},
    {0xae83u, 0x0274u, 5u, 1u, "sp_wait_uche"}, {0xae84u, 0x0276u, 6u, 1u, "sp_wait_rb"},  {0xae85u, 0x0278u, 7u, 1u, "sp_idle"},
    {0xae86u, 0x027au, 44u, 1u, "fs_instr"},    {0xae87u, 0x027cu, 37u, 1u, "fs_tex"},     {0xae88u, 0x027eu, 56u, 1u, "cs_instr"},
    {0xb620u, 0x0256u, 1u, 1u, "tp_busy"},      {0xb621u, 0x0258u, 2u, 1u, "tp_wait_uche"}, {0xb622u, 0x025au, 11u, 1u, "tp_pixels"},
    {0x8e10u, 0x029eu, 1u, 1u, "rb_busy"},      {0x8e11u, 0x02a0u, 6u, 1u, "rb_wait_sp"},  {0x8e12u, 0x02a2u, 8u, 1u, "rb_wait_ccu"},
    {0x8e13u, 0x02a4u, 24u, 1u, "rb_2d"},       {0x8e18u, 0x020cu, 1u, 1u, "ccu_busy"},
    {0x0e20u, 0x0226u, 1u, 0u, "uche_busy"},    {0x0e21u, 0x0228u, 7u, 0u, "mem_lat_cycles"}, {0x0e22u, 0x022au, 8u, 0u, "mem_lat_n"},
};
static constexpr unsigned kSurfaceUnitCount = sizeof(kSurfaceUnits) / sizeof(kSurfaceUnits[0]);
static bool gSurfaceUnitsOn;
extern "C" {
extern volatile uint32_t native_adreno_job_time[8];
extern volatile uint32_t native_adreno_hang_checks, native_adreno_hang_job[6], native_adreno_hang_ib[2][4 + NativeAdrenoHangTail];
extern volatile uint64_t native_adreno_slow_jobs[16][8];
}

static uint64_t surfaceCounter(uint32_t at) {
    const uint32_t low = gpuRd(at), high = gpuRd(at + 1u);
    return uint64_t(low) | uint64_t(high) << 32;
}

static void surfaceSelectUnits() {
    for (const auto &unit : kSurfaceUnits) {
        gpuWr(0x0081cu, uint32_t(unit.pipe) << 12);     // CP aperture of the host: 1 the BR pipe, 0 none
        gpuWr(unit.select, unit.event);
    }
    gpuWr(0x0081cu, 0u);
    gSurfaceUnitsOn = true;
}

static void surfaceUnitReport() {
    if (!gSurfaceUnitsOn) return;
    static uint64_t before[kSurfaceUnitCount], cyclesBefore, usBefore;
    // a8xx_perfcntr_flush: the units keep the newest counts to themselves until told to hand them over.
    gpuWr(0x0044cu, 1u);
    gpuWr(0x005ebu, 1u);
    unsigned waited = 0;
    while (!(gpuRd(0x001a1u) & 1u) && waited < 1000u) { IODelay(10); ++waited; }
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    const uint64_t us = ns / 1000ull, cycles = surfaceCounter(0x001b0u);
    char text[240];         // one IOLog line; the first half of the units goes out when the second begins
    int at = 0;
    text[0] = '\0';
    for (unsigned n = 0; n < kSurfaceUnitCount; ++n) {
        if (n && n % 7u == 0u) {
            IOLog("Yoga GPU units:%s\n", text);
            at = 0;
            text[0] = '\0';
        }
        const uint64_t value = surfaceCounter(kSurfaceUnits[n].counter), more = value >= before[n] ? value - before[n] : value;     // cleared with the core's power
        before[n] = value;
        const int room = static_cast<int>(sizeof(text)) - 1 - at;
        const int w = room > 0 ? snprintf(text + at, static_cast<size_t>(room), " %s=%llu", kSurfaceUnits[n].name,
                                          static_cast<unsigned long long>(more / 1000ull)) : 0;
        if (w > 0) at += w < room ? w : room;
    }
    const uint64_t passed = us - usBefore, ran = cycles >= cyclesBefore ? cycles - cyclesBefore : cycles;
    // The first line is the time since the counters were selected; all numbers but us are thousands.
    IOLog("Yoga GPU units: us=%llu kcycles=%llu MHz=%llu flush=%u\n", static_cast<unsigned long long>(passed),
          static_cast<unsigned long long>(ran / 1000ull), static_cast<unsigned long long>(usBefore && passed ? ran / passed : 0ull), waited);
    IOLog("Yoga GPU units:%s\n", text);
    usBefore = us;
    cyclesBefore = cycles;
    // The driver's own time of each job on the GPU: how many, over 8, 16, 33 and 100 ms, the longest; then the newest slow ones
    // with the process that sent them.
    IOLog("Yoga GPU jobs: n=%u stamped=%u >8ms=%u >16=%u >33=%u >100=%u longest_us=%u\n", native_adreno_job_time[0],
          native_adreno_job_time[1], native_adreno_job_time[2], native_adreno_job_time[3], native_adreno_job_time[4],
          native_adreno_job_time[5], native_adreno_job_time[6]);
    const uint32_t slow = native_adreno_job_time[7];
    for (uint32_t k = 0; k < 6u && k < slow; ++k) {
        const volatile uint64_t *row = native_adreno_slow_jobs[(slow - 1u - k) & 15u];
        IOLog("Yoga GPU slow job: fence=%u pid=%u us=%llu ib_bytes=%llu ibs=%u submit_to_done_us=%llu\n", static_cast<uint32_t>(row[0]),
              static_cast<uint32_t>(row[3]), static_cast<unsigned long long>(row[1]), static_cast<unsigned long long>(row[2]),
              static_cast<unsigned>(row[0] >> 32) & 0xffu, static_cast<unsigned long long>(row[6]));
    }
}

extern "C" bool yoga_gpu_live_is_active(void) {
    return __atomic_load_n(&gLiveActive, __ATOMIC_ACQUIRE);
}

extern "C" void yoga_gpu_live_status_report(void) {
    uint32_t submitted = 0, retired = 0, closed = 0;
    const bool haveFences = native_adreno_fences(&submitted, &retired);
    const uint32_t opened = native_adreno_publish_stats(&closed);
    const auto &d = native_adreno_metal_diag;
    IOLog("Yoga GPU live: pub=%u metal=%u/%x reg=%u kext=%x fences=%u:%u/%u open=%u/%u/%u name=%u(%.16s) marks=%u start=%.16s rbbm=%x fsr=%x rst=%u\n",
          unsigned(gPublished), gMetalStage, unsigned(gMetalStatus), gMetalRegistered, unsigned(gMetalKext),
          unsigned(haveFences), submitted, retired,
          d.opens, opened, closed, d.name_reads, d.name_reader[0] ? d.name_reader : "-",
          d.marks_total, d.starter[0][0] ? d.starter[0] : "-",
          gpuRd(regRbbmStatus()), cb0Fsr(), gRestartCount);
    if (d.report[0] || d.report2[0]) {
        IOLog("Yoga Metal diag: r1='%.63s' r2='%.63s'\n", d.report, d.report2);
    }
    IOLog("Yoga GPU irq: st=%x rb=%x cnt=%u seen=%x rbbm_int=%x\n",
          gGpuIrqAttachSt, gGpuIrqReadback, gGpuIrqCount, gGpuIrqSeen, gpuRd(regInt0Status()));
    char mbuf[220];
    mbuf[0] = '\0';
    int mpos = 0;
    for (unsigned m = 1u; m < 20u && mpos < static_cast<int>(sizeof(mbuf)) - 28; ++m) {
        const uint32_t calls = native_adreno_method_stats[m][0];
        const uint32_t errs = native_adreno_method_stats[m][1];
        const uint32_t last = native_adreno_method_stats[m][2];
        if (!calls) continue;
        const size_t avail = sizeof(mbuf) - static_cast<size_t>(mpos);
        int w = errs
            ? snprintf(mbuf + mpos, avail, " m%u=%u/%u:%x", m, calls, errs, last)
            : snprintf(mbuf + mpos, avail, " m%u=%u", m, calls);
        if (w > 0) {
            const int rem = static_cast<int>(sizeof(mbuf)) - 1 - mpos;
            mpos += (w < rem) ? w : rem;
        }
    }
    if (mpos > 0) IOLog("Yoga GPU methods:%s\n", mbuf);
    // How fence waiters were woken (the driver's own counters, NativeAdrenoPublish.cpp): interrupts delivered, those with the
    // CP's fence bit, completion passes, waiters a pass woke, waits that slept, sleeps that ran to the caller's deadline, and
    // waiters that only the 500 ms periodic pass woke. Then the waits as callers saw them: count, total and longest in us.
    IOLog("Yoga GPU wake: irq=%llu fence=%llu pass=%llu woke=%llu slept=%llu deadline=%llu periodic=%llu | waits=%llu us=%llu longest_us=%llu\n",
          static_cast<unsigned long long>(native_adreno_fence_wake[0]), static_cast<unsigned long long>(native_adreno_fence_wake[1]),
          static_cast<unsigned long long>(native_adreno_fence_wake[2]), static_cast<unsigned long long>(native_adreno_fence_wake[3]),
          static_cast<unsigned long long>(native_adreno_fence_wake[4]), static_cast<unsigned long long>(native_adreno_fence_wake[5]),
          static_cast<unsigned long long>(native_adreno_fence_wake[6]), static_cast<unsigned long long>(native_adreno_wait_outer[0]),
          static_cast<unsigned long long>(native_adreno_wait_outer[1]), static_cast<unsigned long long>(native_adreno_wait_outer[3]));
    // Where the driver's own time went. Per method of NativeAdrenoABI.h: calls and the microseconds spent inside it. 5 Submit,
    // 6 WaitFence (the poll only; the sleep is counted in 'Yoga GPU wake'), 7 GetTimestamp, 19 SubmitManifest: the frame submit.
    {
        char tbuf[320];
        int tpos = 0;
        for (unsigned m = 1u; m < 20u && tpos < static_cast<int>(sizeof(tbuf)) - 36; ++m) {
            if (!native_adreno_method_stats[m][0]) continue;
            const int w = snprintf(tbuf + tpos, sizeof(tbuf) - static_cast<size_t>(tpos), " m%u=%u:%uus", m,
                                   native_adreno_method_stats[m][0], native_adreno_method_stats[m][3]);
            if (w > 0) tpos += (w < static_cast<int>(sizeof(tbuf)) - 1 - tpos) ? w : static_cast<int>(sizeof(tbuf)) - 1 - tpos;
        }
        if (tpos > 0) IOLog("Yoga GPU time:%s\n", tbuf);
    }
    // The two halves of a submit (patches/adreno740/0003): waiting for the fence the submit depends on, and the ring's own submit.
    IOLog("Yoga GPU submit: dep n=%llu us=%llu longest_us=%llu | ring n=%llu us=%llu longest_us=%llu\n",
          static_cast<unsigned long long>(native_adreno_submit_phase[0]), static_cast<unsigned long long>(native_adreno_submit_phase[1]),
          static_cast<unsigned long long>(native_adreno_submit_phase[2]), static_cast<unsigned long long>(native_adreno_submit_phase[3]),
          static_cast<unsigned long long>(native_adreno_submit_phase[4]), static_cast<unsigned long long>(native_adreno_submit_phase[5]));
    surfaceUnitReport();
    // CPU cache maintenance over memory the GPU reads or wrote: total and longest pass, bytes, passes; then passes and MiB by
    // phase (0 write, 1 allocate, 2 map, 3 submit, 4 complete, ...), and what surface-import-maint=0 left out.
    {
        const auto us = [](uint64_t ticks) { uint64_t ns = 0; absolutetime_to_nanoseconds(ticks, &ns); return ns / 1000ull; };
        IOLog("Yoga GPU maint: us=%llu longest_us=%llu MiB=%llu passes=%llu | phase 0=%llu/%lluM 1=%llu/%lluM 2=%llu/%lluM 3=%llu/%lluM 4=%llu/%lluM 5=%llu/%lluM | retire batches=%llu items=%llu waits=%llu | skipped=%llu/%lluM switch=%llu\n",
              static_cast<unsigned long long>(us(native_adreno_cache_stats[0])), static_cast<unsigned long long>(us(native_adreno_cache_stats[2])),
              static_cast<unsigned long long>(native_adreno_cache_stats[1] >> 20), static_cast<unsigned long long>(native_adreno_cache_stats[3]),
              static_cast<unsigned long long>(native_adreno_maint_phase[0][0]), static_cast<unsigned long long>(native_adreno_maint_phase[0][1] >> 10),
              static_cast<unsigned long long>(native_adreno_maint_phase[1][0]), static_cast<unsigned long long>(native_adreno_maint_phase[1][1] >> 10),
              static_cast<unsigned long long>(native_adreno_maint_phase[2][0]), static_cast<unsigned long long>(native_adreno_maint_phase[2][1] >> 10),
              static_cast<unsigned long long>(native_adreno_maint_phase[3][0]), static_cast<unsigned long long>(native_adreno_maint_phase[3][1] >> 10),
              static_cast<unsigned long long>(native_adreno_maint_phase[4][0]), static_cast<unsigned long long>(native_adreno_maint_phase[4][1] >> 10),
              static_cast<unsigned long long>(native_adreno_maint_phase[5][0]), static_cast<unsigned long long>(native_adreno_maint_phase[5][1] >> 10),
              static_cast<unsigned long long>(native_adreno_retire_unlocked[0]), static_cast<unsigned long long>(native_adreno_retire_unlocked[1]),
              static_cast<unsigned long long>(native_adreno_retire_unlocked[2]), static_cast<unsigned long long>(native_adreno_import_acquire_skip[1]),
              static_cast<unsigned long long>(native_adreno_import_acquire_skip[2] >> 10), static_cast<unsigned long long>(native_adreno_import_acquire_skip[0]));
    }
    if (native_adreno_import_diag[0] || native_adreno_import_diag[1]) {
        IOLog("Yoga GPU import: calls=%llu ref=%llu last=%x@%llu(%lluB@%llx) first=%x@%llu(%lluB) fail_pa=%llx+%llx\n",
              static_cast<unsigned long long>(native_adreno_import_diag[0]),
              static_cast<unsigned long long>(native_adreno_import_diag[1]),
              static_cast<unsigned>(native_adreno_import_diag[2]),
              static_cast<unsigned long long>(native_adreno_import_diag[3]),
              static_cast<unsigned long long>(native_adreno_import_diag[4]),
              static_cast<unsigned long long>(native_adreno_import_diag[5]),
              static_cast<unsigned>(native_adreno_import_diag[6]),
              static_cast<unsigned long long>(native_adreno_import_diag[7]),
              static_cast<unsigned long long>(native_adreno_import_diag[8]),
              static_cast<unsigned long long>(native_adreno_import_fail_pa),
              static_cast<unsigned long long>(native_adreno_import_fail_offset));
    }
    if (native_adreno_map_fail[0][1] || native_adreno_window_overflow[0][0]) {
        IOLog("Yoga GPU mapfail: rc0=%x(%u) rc1=%x(%u) spans=%u objs=%u pfn=%x h=%u ovf=%u(%uK/%uM)\n",
              native_adreno_map_fail[0][0], native_adreno_map_fail[0][1],
              native_adreno_map_fail[1][0], native_adreno_map_fail[1][1],
              native_adreno_map_fail[5][0], native_adreno_map_fail[5][1],
              native_adreno_map_fail[6][0], native_adreno_map_fail[6][1],
              native_adreno_window_overflow[0][0], native_adreno_window_overflow[0][1],
              native_adreno_window_overflow[0][2]);
    }
}

extern "C" bool yoga_gpu_live_bringup(void) {
    if (gAttempted) return gLiveActive;
    gAttempted = true;

    native_adreno_vm_now_us = vmNowUs;

    gCcMap = mapRange(kGpuccBase, kGpuccSize, kIOMapInhibitCache, 0);
    gSmmuMap = mapRange(kSmmuBase, kSmmuSize, kIOMapInhibitCache, 0);
    gGpuMap = mapRange(kGpuBase, kGpuSize, kIOMapInhibitCache, 0);
    auto *cmdDbMap = mapRange(kCmdDbBase, kCmdDbSize, kIOMapWriteCombineCache, kIOMapReadOnly);

    bool dmaOk = gCcMap && gSmmuMap && gGpuMap && cmdDbMap &&
                 gCb1Pt.alloc(128u * 1024u, true) &&
                 gGmuMisc.alloc(64u * 1024u, true) &&
                 gIcache.alloc(YogaGpuBringup::kGmuIcacheSize, false);

    if (!dmaOk) {
        IOLog("Yoga GPU live: alloc/map failed cc=%u smmu=%u gpu=%u cmddb=%u\n",
              unsigned(gCcMap != nullptr), unsigned(gSmmuMap != nullptr),
              unsigned(gGpuMap != nullptr), unsigned(cmdDbMap != nullptr));
        if (cmdDbMap) cmdDbMap->release();
        return false;
    }

    gCc = reinterpret_cast<volatile uint32_t *>(gCcMap->getVirtualAddress());
    gSmmu = reinterpret_cast<volatile uint32_t *>(gSmmuMap->getVirtualAddress());
    gGpu = reinterpret_cast<volatile uint32_t *>(gGpuMap->getVirtualAddress());
    auto *cmdDb = reinterpret_cast<volatile const uint32_t *>(cmdDbMap->getVirtualAddress());

    IOLog("Yoga GPU live: begin (cc=%llx smmu=%llx gpu=%llx cmddb=%llx)\n",
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(gCc)),
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(gSmmu)),
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(gGpu)),
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(cmdDb)));

    // Step 1: Turn on CX GDSCR and keep it ON while GMU/GX stay live.
    const uint32_t cxBefore = gCc[0x9108u / 4u];
    const uint32_t hwBefore = gCc[0x953cu / 4u];
    if (cxBefore & 1u) {
        gCc[0x9108u / 4u] = cxBefore & ~1u;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    uint32_t hwDuring = gCc[0x953cu / 4u];
    unsigned polls = 0;
    for (; polls < 200u && !(hwDuring & (1u << 31)); ++polls) {
        IODelay(50);
        hwDuring = gCc[0x953cu / 4u];
    }
    if (!(hwDuring & (1u << 31))) {
        IOLog("Yoga GPU live: CX timeout before=%x/%x hw=%x polls=%u\n", cxBefore, hwBefore, hwDuring, polls);
        gCc[0x9108u / 4u] = cxBefore;
        __asm__ volatile("dsb sy" ::: "memory");
        cmdDbMap->release();
        return false;
    }

    // Step 2: Proven X1E GPUCC 8 clocks + SMMU CB1 + GMU CM3 + cmd-db + HFI + OOB GPU_SET -> GX ON (live).
    YogaGpuDmaArena arena = {};
    arena.cb1TablesVa = gCb1Pt.va;
    arena.cb1TablesPa = gCb1Pt.pa;
    arena.cb1TablesBytes = gCb1Pt.bytes;
    arena.gmuMiscVa = gGmuMisc.va;
    arena.gmuMiscPa = gGmuMisc.pa;
    arena.icacheVa = gIcache.va;
    arena.icacheBytes = gIcache.bytes;

    uint32_t gmuFwLen = 0u, sqeFwLen = 0u;
    const uint8_t *gmuFw = yoga_gen70500_gmu_fw(&gmuFwLen);
    const uint8_t *sqeFw = yoga_gen70500_sqe_fw(&sqeFwLen);

    YogaGpuBringupReport rep4 = {};
    YogaGpuBringup::run(
        arena,
        gmuFw, gmuFwLen,
        sqeFw, sqeFwLen,
        [](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= kGpuccSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(gCc + off / 4u, &v, &esr);
        },
        [](uint32_t off, uint32_t v, uint64_t &esr) {
            if (off >= kGpuccSize) { esr = 0; return false; }
            return yoga_safe_mmio_wr32(gCc + off / 4u, v, &esr);
        },
        [](uint32_t dw, uint32_t &v, uint64_t &esr) {
            if ((dw * 4u) >= kGpuSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(gGpu + dw, &v, &esr);
        },
        [](uint32_t dw, uint32_t v, uint64_t &esr) {
            if ((dw * 4u) >= kGpuSize) { esr = 0; return false; }
            return yoga_safe_mmio_wr32(gGpu + dw, v, &esr);
        },
        [](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= kSmmuSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(gSmmu + off / 4u, &v, &esr);
        },
        [](uint32_t off, uint32_t v, uint64_t &esr) {
            if (off >= kSmmuSize) { esr = 0; return false; }
            return yoga_safe_mmio_wr32(gSmmu + off / 4u, v, &esr);
        },
        [cmdDb](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= kCmdDbSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(cmdDb + off / 4u, &v, &esr);
        },
        [](uint32_t off) { return gIcache.pagePa(off); },
        [](const void *va, size_t len) { cleanVa(va, len); },
        [](unsigned us) { IODelay(us); },
        rep4,
        /*keepGmuLive=*/true);

    cmdDbMap->release();
    cmdDbMap = nullptr;

    IOLog("Yoga GPU live GMU: phase=%s faults=%u ver=%x hfi=%x err=%d oob=%x pwr=%x gx_on=%u rbbm=%x\n",
          rep4.phase, rep4.faultCount, rep4.coreFwVer, rep4.hfiStepMask, rep4.hfiLastErr,
          rep4.oobG2h, rep4.gxPwrStatus, unsigned(rep4.gxOn), rep4.rbbmStatus);

    if (!rep4.gxOn || rep4.faultCount != 0u) {
        gCc[0x9108u / 4u] = cxBefore;
        __asm__ volatile("dsb sy" ::: "memory");
        return false;
    }

    // Step 3: Upstream Adreno740 SMMU CB0 context (bank 0, ASID 2, SIDs 0 & 1) + 11 kernel BOs.
    // Default gpu-owned-coherent=1 on X1-85 (only effective after yogaCoherenceProbe proves IO coherence).
    unsigned wantOwnedCoherent = 1u;
    PE_parse_boot_argn("gpu-owned-coherent", &wantOwnedCoherent, sizeof(wantOwnedCoherent));
    native_adreno_owned_coherent = wantOwnedCoherent ? 1u : 0u;
    native_adreno_io_coherent = 0u;
    unsigned wantWc = 1u;
    PE_parse_boot_argn("gpu-wc", &wantWc, sizeof(wantWc));
    native_adreno_wc_enabled = wantWc ? 1u : 0u;
    native_adreno_diag = 0u;

    const IOReturn ctxSt = NativeAdrenoGpuContextBringup(
        reinterpret_cast<volatile uint8_t *>(gSmmuMap->getVirtualAddress()),
        kSmmuSize, 0u, 2u, 0u, 0u, 1u, 1u, nullptr, &gCtxReport);
    IOLog("Yoga GPU live CB0: st=0x%x step=%u prog=%u/%u route=%u/%u spans=%u id1=%x id2=%x\n",
          unsigned(ctxSt), gCtxReport.step, gCtxReport.program_status, gCtxReport.program_enabled,
          gCtxReport.route_status, gCtxReport.routes_verified, gCtxReport.spans,
          gCtxReport.id1, gCtxReport.id2);
    if (ctxSt) return false;

    gpuSetActlr();
    const IOReturn bufSt = NativeAdrenoGpuContextBuffers(gGpuBuffers);
    if (bufSt) {
        IOLog("Yoga GPU live: context buffers failed=0x%x\n", unsigned(bufSt));
        return false;
    }
    for (unsigned i = 0; i < GpuBufferCount; ++i) {
        IOMemoryDescriptor *m = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(gGpuBuffers[i].physical),
            gGpuBuffers[i].bytes, kIODirectionInOut);
        if (m) {
            gGpuMaps[i] = m->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
            m->release();
        }
        if (!gGpuMaps[i]) {
            IOLog("Yoga GPU live: map kernel BO %u failed\n", i);
            return false;
        }
        gGpuCpu[i] = reinterpret_cast<volatile uint8_t *>(gGpuMaps[i]->getVirtualAddress());
    }
    IOLog("Yoga GPU live BOs: pwrup_pa=%llx par=%llx\n",
          static_cast<unsigned long long>(gGpuBuffers[3].physical),
          static_cast<unsigned long long>(readParEl1(gGpuCpu[3])));

    // Step 4: Load gen70500_sqe.fw (skip 4-byte header dword) into GpuSqeIova (0x100000).
    if (sqeFwLen < 8u || sqeFwLen - 4u > gGpuBuffers[0].bytes) {
        IOLog("Yoga GPU live: SQE firmware size mismatch (%u > %llu)\n",
              sqeFwLen, static_cast<unsigned long long>(gGpuBuffers[0].bytes));
        return false;
    }
    for (uint32_t i = 4u; i < sqeFwLen; ++i) {
        gGpuCpu[0][i - 4u] = sqeFw[i];
    }
    __asm__ volatile("dsb sy" ::: "memory");

    // Step 5: A7xx / X1-85 hw_init + NativeAdrenoRing + pwrup_reglist + CP_ME_INIT + scratch proof.
    yogaGpuHwInit();

    static const NativeAdrenoRingIo rio{nullptr, ringWrite, ringRead, ringBarrier, nullptr, nullptr};
    static const NativeAdrenoRingCache rcache{nullptr, ringPublish, ringAcquire};
    native_adreno_fence_phys = gGpuBuffers[2].physical;

    const IOReturn ringSt = gRing.attach(
        &rio, &rcache,
        const_cast<uint8_t *>(gGpuCpu[1]), gGpuBuffers[1].bytes, gGpuBuffers[1].iova,
        const_cast<uint8_t *>(gGpuCpu[2]), gGpuBuffers[2].bytes, gGpuBuffers[2].iova);
    if (ringSt) {
        IOLog("Yoga GPU live: ring attach failed=0x%x\n", unsigned(ringSt));
        return false;
    }
    gRing.setTimeline(false);
    gpuWr64(A740_CP_BV_RB_RPTR_ADDR, gGpuBuffers[2].iova + 8u);
    gpuWr(A740_CP_SQE_CNTL, 1u);

    // Build into normal RAM and copy via volatile 32-bit stores so NativeAdrenoPwrupList::pack's
    // memset/bzero (DC ZVA) never executes on a WC/device mapping.
    uint32_t pwrupStage[GpuPageBytes / sizeof(uint32_t)] = {};
    size_t pwrupWritten = 0;
    const IOReturn pwSt = NativeAdrenoPwrupList::buildA740(
        ringRead, nullptr, reinterpret_cast<uint8_t *>(pwrupStage), sizeof(pwrupStage), &pwrupWritten);
    if (pwSt || pwrupWritten > gGpuBuffers[3].bytes) {
        IOLog("Yoga GPU live: pwrup list failed=0x%x written=%lu\n",
              unsigned(pwSt), static_cast<unsigned long>(pwrupWritten));
        return false;
    }
    auto *pwrupDst = reinterpret_cast<volatile uint32_t *>(gGpuCpu[3]);
    const size_t pwrupWords = (pwrupWritten + 3u) / 4u;
    for (size_t i = 0; i < pwrupWords; ++i) {
        pwrupDst[i] = pwrupStage[i];
    }
    __asm__ volatile("dsb sy" ::: "memory");

    const NativeAdrenoCpInitConfig cpCfg{gGpuBuffers[0].iova, gGpuBuffers[3].iova, 1u};
    static const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    uint32_t fence = 0, obs = 0;
    const IOReturn cpSt = gCpInit.run(&rio, &gRing, &cpCfg, &fence);
    const NativeAdrenoRingFence cpWait = cpSt ? NativeAdrenoRingFenceArgument
                                              : gRing.wait(fence, &clock, 200000u, &obs);
    if (cpSt || cpWait != NativeAdrenoRingFenceComplete) {
        IOLog("Yoga GPU live: CP init failed st=0x%x wait=%u obs=%u rbbm=%x hwf=%x fsr=%x\n",
              unsigned(cpSt), unsigned(cpWait), obs, gpuRd(A740_RBBM_STATUS),
              gpuRd(A740_CP_HW_FAULT), cb0Fsr());
        return false;
    }

    // Proof 1: CP_MEM_WRITE 0x5e9a740 into GpuScratchIova.
    auto *scratch = reinterpret_cast<volatile uint32_t *>(gGpuCpu[4]);
    scratch[0] = 0u;
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t words[4] = {};
    if (AdrenoPM4Type7(0x3du, 3u, &words[0]) != AdrenoPM4Success) return false;
    words[1] = static_cast<uint32_t>(gGpuBuffers[4].iova & 0xffffffffu);
    words[2] = static_cast<uint32_t>(gGpuBuffers[4].iova >> 32);
    words[3] = 0x5e9a740u;
    const IOReturn wrSt = gRing.submit(words, 4u, &fence);
    const NativeAdrenoRingFence wrWait = wrSt ? NativeAdrenoRingFenceArgument
                                              : gRing.wait(fence, &clock, 200000u, &obs);
    __asm__ volatile("dsb sy" ::: "memory");
    const uint32_t gotScratch = scratch[0];
    IOLog("Yoga GPU live CP: pwrup=%luB cp_ok=1 scratch=%x wr=%x/%u rbbm=%x fsr=%x\n",
          static_cast<unsigned long>(pwrupWritten), gotScratch, unsigned(wrSt),
          unsigned(wrWait), gpuRd(A740_RBBM_STATUS), cb0Fsr());
    if (wrSt || wrWait != NativeAdrenoRingFenceComplete || gotScratch != 0x5e9a740u) {
        return false;
    }

    // Step 6: Load Lenovo 83ED ZAP shader (PAS 13 + CP_SET_SECURE_MODE 0), attach IRQ,
    // prove IO-coherence, open CP SMMU aperture, verify 19.2 MHz counter, attach Submit & publish!
    yogaZapAndSecure();
    (void)gIrq.attach(&rio);
    (void)gIrq.programMask(nullptr);
    // Attach X1E GPU SPI 300 (INTID 332, IRQ_TYPE_LEVEL_HIGH) for IRQ-driven fence retirement.
    gGpuIrqAttachSt = static_cast<uint32_t>(
        armcpu_spi_attach(332u, false, yogaGpuIrq, nullptr, &gGpuIrqReadback, &gGpuIrqRouter));
    gGpuIrqAttached = (gGpuIrqAttachSt == 0u);
    {
        const uint32_t irqBefore = gGpuIrqCount;
        uint32_t nop = 0u;
        const bool nopOk = (AdrenoPM4Type7(0x10u, 0u, &nop) == AdrenoPM4Success) && cpFence(&nop, 1u);
        IODelay(1000);
        IOLog("Yoga GPU irq init: st=%x rb=%x rtr=%llx cnt=%u->%u nop=%u seen=%x\n",
              gGpuIrqAttachSt, gGpuIrqReadback, static_cast<unsigned long long>(gGpuIrqRouter),
              irqBefore, gGpuIrqCount, unsigned(nopOk), gGpuIrqSeen);
    }

    NativeAdrenoVm *vm = NativeAdrenoGpuContextVm();
    yogaCoherenceProbe(vm);
    yogaOpenCpAperture();

    static const NativeAdrenoTimeIo gCpTimerIo{nullptr, timerRead};
    static const NativeAdrenoTimeIo gGmuTimerIo{nullptr, gmuTimerRead};
    IOReturn timerSt = gTimer.attach(&gCpTimerIo, NativeAdrenoTimeCp);
    uint64_t t1 = 0, t2 = 0;
    const char *timerSrc = "cp";
    if (!timerSt) {
        (void)gTimer.read(&t1);
        IODelay(100);
        (void)gTimer.read(&t2);
        if (t1 == 0 || t2 < t1) {
            (void)gTimer.detach();
            timerSt = gTimer.attach(&gGmuTimerIo, NativeAdrenoTimeGmu);
            timerSrc = "gmu";
            t1 = t2 = 0;
            if (!timerSt) {
                (void)gTimer.read(&t1);
                IODelay(100);
                (void)gTimer.read(&t2);
            }
        }
    }

    const IOReturn subSt = vm ? gSubmit.attach(vm, &gRing) : kIOReturnNotReady;
    if (subSt) {
        IOLog("Yoga GPU live: submit attach failed=0x%x\n", unsigned(subSt));
        return false;
    }

    native_adreno_set_restart(yogaGpuRestart, nullptr);

    const unsigned ias = NativeAdrenoGpuContextInputBits();
    gYogaDeviceInfo.va_size = ias > 32u ? (1ull << ias) - GpuClientVaStart : 0ull;
    const IOReturn pubSt = native_adreno_publish(
        vm, &gSubmit, &gRing, &clock, timerSt ? nullptr : &gTimer,
        &gYogaDeviceInfo, ias, 40u);
    gPublished = (pubSt == kIOReturnSuccess);
    IOLog("Yoga GPU live publish: st=0x%x ias=%u tbl=%u timer=%s:%x ticks=%llu->%llu flags_coh=%u\n",
          unsigned(pubSt), ias, gSubmit.tableMode(), timerSrc, unsigned(timerSt),
          static_cast<unsigned long long>(t1), static_cast<unsigned long long>(t2),
          unsigned(NativeAdrenoUserClient::ownedCoherent()));
    if (!gPublished) return false;

    __atomic_store_n(&gLiveActive, true, __ATOMIC_RELEASE);

    // Step 7: Exercise published NativeAdrenoGpu user client (per-process SMMU TTBR0 + IB submit).
    runPublishedSelfTest(native_adreno_published_service());

    // Step 8: Publish AGXAccelerator (IOAccelerator) for macOS 27.3 Metal discovery.
    unsigned wantMetal = 0;
    PE_parse_boot_argn("gpu-metal", &wantMetal, sizeof(wantMetal));
    if (wantMetal == 1u) {
        publishMetalAccelerator();
        IOLog("Yoga Metal: stage=%u kext=0x%x status=0x%x reg=%u\n",
              gMetalStage, unsigned(gMetalKext), unsigned(gMetalStatus), gMetalRegistered);
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------
// Surface Pro 12-inch 2nd Edition: Adreno X2-45 (A8xx generation 2) on the generation-8 backend of the driver
// (patches/adreno740/0001-gen8-backend.patch). The GMU is started by SurfaceGpuGmu (mode 4, proven by boots
// 10-12) and left running; the core is initialised with the register sequence boot 13 proved, then handed to
// the driver's ring, CP init, interrupt, submit and publish objects in the order the X1E path above uses.
// ---------------------------------------------------------------------------------------------------------
namespace {

constexpr uint32_t kSurfaceCcSize = 0x0000a000u;
constexpr uint32_t kSurfaceGmuWindow = 0x00037000u;   // gmu@3d37000 in glymur.dtsi, relative to the GPU base

LiveDmaBuf gSurfaceGmuDebug;
IOMemoryMap *gSurfaceGccMap = nullptr;
IOMemoryMap *gSurfaceCxMap = nullptr;
SurfaceGmuReport gSurfaceGmuRep;
uint32_t gSurfaceGmemProtect = 0;
uint32_t gSurfaceStage = 0;        // last stage reached, for the periodic report
uint32_t gSurfaceRestartAsks = 0;

// Adreno X2-45: Linux a8xx_catalog.c entry 0x44060000 (three slices at most, 15.75 MiB GMEM) with the two
// slices this unit has enabled (CX_MISC_SLICE_ENABLE_FINAL = 3): chip id bits 7:4 carry the slice count and
// GMEM is two thirds, as a8xx_gpu_get_slice_info computes them. UBWC fields as programmed by hwInitRegs.
NativeAdrenoAbiDeviceInfo gSurfaceDeviceInfo = {
    0x44060020u,
    0x00a80000u,
    0x04000000ull,
    0x1fffffffff000ull,
    GpuClientVaStart,
    0,
    16u,
    6u,
    1u,
    5u,
    NativeAdrenoDeviceClientIova,
    0u,
};

// The chip's system cache for the GPU (switch gc): once the cache controller has the GPU's slice in use, the GPU's bus interface is
// told its number before every set-up of the core's registers, the first and the one after a restart of the core.
static unsigned gSurfaceCacheSlice1;
template <typename Wr, typename Rd>
static void surfaceCacheSlice(Wr &&wr, Rd &&rd) {
    if (!gSurfaceCacheSlice1) return;
    uint32_t cntl0 = 0, cntl1 = 0;
    SurfaceGpuGmu::cacheSliceRegs(wr, rd, gSurfaceCacheSlice1, cntl0, cntl1);
    if (ml_get_interrupts_enabled())                        // not in the start after a sleep, which runs with them masked
        IOLog("Surface GPU live: system cache slice %u named to the bus interface; read back %x %x\n", gSurfaceCacheSlice1 - 1u, cntl0, cntl1);
}

void surfaceStage(uint32_t n, const char *name) {
    gSurfaceStage = n;
    IOLog("Surface GPU live: stage %u %s\n", n, name);
}

int surfaceGmuTimerRead(void *, uint32_t reg, uint32_t *val) {
    // NativeAdrenoTimer's A8xx GMU offsets are byte offsets from the GMU register window.
    if (!gGpu || !val || (reg & 3u) || (kSurfaceGmuWindow + reg + 4u) > kGpuSize) return 1;
    uint64_t esr = 0;
    return yoga_safe_mmio_rd32(gGpu + (kSurfaceGmuWindow + reg) / 4u, val, &esr) ? 0 : 1;
}

volatile uint32_t gSurfaceRestarts = 0;

// The hung core before it is reset: which units say they are busy, and what the shader cores did in the 50 ms between two looks. A
// shader that never ends shows instructions going up; a core that waits for something shows none.
void surfaceDescribeHang() {
    const uint32_t before[3] = {gpuRd(kA8xxRbbmStatus), gpuRd(0x0013u), gpuRd(0x0015u)};
    if (gSurfaceUnitsOn) {
        static uint64_t first[kSurfaceUnitCount];
        auto flush = [] {
            gpuWr(0x0044cu, 1u);
            gpuWr(0x005ebu, 1u);
            for (unsigned waited = 0; !(gpuRd(0x001a1u) & 1u) && waited < 200u; ++waited) IODelay(10);
        };
        flush();
        for (unsigned n = 0; n < kSurfaceUnitCount; ++n) first[n] = surfaceCounter(kSurfaceUnits[n].counter);
        IOSleep(50);
        flush();
        char text[240];
        int at = 0;
        text[0] = '\0';
        for (unsigned n = 0; n < kSurfaceUnitCount; ++n) {
            const uint64_t more = surfaceCounter(kSurfaceUnits[n].counter) - first[n];
            const int room = static_cast<int>(sizeof(text)) - 1 - at;
            const int w = more && room > 0 ? snprintf(text + at, static_cast<size_t>(room), " %s=%llu", kSurfaceUnits[n].name,
                                                      static_cast<unsigned long long>(more)) : 0;
            if (w > 0) at += w < room ? w : room;
        }
        IOLog("Surface GPU hang: 50 ms of units:%s\n", at ? text : " none moved");
    }
    IOLog("Surface GPU hang: busy=%x/%x/%x then %x int0=%x global=%x gmu_pwr=%x\n", before[0], before[1], before[2], gpuRd(kA8xxRbbmStatus),
          gpuRd(kA8xxRbbmInt0Status), gpuRd(kA8xxCpIntStatusGlobal), gpuRd(SurfaceGpuGmu::kPwrClkStatus));
    IOLog("Surface GPU hang: pid=%u compositor=%u ibs=%u bytes=%u age_ms=%u\n", native_adreno_hang_job[1], native_adreno_hang_job[4],
          native_adreno_hang_job[2], native_adreno_hang_job[3], native_adreno_hang_job[5]);
    if (gSurfaceRestartAsks > 3u) return;                  // the commands of the first ones are enough
    for (unsigned level = 0; level < 2u; ++level) {
        const volatile uint32_t *ib = native_adreno_hang_ib[level];
        const uint32_t kept = ib[3] <= NativeAdrenoHangTail ? ib[3] : 0u;
        if (!kept) continue;
        IOLog("Surface GPU hang: IB%u at %x%08x, %u dwords, the last %u:\n", level + 1u, ib[1], ib[0], ib[2], kept);
        for (uint32_t n = 0; n < kept; n += 16u) {
            char line[160];
            int at = 0;
            line[0] = '\0';
            for (uint32_t k = n; k < kept && k < n + 16u; ++k)
                at += snprintf(line + at, sizeof(line) - static_cast<size_t>(at), " %x", ib[4u + k]);
            IOLog("Surface GPU IB%u %x:%s\n", level + 1u, ib[2] - kept + n, line);
        }
    }
}

// The core's registers, its ring and its command processor, after a reset (below) or with its power back after a sleep (surface_gpu_rest).
// `completed` is the fence the ring goes on from. Nothing in it sleeps. *step names what it was at when it failed.
IOReturn surfaceCoreAgain(NativeAdrenoRing *ring, uint32_t completed, bool *gated, const char **step) {
    auto wr = [](uint32_t dw, uint32_t v) { gpuWr(dw, v); };
    auto rd = [](uint32_t dw) { return gpuRd(dw); };
    surfaceCacheSlice(wr, rd);
    gSurfaceGmemProtect = SurfaceGpuGmu::hwInitRegs(wr, rd);
    gpuWr(kA8xxRbbmIntClear, 0xffffffffu);
    gpuWr(kA8xxRbbmInt0Mask, 0u);
    gpuWr64(SurfaceGpuGmu::kCpSqeInstrBase, gGpuBuffers[0].iova);
    gpuWr64(SurfaceGpuGmu::kCpAqeInstrBase0, gGpuBuffers[5].iova);
    *step = "ring";
    IOReturn status = ring->restart(completed);
    if (status) return status;
    gpuWr64(SurfaceGpuGmu::kCpRbRptrAddrBv, gGpuBuffers[2].iova + 8u);
    gpuWr(SurfaceGpuGmu::kCpSqeCntl, 1u);

    // CP_ME_INIT without a fence of its own: the numbers belong to the jobs that are replayed next.
    static const NativeAdrenoRingIo rio{nullptr, ringWrite, ringRead, ringBarrier, nullptr, nullptr};
    static const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    const NativeAdrenoCpInitConfig cfg{gGpuBuffers[0].iova, gGpuBuffers[3].iova, 1u, gGpuBuffers[5].iova};
    NativeAdrenoCpInit init;
    uint32_t fence = 0;
    status = init.run(&rio, ring, &cfg, &fence, false);
    if (!status) status = ring->idle(&clock, 1000000u);
    *step = "cp init";
    if (status) return status;
    gpuWr(SurfaceGpuGmu::kSecvidTrustCntl, 0u);
    *step = "secure exit";
    if (gpuRd(SurfaceGpuGmu::kSecvidTrustCntl)) return kIOReturnNotPermitted;
    gpuWr(SurfaceGpuGmu::kApertureHost, SurfaceGpuGmu::kPipeBr << 12);
    gpuWr(SurfaceGpuGmu::kRbGmemProtect, gSurfaceGmemProtect);
    gpuWr(SurfaceGpuGmu::kApertureHost, 0u);

    unsigned wantHwcg = 1u;
    PE_parse_boot_argn("surface-gpu-hwcg", &wantHwcg, sizeof(wantHwcg));
    uint32_t p2s = 0;
    *gated = wantHwcg && SurfaceGpuGmu::enableHwcg(wr, rd, [](unsigned us) { IODelay(us); }, p2s);
    if (gSurfaceUnitsOn) surfaceSelectUnits();
    *step = "interrupt mask";
    if (gGpuIrqAttached && gIrq.programMask(nullptr)) return kIOReturnIOError;
    return kIOReturnSuccess;
}

// The core after a hang, without its power domain or the GMU being touched: what a8xx_recover and a6xx_gpu_sw_reset do in Linux
// (command processor stopped, bus traffic stopped and acknowledged, RBBM_SW_RESET_CMD held for 100 us), then the registers of the
// first start again. Snapintosh runs the same order on the X2-90 (compat/adreno-ib.c, MIT). GPU_SET stays held, so the GMU keeps the
// core's power on throughout; the SMMU context is outside the reset. `completed` is the fence the ring goes on from.
IOReturn surfaceGpuRestart(void *, NativeAdrenoRing *ring, uint32_t completed) {
    ++gSurfaceRestartAsks;
    if (!ring) return kIOReturnBadArgument;
    surfaceDescribeHang();
    unsigned wanted = 1u;
    PE_parse_boot_argn("surface-gpu-recover", &wanted, sizeof(wanted));
    if (!wanted) return kIOReturnUnsupported;
    auto failed = [](const char *step, IOReturn status) {
        IOLog("Surface GPU restart: stopped at %s status=%x busy=%x fsr=%x sqe=%x r=%x w=%x\n", step, unsigned(status), gpuRd(kA8xxRbbmStatus),
              cb0Fsr(), gpuRd(SurfaceGpuGmu::kCpSqeCntl), gpuRd(SurfaceGpuGmu::kCpRbRptr), gpuRd(SurfaceGpuGmu::kCpRbWptr));
        return status ? status : kIOReturnIOError;
    };
    if (gpuRd(SurfaceGpuGmu::kPwrClkStatus) & 3u) return failed("power", kIOReturnNoPower);

    gpuWr(kA8xxRbbmInt0Mask, 0u);
    gpuWr(SurfaceGpuGmu::kCpSqeCntl, 3u);
    const IOReturn halted = ring->busHalt(true, 100000u);
    // Linux goes on when the bus does not acknowledge, and so does this: the reset is the last thing left to try.
    if (halted) IOLog("Surface GPU restart: the bus did not acknowledge (%x)\n", unsigned(halted));
    constexpr uint32_t kSwReset = 0x0073u;
    gpuWr(kSwReset, 1u);
    (void)gpuRd(kSwReset);
    IODelay(200);
    gpuWr(kSwReset, 0u);
    (void)gpuRd(kSwReset);
    IODelay(10);
    if (gpuRd(SurfaceGpuGmu::kCpSqeCntl) & 3u) return failed("reset", kIOReturnNotResponding);

    bool gated = false;
    const char *step = "";
    const IOReturn status = surfaceCoreAgain(ring, completed, &gated, &step);
    if (status) return failed(step, status);
    gSurfaceRestarts = gSurfaceRestarts + 1u;
    IOLog("Surface GPU restart: #%u done, going on after fence %u (bus %x, gating %u, busy %x)\n", gSurfaceRestarts, completed,
          unsigned(halted), unsigned(gated), gpuRd(kA8xxRbbmStatus));
    return kIOReturnSuccess;
}

// surface-gpu-hang-test=1 (menu entry gputest): a command the core never finishes, before any program uses the GPU, to see that the
// hang is noticed and the core comes back: then the same self-test as after the first start.
void surfaceHangTest() {
    unsigned wanted = 0;
    PE_parse_boot_argn("surface-gpu-hang-test", &wanted, sizeof(wanted));
    if (!wanted) return;
    auto *scratch = reinterpret_cast<volatile uint32_t *>(gGpuCpu[4]);
    scratch[8] = 0u;
    __asm__ volatile("dsb sy" ::: "memory");
    const uint64_t at = gGpuBuffers[4].iova + 32u;
    uint32_t words[7] = {}, fence = 0, seen = 0;
    if (AdrenoPM4Type7(0x3cu, 6u, &words[0]) != AdrenoPM4Success) return;      // CP_WAIT_REG_MEM: memory equal to a value nobody writes
    words[1] = 3u | (1u << 4);
    words[2] = static_cast<uint32_t>(at);
    words[3] = static_cast<uint32_t>(at >> 32);
    words[4] = 0x600d600du;
    words[5] = 0xffffffffu;
    words[6] = 16u;
    const IOReturn sent = gRing.submit(words, 7u, &fence);
    IOLog("Surface GPU hang test: sent=%x fence=%u\n", unsigned(sent), fence);
    // The restart itself counts, not the fence: the ring's fence is set in the middle of it.
    for (unsigned n = 0; !sent && !gSurfaceRestarts && n < 200u; ++n) IOSleep(50);
    (void)gRing.fenceValue(&seen);
    IOLog("Surface GPU hang test: %s, restarts=%u fence=%u of %u\n", gSurfaceRestarts ? "recovered" : "NOT recovered", gSurfaceRestarts, seen, fence);
    if (gSurfaceRestarts) runPublishedSelfTest(native_adreno_published_service());
}

// ---- the GPU's clock ----------------------------------------------------------------------------------------------------------------------
// surface-gpu-opp: how far up the GPU table of glymur.dtsi the clock may go. 0: 310 MHz, 1: 410 MHz (every boot since 27), always. 2, 3, 4: from
// 410 MHz up to 572, 760 or 915 MHz while there is work, back when there is none. The table wants the adaptive clock distribution (ACD) from
// 572 MHz up, which stretches the clock when the supply dips under a load: Linux tells the always-on processor, then gives the GMU a word
// for each point, and so does this. Without that answer the clock stays at 410 MHz (surface-gpu-acd=0 leaves ACD out on purpose, as boot 31).
static const SurfaceGmuArena::Point kSurfacePoints[] = {
    {410000u, 64u, 6074219u, 0u},               // LOW_SVS
    {572000u, 128u, 12449219u, 0xe02d5ffdu},    // SVS
    {760000u, 192u, 12449219u, 0xc0285ffdu},    // SVS_L1
    {915000u, 256u, 16500000u, 0x882d5ffdu},    // NOM
};
extern "C" int surface_aoss_send(const char *text);     // SurfaceRails.cpp
static struct {
    uint32_t points, now, limit, votes, failed, hot, chipHot, cooled, dropped, busy;
    uint32_t khz[SurfaceGmuArena::kMaxPoints + 1u];
    uint64_t spent[SurfaceGmuArena::kMaxPoints + 1u];   // ms at each point
    volatile uint32_t *sensors[8];                      // the chip's eight sensor blocks; the GPU's are in the last
} gSurfaceClock;

void surfaceChoosePoints(SurfaceGmuArena &arena) {
    // Up to 760 MHz since round 62: boot 11 of 2026-12-22 ran entry gpufast (surface-gpu-opp=3) with the clock moving between 410 and
    // 760 MHz by load, and the owner asked for the optimisations to be made defaults (2026-12-23). surface-gpu-opp=1 is 410 MHz always.
    unsigned want = 3u, acd = 1u;
    PE_parse_boot_argn("surface-gpu-opp", &want, sizeof(want));
    PE_parse_boot_argn("surface-gpu-acd", &acd, sizeof(acd));
    if (want > 4u) want = 3u;
    int told = 0;
    if (want > 1u && acd) {
        told = surface_aoss_send("{class: gpu, res: acd, val: 1}");
        if (told) want = 1u;
    }
    if (want) {
        arena.points = want;
        for (uint32_t n = 0; n < want; ++n) {
            arena.point[n] = kSurfacePoints[n];
            if (!acd) arena.point[n].acd = 0u;
        }
    }
    gSurfaceClock.points = gSurfaceClock.limit = arena.points;
    gSurfaceClock.now = arena.start;
    for (uint32_t n = 0; n < arena.points; ++n) gSurfaceClock.khz[n + 1u] = arena.point[n].khz;
    IOLog("Surface GPU clock: up to %u MHz in %u steps, ACD %s (%d)\n", arena.point[arena.points - 1u].khz / 1000u, arena.points,
          want < 2u ? "not needed" : acd ? "on" : "left out", told);
}

// Tenths of a degree, 0 if no sensor is valid: the hottest of the GPU's own sensors (block 7, sensors 1 to 14 in glymur.dtsi), and of all the chip's.
// This part is a smaller chip than the table was written for, so the second is watched as well: whatever the first sits on, the chip does not get hot.
uint32_t surfaceGpuHeat(uint32_t *chip) {
    int32_t own = 0, all = 0;
    for (uint32_t block = 0; block < 8u; ++block) {
        for (uint32_t n = 0; gSurfaceClock.sensors[block] && n < 16u; ++n) {
            uint32_t v = 0;
            uint64_t esr = 0;
            if (!yoga_safe_mmio_rd32(gSurfaceClock.sensors[block] + (0xa0u + 4u * n) / 4u, &v, &esr)) { gSurfaceClock.sensors[block] = nullptr; break; }
            const int32_t t = static_cast<int32_t>(v << 20) >> 20;
            if (!(v >> 21 & 1u) || t <= 0 || t >= 1500) continue;
            if (t > all) all = t;
            if (block == 7u && n >= 1u && n <= 14u && t > own) own = t;
        }
    }
    *chip = static_cast<uint32_t>(all);
    return static_cast<uint32_t>(own ? own : all);
}

bool surfaceVote(uint32_t point) {
    SurfaceGmuReport &rep = gSurfaceGmuRep;
    const uint32_t vote[3] = {1u, point, rep.bwIndex[point]};
    const int32_t r = SurfaceGpuGmu::hfiMessage(
        gGmuMisc.va + 0x8000u, 30u, vote, 3u, [](uint32_t dw) { return gpuRd(dw); }, [](uint32_t dw, uint32_t v) { gpuWr(dw, v); },
        [](const void *va, size_t len) { cleanVa(va, len); }, [](unsigned us) { if (us >= 1000u) IOSleep(us / 1000u); else IODelay(us); }, rep);
    ++gSurfaceClock.votes;
    if (r) {
        ++gSurfaceClock.failed;
        IOLog("Surface GPU clock: %u MHz refused, %d (error %x)\n", gSurfaceClock.khz[point] / 1000u, r, rep.hfiErrCode);
        return false;
    }
    gSurfaceClock.now = point;
    return true;
}

// Busy time from the GMU's counter of 19.2 MHz ticks in which the core worked (a8xx_gpu_busy). Up at once, down one step after half a second
// with little to do. Over 85 degrees one step less is allowed, every two seconds again; under 75 one more. A hang takes the top step away for
// the rest of this boot, so a point that does not hold shows in the log and the desktop goes on.
void surfaceClockThread(void *, wait_result_t) {
    auto counter = []() {
        uint32_t high = gpuRd(0x1fca1u), low = gpuRd(0x1fca0u);
        const uint32_t again = gpuRd(0x1fca1u);
        if (again != high) { high = again; low = gpuRd(0x1fca0u); }
        return (uint64_t(high) << 32) | low;
    };
    auto ms = []() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000u; };
    IOSleep(5000);
    uint64_t busyAt = counter(), at = ms(), looked = at, idleSince = at;
    uint32_t restarts = gSurfaceRestarts, ceiling = gSurfaceClock.points;
    for (;;) {
        IOSleep(50);
        const uint64_t busyNow = counter(), now = ms(), passed = now - at;
        if (!passed) continue;
        const uint64_t share = (busyNow - busyAt) / (192u * passed);        // percent
        gSurfaceClock.busy = share > 100u ? 100u : uint32_t(share);
        gSurfaceClock.spent[gSurfaceClock.now] += passed;
        busyAt = busyNow;
        at = now;
        if (restarts != gSurfaceRestarts) {
            restarts = gSurfaceRestarts;
            if (ceiling > 1u) --ceiling;
            ++gSurfaceClock.dropped;
            if (gSurfaceClock.limit > ceiling) gSurfaceClock.limit = ceiling;
            IOLog("Surface GPU clock: the core hung at %u MHz, from now on %u MHz at most\n", gSurfaceClock.khz[gSurfaceClock.now] / 1000u,
                  gSurfaceClock.khz[ceiling] / 1000u);
        }
        if (now - looked >= 2000u) {
            looked = now;
            uint32_t chip = 0;
            const uint32_t heat = surfaceGpuHeat(&chip);
            if (heat > gSurfaceClock.hot) gSurfaceClock.hot = heat;
            if (chip > gSurfaceClock.chipHot) gSurfaceClock.chipHot = chip;
            if ((!heat || heat > 850u || chip > 950u) && gSurfaceClock.limit > 1u) { gSurfaceClock.limit -= 1u; ++gSurfaceClock.cooled; }
            else if (heat && heat < 750u && chip < 850u && gSurfaceClock.limit < ceiling) gSurfaceClock.limit += 1u;
        }
        uint32_t want = gSurfaceClock.now;
        if (share > 25u) idleSince = now;
        if (share > 60u) want = gSurfaceClock.limit;
        else if (want > 1u && now - idleSince >= 500u) { want -= 1u; idleSince = now; }
        if (want > gSurfaceClock.limit) want = gSurfaceClock.limit;
        if (want != gSurfaceClock.now && !surfaceVote(want)) break;
    }
    IOLog("Surface GPU clock: left at %u MHz\n", gSurfaceClock.khz[gSurfaceClock.now] / 1000u);
    thread_terminate(current_thread());
}

void surfaceStartClock() {
    if (gSurfaceClock.points < 2u) return;
    for (uint32_t block = 0; block < 8u; ++block) {
        IOMemoryMap *map = mapRange(0x0c22c000u + 0x1000u * block, 0x1000u, kIOMapInhibitCache, kIOMapReadOnly);
        gSurfaceClock.sensors[block] = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
    }
    uint32_t chip = 0;
    const uint32_t heat = surfaceGpuHeat(&chip);
    IOLog("Surface GPU clock: its sensors say %u.%u C, the chip's hottest %u.%u C%s\n", heat / 10u, heat % 10u, chip / 10u, chip % 10u,
          heat ? "" : ": none valid, staying at the first step");
    if (!heat) return;                                      // nothing would stop it from getting too hot
    thread_t thread = nullptr;
    if (kernel_thread_start(surfaceClockThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}

SurfaceGmuArena gSurfaceArena;
volatile const uint32_t *gSurfaceCmdDb = nullptr;
// The GMU's start with everything it needs, for the first start (mode 4) and for the one after a sleep (mode 5, surface_gpu_rest).
void surfaceGmuStart(unsigned mode) {
    const SurfaceGmuArena &arena = gSurfaceArena;
    uint32_t gmuLen = 0, sqeLen = 0, aqeLen = 0;
    const uint8_t *gmuFw = surface_gen80100_fw(0u, &gmuLen);
    const uint8_t *sqeFw = surface_gen80100_fw(1u, &sqeLen);
    const uint8_t *aqeFw = surface_gen80100_fw(2u, &aqeLen);
    SurfaceGmuReport &rep = gSurfaceGmuRep;
    SurfaceGpuGmu::run(
        mode, arena, gmuFw, gmuLen, sqeFw, sqeLen, aqeFw, aqeLen,
        [](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= kSurfaceCcSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(gCc + off / 4u, &v, &esr);
        },
        [](uint32_t off, uint32_t v, uint64_t &esr) {
            if (off >= kSurfaceCcSize) { esr = 0; return false; }
            return yoga_safe_mmio_wr32(gCc + off / 4u, v, &esr);
        },
        [](uint32_t dw, uint32_t &v, uint64_t &esr) {
            if ((dw * 4u) >= kGpuSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(gGpu + dw, &v, &esr);
        },
        [](uint32_t dw, uint32_t v, uint64_t &esr) {
            if ((dw * 4u) >= kGpuSize) { esr = 0; return false; }
            return yoga_safe_mmio_wr32(gGpu + dw, v, &esr);
        },
        [](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= kSmmuSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(gSmmu + off / 4u, &v, &esr);
        },
        [](uint32_t off, uint32_t v, uint64_t &esr) {
            if (off >= kSmmuSize) { esr = 0; return false; }
            return yoga_safe_mmio_wr32(gSmmu + off / 4u, v, &esr);
        },
        [](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= 0x1000u) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(reinterpret_cast<volatile uint32_t *>(gSurfaceGccMap->getVirtualAddress()) + off / 4u, &v, &esr);
        },
        [](uint32_t off, uint32_t v, uint64_t &esr) {
            if (off != 0x10u) { esr = 0; return false; }
            return yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(gSurfaceGccMap->getVirtualAddress()) + off / 4u, v, &esr);
        },
        [](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= 0x2000u) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(reinterpret_cast<volatile const uint32_t *>(gSurfaceCxMap->getVirtualAddress()) + off / 4u, &v, &esr);
        },
        [](uint32_t off, uint32_t &v, uint64_t &esr) {
            if (off >= kCmdDbSize) { v = ~0u; esr = 0; return false; }
            return yoga_safe_mmio_rd32(gSurfaceCmdDb + off / 4u, &v, &esr);
        },
        [](uint32_t off) { return gIcache.pagePa(off); },
        [](const void *va, size_t len) { cleanVa(va, len); },
        [](unsigned us) { IODelay(us); },
        [](const char *) {},
        rep);
}

// ---- Off for a sleep of the system (kern.surface_sleep_save=2 and up, SurfaceSave.cpp) ------------------------------------------------------
// This port asks the GMU for the core at its start and never lets go (GPU_SET), so the core has its power and at least 410 MHz all the time, also
// while the system sleeps. For the length of a sleep it is let go: SurfaceGpuGmu::rest, then the start from the GMU on. Both are called by the
// CPU driver's wait, on the one core that is left, with interrupts masked and every program stopped: nobody else can want the core in between.
// The I/O memory unit keeps its state (its power domain stays), so page tables and the driver's idea of them go on.
struct SurfaceGpuNap { SurfaceGpuGmu::Rest off; uint32_t fence, tries, stopUs, startUs, wake[3]; int32_t why; const char *phase, *step; bool down, lost, woken; } gSurfaceNap;

int32_t surfaceGpuDown() {
    SurfaceGpuNap &n = gSurfaceNap;
    static const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    if (!__atomic_load_n(&gLiveActive, __ATOMIC_ACQUIRE) || !gPublished || !gSurfaceCmdDb || n.lost) return -1;
    const uint32_t last = gRing.completedFence() + gRing.outstanding();
    uint32_t seen = 0;
    if (gRing.idle(&clock, 50000u)) return -2;              // something is still being drawn: the core stays on for this sleep
    if (gRing.fenceValue(&seen) || seen != last) return -3;
    n.fence = last;
    gpuWr(kA8xxRbbmInt0Mask, 0u);
    n.off = SurfaceGpuGmu::rest(
        gGmuMisc.va + 0x8000u, [](uint32_t dw) { return gpuRd(dw); }, [](uint32_t dw, uint32_t v) { gpuWr(dw, v); },
        [](const void *va, size_t len) { cleanVa(va, len); }, [](unsigned us) { IODelay(us); }, gSurfaceGmuRep);
    n.down = true;
    return 0;
}

int32_t surfaceGpuUp() {
    SurfaceGpuNap &n = gSurfaceNap;
    for (n.tries = 1; n.tries <= 3u; ++n.tries) {
        surfaceGmuStart(5u);
        n.phase = gSurfaceGmuRep.phase;
        n.step = "power";
        n.wake[0] = gSurfaceGmuRep.rscWakeBefore; n.wake[1] = gSurfaceGmuRep.rscWakeAck; n.wake[2] = gSurfaceGmuRep.rscWakeBusy;
        n.woken = gSurfaceGmuRep.rscWoken;
        if (strcmp(n.phase, "gx-held") != 0 || gSurfaceGmuRep.faultCount) continue;
        bool gated = false;
        if (!surfaceCoreAgain(&gRing, n.fence, &gated, &n.step)) {
            gSurfaceClock.now = gSurfaceArena.start;
            n.step = "done";
            n.down = false;
            return 0;
        }
        n.off = SurfaceGpuGmu::rest(
            gGmuMisc.va + 0x8000u, [](uint32_t dw) { return gpuRd(dw); }, [](uint32_t dw, uint32_t v) { gpuWr(dw, v); },
            [](const void *va, size_t len) { cleanVa(va, len); }, [](unsigned us) { IODelay(us); }, gSurfaceGmuRep);
    }
    n.lost = true;
    return -4;
}

bool surfaceLiveBringup() {
    native_adreno_vm_now_us = vmNowUs;

    surfaceStage(1u, "map");
    gCcMap = mapRange(kGpuccBase, kSurfaceCcSize, kIOMapInhibitCache, 0);
    gSmmuMap = mapRange(kSmmuBase, kSmmuSize, kIOMapInhibitCache, 0);
    gGpuMap = mapRange(kGpuBase, kGpuSize, kIOMapInhibitCache, 0);
    gSurfaceGccMap = mapRange(0x00171000u, 0x1000u, kIOMapInhibitCache, 0);
    gSurfaceCxMap = mapRange(0x03d9e000u, 0x2000u, kIOMapInhibitCache, kIOMapReadOnly);
    auto *cmdDbMap = mapRange(kCmdDbBase, kCmdDbSize, kIOMapWriteCombineCache, kIOMapReadOnly);
    const bool dmaOk = gCcMap && gSmmuMap && gGpuMap && gSurfaceGccMap && gSurfaceCxMap && cmdDbMap &&
                       gCb1Pt.alloc(128u * 1024u, true) && gGmuMisc.alloc(64u * 1024u, true) &&
                       gSurfaceGmuDebug.alloc(SurfaceGpuGmu::kDebugSize, true) &&
                       gIcache.alloc(SurfaceGpuGmu::kIcacheSize, false);
    if (!dmaOk) {
        IOLog("Surface GPU live: alloc/map failed cc=%u smmu=%u gpu=%u gcc=%u cx=%u cmddb=%u\n",
              unsigned(gCcMap != nullptr), unsigned(gSmmuMap != nullptr), unsigned(gGpuMap != nullptr),
              unsigned(gSurfaceGccMap != nullptr), unsigned(gSurfaceCxMap != nullptr), unsigned(cmdDbMap != nullptr));
        if (cmdDbMap) cmdDbMap->release();
        return false;
    }
    gCc = reinterpret_cast<volatile uint32_t *>(gCcMap->getVirtualAddress());
    gSmmu = reinterpret_cast<volatile uint32_t *>(gSmmuMap->getVirtualAddress());
    gGpu = reinterpret_cast<volatile uint32_t *>(gGpuMap->getVirtualAddress());
    auto *cmdDb = reinterpret_cast<volatile const uint32_t *>(cmdDbMap->getVirtualAddress());

    // Stage 2: GMU cold boot, HFI start and GX power-on, left running (SurfaceGpuGmu mode 4).
    surfaceStage(2u, "gmu");
    SurfaceGmuArena arena = {};
    surfaceChoosePoints(arena);
    arena.cb1TablesVa = gCb1Pt.va;
    arena.cb1TablesPa = gCb1Pt.pa;
    arena.cb1TablesBytes = gCb1Pt.bytes;
    arena.miscVa = gGmuMisc.va;
    arena.miscPa = gGmuMisc.pa;
    arena.debugVa = gSurfaceGmuDebug.va;
    arena.debugPa = gSurfaceGmuDebug.pa;
    arena.icacheVa = gIcache.va;
    arena.icacheBytes = gIcache.bytes;
    // 2026-12-27, switch gc: the GPU's two slices of the chip's system cache, as Linux gives them (SurfaceLlcc.cpp), before the GPU
    // starts; gc:2 stops after the cache controller's side and tells the GPU nothing. The default since it ran on the machine
    // (build e534c46, boot 43 of 2026-12-28: "both of the GPU's slices are in use", 812 s of use with no hang and no restart of the
    // GPU, and the owner saw no fault in the picture); surface-gc=0 leaves the cache as the firmware left it.
    const unsigned cacheAsked = surface_switch_get("gc", 1u);
    const unsigned cacheSlice1 = cacheAsked ? surface_llcc_gpu_start() : 0u;
    gSurfaceCacheSlice1 = cacheAsked == 1u ? cacheSlice1 : 0u;
    uint32_t sqeLen = 0, aqeLen = 0;
    const uint8_t *sqeFw = surface_gen80100_fw(1u, &sqeLen);
    const uint8_t *aqeFw = surface_gen80100_fw(2u, &aqeLen);
    gSurfaceArena = arena;
    gSurfaceCmdDb = cmdDb;                                  // stays mapped, for the start after a sleep
    surfaceGmuStart(4u);
    SurfaceGmuReport &rep = gSurfaceGmuRep;
    IOLog("Surface GPU live GMU: phase=%s step=%u faults=%u ver=%x init=%x/%u hfi=%x err=%d oob=%x pwr=%x gx=%u rbbm=%x slices=%x\n",
          rep.phase, rep.lastStep, rep.faultCount, rep.coreFwVer, rep.fwInitResult, rep.fwInitPolls, rep.hfiStepMask,
          rep.hfiLastErr, rep.oobG2h, rep.gxPwrStatus, unsigned(rep.gxOn), rep.rbbmStatus, rep.sliceMask);
    for (uint32_t n = 1; n <= arena.points; ++n) {
        IOLog("Surface GPU live votes %u: gx=%x/%x dep=%x cx=%x bw=%x/%x/%x\n", n, rep.gxVote[0], rep.gxVote[n], rep.depVote[n], rep.cxVote[1],
              rep.bwVote[rep.bwIndex[n]][0], rep.bwVote[rep.bwIndex[n]][1], rep.bwVote[rep.bwIndex[n]][2]);
    }
    for (unsigned i = 0; i < rep.faultCount && i < 6u; ++i) {
        IOLog("Surface GPU live GMU FAULT[%u]: step=%u region=%u off=0x%x %s esr=0x%llx\n", i, unsigned(rep.faults[i].step),
              unsigned(rep.faults[i].region), rep.faults[i].off, rep.faults[i].isWrite ? "WR" : "RD",
              static_cast<unsigned long long>(rep.faults[i].esr));
    }
    if (strcmp(rep.phase, "gx-held") != 0 || rep.faultCount != 0u) return false;

    // Stage 3: the driver's SMMU context 0 (bank 0, ASID 2, stream ids 0 and 1) and its six kernel buffers.
    surfaceStage(3u, "smmu context");
    unsigned wantOwnedCoherent = 1u;
    PE_parse_boot_argn("gpu-owned-coherent", &wantOwnedCoherent, sizeof(wantOwnedCoherent));
    native_adreno_owned_coherent = wantOwnedCoherent ? 1u : 0u;
    native_adreno_io_coherent = 0u;
    unsigned wantWc = 1u;
    PE_parse_boot_argn("gpu-wc", &wantWc, sizeof(wantWc));
    native_adreno_wc_enabled = wantWc ? 1u : 0u;
    native_adreno_diag = 0u;
    const IOReturn ctxSt = NativeAdrenoGpuContextBringupGen8(
        reinterpret_cast<volatile uint8_t *>(gSmmuMap->getVirtualAddress()),
        kSmmuSize, 0u, 2u, 0u, 0u, 1u, 1u, nullptr, &gCtxReport);
    IOLog("Surface GPU live CB0: st=0x%x step=%u prog=%u/%u route=%u/%u spans=%u id1=%x id2=%x\n",
          unsigned(ctxSt), gCtxReport.step, gCtxReport.program_status, gCtxReport.program_enabled,
          gCtxReport.route_status, gCtxReport.routes_verified, gCtxReport.spans, gCtxReport.id1, gCtxReport.id2);
    if (ctxSt) return false;
    gpuSetActlr();
    const IOReturn bufSt = NativeAdrenoGpuContextBuffers(gGpuBuffers);
    if (bufSt) {
        IOLog("Surface GPU live: context buffers failed=0x%x\n", unsigned(bufSt));
        return false;
    }
    for (unsigned i = 0; i < GpuA830BufferCount; ++i) {
        IOMemoryDescriptor *m = IOMemoryDescriptor::withPhysicalAddress(
            static_cast<IOPhysicalAddress>(gGpuBuffers[i].physical), gGpuBuffers[i].bytes, kIODirectionInOut);
        if (m) {
            gGpuMaps[i] = m->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
            m->release();
        }
        if (!gGpuMaps[i]) {
            IOLog("Surface GPU live: map kernel BO %u failed\n", i);
            return false;
        }
        gGpuCpu[i] = reinterpret_cast<volatile uint8_t *>(gGpuMaps[i]->getVirtualAddress());
    }

    // Stage 4: microcode (the files' first dword is a version word and is not loaded).
    surfaceStage(4u, "microcode");
    if (!sqeFw || !aqeFw || sqeLen < 8u || aqeLen < 8u || sqeLen - 4u > gGpuBuffers[0].bytes ||
        aqeLen - 4u > gGpuBuffers[5].bytes) {
        IOLog("Surface GPU live: microcode does not fit sqe=%u/%llu aqe=%u/%llu\n", sqeLen,
              static_cast<unsigned long long>(gGpuBuffers[0].bytes), aqeLen,
              static_cast<unsigned long long>(gGpuBuffers[5].bytes));
        return false;
    }
    for (uint32_t i = 4u; i < sqeLen; ++i) gGpuCpu[0][i - 4u] = sqeFw[i];
    for (uint32_t i = 4u; i < aqeLen; ++i) gGpuCpu[5][i - 4u] = aqeFw[i];
    __asm__ volatile("dsb sy" ::: "memory");

    // Stage 5: hw_init registers, ring, microcode start, CP_ME_INIT.
    surfaceStage(5u, "hw init");
    auto wr = [](uint32_t dw, uint32_t v) { gpuWr(dw, v); };
    auto rd = [](uint32_t dw) { return gpuRd(dw); };
    surfaceCacheSlice(wr, rd);
    gSurfaceGmemProtect = SurfaceGpuGmu::hwInitRegs(wr, rd);
    gpuWr(kA8xxRbbmIntClear, 0xffffffffu);
    gpuWr(kA8xxRbbmInt0Mask, 0u);
    gpuWr64(SurfaceGpuGmu::kCpSqeInstrBase, gGpuBuffers[0].iova);
    gpuWr64(SurfaceGpuGmu::kCpAqeInstrBase0, gGpuBuffers[5].iova);

    static const NativeAdrenoRingIo rio{nullptr, ringWrite, ringRead, ringBarrier, nullptr, nullptr};
    static const NativeAdrenoRingCache rcache{nullptr, ringPublish, ringAcquire};
    native_adreno_fence_phys = gGpuBuffers[2].physical;
    const IOReturn ringSt = gRing.attach(
        &rio, &rcache,
        const_cast<uint8_t *>(gGpuCpu[1]), gGpuBuffers[1].bytes, gGpuBuffers[1].iova,
        const_cast<uint8_t *>(gGpuCpu[2]), gGpuBuffers[2].bytes, gGpuBuffers[2].iova, NativeAdrenoChipA830);
    if (ringSt) {
        IOLog("Surface GPU live: ring attach failed=0x%x\n", unsigned(ringSt));
        return false;
    }
    gRing.setTimeline(false);
    gpuWr64(SurfaceGpuGmu::kCpRbRptrAddrBv, gGpuBuffers[2].iova + 8u);
    gpuWr(SurfaceGpuGmu::kCpSqeCntl, 1u);

    surfaceStage(6u, "cp init");
    const NativeAdrenoCpInitConfig cpCfg{gGpuBuffers[0].iova, gGpuBuffers[3].iova, 1u, gGpuBuffers[5].iova};
    static const NativeAdrenoRingClock clock{nullptr, ringNow, ringIdle};
    uint32_t fence = 0, obs = 0;
    const IOReturn cpSt = gCpInit.run(&rio, &gRing, &cpCfg, &fence);
    const NativeAdrenoRingFence cpWait = cpSt ? NativeAdrenoRingFenceArgument : gRing.wait(fence, &clock, 200000u, &obs);
    if (cpSt || cpWait != NativeAdrenoRingFenceComplete) {
        IOLog("Surface GPU live: CP init failed st=0x%x wait=%u obs=%u rbbm=%x int0=%x global=%x r=%x w=%x fsr=%x\n",
              unsigned(cpSt), unsigned(cpWait), obs, gpuRd(kA8xxRbbmStatus), gpuRd(kA8xxRbbmInt0Status),
              gpuRd(kA8xxCpIntStatusGlobal), gpuRd(SurfaceGpuGmu::kCpRbRptr), gpuRd(SurfaceGpuGmu::kCpRbWptr), cb0Fsr());
        return false;
    }

    // Stage 7: leave secure mode by register (boot 13: reads back 0 on this firmware), GMEM protect, the
    // power-up register list of a8xx_patch_pwrup_reglist, then one CP_MEM_WRITE through the driver's ring.
    surfaceStage(7u, "secure exit");
    gpuWr(SurfaceGpuGmu::kSecvidTrustCntl, 0u);
    const uint32_t trust = gpuRd(SurfaceGpuGmu::kSecvidTrustCntl);
    gpuWr(SurfaceGpuGmu::kApertureHost, SurfaceGpuGmu::kPipeBr << 12);
    gpuWr(SurfaceGpuGmu::kRbGmemProtect, gSurfaceGmemProtect);
    gpuWr(SurfaceGpuGmu::kApertureHost, 0u);
    static uint32_t ifpcVals[SurfaceGpuGmu::kIfpcCount], pwrupVals[SurfaceGpuGmu::kPwrupCount];
    static uint32_t dynTriplets[3u * SurfaceGpuGmu::kDynMax];
    static uint32_t pwrupStage[GpuPageBytes / sizeof(uint32_t)];
    const unsigned dynCount = SurfaceGpuGmu::readPwrupValues(wr, rd, ifpcVals, pwrupVals, dynTriplets);
    const NativeAdrenoPwrupCounts counts = {SurfaceGpuGmu::kIfpcCount, SurfaceGpuGmu::kPwrupCount, dynCount};
    size_t pwrupWritten = 0;
    const IOReturn pwSt = NativeAdrenoPwrupList::pack(
        counts, kSurfaceGpuX2Ifpc, ifpcVals, kSurfaceGpuX2Pwrup, pwrupVals, dynTriplets,
        reinterpret_cast<uint8_t *>(pwrupStage), sizeof(pwrupStage), &pwrupWritten);
    if (pwSt || pwrupWritten > gGpuBuffers[3].bytes) {
        IOLog("Surface GPU live: pwrup list failed=0x%x written=%lu\n", unsigned(pwSt),
              static_cast<unsigned long>(pwrupWritten));
        return false;
    }
    auto *pwrupDst = reinterpret_cast<volatile uint32_t *>(gGpuCpu[3]);
    for (size_t i = 0; i < (pwrupWritten + 3u) / 4u; ++i) pwrupDst[i] = pwrupStage[i];
    __asm__ volatile("dsb sy" ::: "memory");

    auto *scratch = reinterpret_cast<volatile uint32_t *>(gGpuCpu[4]);
    scratch[0] = 0u;
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t words[4] = {};
    if (AdrenoPM4Type7(0x3du, 3u, &words[0]) != AdrenoPM4Success) return false;
    words[1] = static_cast<uint32_t>(gGpuBuffers[4].iova & 0xffffffffu);
    words[2] = static_cast<uint32_t>(gGpuBuffers[4].iova >> 32);
    words[3] = 0x58324735u;
    const IOReturn wrSt = gRing.submit(words, 4u, &fence);
    const NativeAdrenoRingFence wrWait = wrSt ? NativeAdrenoRingFenceArgument : gRing.wait(fence, &clock, 200000u, &obs);
    __asm__ volatile("dsb sy" ::: "memory");
    const uint32_t gotScratch = scratch[0];
    IOLog("Surface GPU live CP: trust=%x pwrup=%luB dyn=%u scratch=%x wr=%x/%u rbbm=%x int0=%x global=%x fsr=%x\n",
          trust, static_cast<unsigned long>(pwrupWritten), dynCount, gotScratch, unsigned(wrSt), unsigned(wrWait),
          gpuRd(kA8xxRbbmStatus), gpuRd(kA8xxRbbmInt0Status), gpuRd(kA8xxCpIntStatusGlobal), cb0Fsr());
    if (wrSt || wrWait != NativeAdrenoRingFenceComplete || gotScratch != 0x58324735u) return false;

    // Stage 8: hardware clock gating as a8xx_set_hwcg, then a CP_NOP to show the core still answers.
    // surface-gpu-hwcg=0 leaves it off (boot 13 ran without it).
    surfaceStage(8u, "clock gating");
    unsigned wantHwcg = 1u;
    PE_parse_boot_argn("surface-gpu-hwcg", &wantHwcg, sizeof(wantHwcg));
    uint32_t p2s = 0;
    const bool hwcgOk = wantHwcg && SurfaceGpuGmu::enableHwcg(wr, rd, [](unsigned us) { IODelay(us); }, p2s);
    uint32_t nop = 0u;
    const bool nopOk = (AdrenoPM4Type7(0x10u, 0u, &nop) == AdrenoPM4Success) && cpFence(&nop, 1u);
    IOLog("Surface GPU live hwcg: wanted=%u ok=%u p2s=%x nop=%u rbbm=%x\n", wantHwcg, unsigned(hwcgOk), p2s,
          unsigned(nopOk), gpuRd(kA8xxRbbmStatus));
    if (!nopOk) return false;
    unsigned wantUnits = 1u;
    PE_parse_boot_argn("surface-gpu-units", &wantUnits, sizeof(wantUnits));
    if (wantUnits) surfaceSelectUnits();

    // Stage 9: interrupt. GIC_SPI 300 level-high in glymur.dtsi, INTID 332, as on the X1E.
    surfaceStage(9u, "interrupt");
    (void)gIrq.attach(&rio, NativeAdrenoChipA830);
    unsigned wantIrq = 1u;
    PE_parse_boot_argn("surface-gpu-irq", &wantIrq, sizeof(wantIrq));
    if (wantIrq) {
        // The first interrupt line this port attaches for the GPU. Console lines reach the on-disk log late
        // (boot 10), so wait before the step that could stall the only running core.
        IOSleep(5000);
        uint32_t programmed = 0;
        const IOReturn maskSt = gIrq.programMask(&programmed);
        gGpuIrqAttachSt = static_cast<uint32_t>(
            armcpu_spi_attach(332u, false, yogaGpuIrq, nullptr, &gGpuIrqReadback, &gGpuIrqRouter));
        gGpuIrqAttached = (gGpuIrqAttachSt == 0u);
        const uint32_t irqBefore = gGpuIrqCount;
        const bool irqNop = cpFence(&nop, 1u);
        IODelay(1000);
        IOLog("Surface GPU live irq: mask=%x/%x st=%x rb=%x rtr=%llx cnt=%u->%u nop=%u seen=%x\n", unsigned(maskSt),
              programmed, gGpuIrqAttachSt, gGpuIrqReadback, static_cast<unsigned long long>(gGpuIrqRouter), irqBefore,
              gGpuIrqCount, unsigned(irqNop), gGpuIrqSeen);
        if (!irqNop) return false;
    }

    // Stage 10: IO coherence of the SMMU mappings, timer, submit object.
    surfaceStage(10u, "coherence");
    NativeAdrenoVm *vm = NativeAdrenoGpuContextVm();
    yogaCoherenceProbe(vm);

    static const NativeAdrenoTimeIo cpTimerIo{nullptr, timerRead};
    static const NativeAdrenoTimeIo gmuTimerIo{nullptr, surfaceGmuTimerRead};
    IOReturn timerSt = gTimer.attach(&cpTimerIo, NativeAdrenoTimeCp, NativeAdrenoChipA830);
    uint64_t t1 = 0, t2 = 0;
    const char *timerSrc = "cp";
    if (!timerSt) {
        (void)gTimer.read(&t1);
        IODelay(100);
        (void)gTimer.read(&t2);
        if (t1 == 0 || t2 < t1) {
            (void)gTimer.detach();
            timerSt = gTimer.attach(&gmuTimerIo, NativeAdrenoTimeGmu, NativeAdrenoChipA830);
            timerSrc = "gmu";
            t1 = t2 = 0;
            if (!timerSt) {
                (void)gTimer.read(&t1);
                IODelay(100);
                (void)gTimer.read(&t2);
            }
        }
    }
    const IOReturn subSt = vm ? gSubmit.attach(vm, &gRing) : kIOReturnNotReady;
    if (subSt) {
        IOLog("Surface GPU live: submit attach failed=0x%x\n", unsigned(subSt));
        return false;
    }
    native_adreno_set_restart(surfaceGpuRestart, nullptr);
    // Four looks half a second apart with nothing moving: a job that only takes long is left to end (surface-gpu-hang-checks).
    unsigned hangChecks = 4u;
    PE_parse_boot_argn("surface-gpu-hang-checks", &hangChecks, sizeof(hangChecks));
    native_adreno_hang_checks = hangChecks >= 1u && hangChecks <= 60u ? hangChecks : 4u;

    // Stage 11: publish the user-client service. The SMMU aperture call that lets the CP switch page tables
    // itself is not made on this board yet, so the driver switches them from the CPU (table mode 1).
    surfaceStage(11u, "publish");
    const unsigned ias = NativeAdrenoGpuContextInputBits();
    gSurfaceDeviceInfo.va_size = ias > 32u ? (1ull << ias) - GpuClientVaStart : 0ull;
    const IOReturn pubSt = native_adreno_publish(vm, &gSubmit, &gRing, &clock, timerSt ? nullptr : &gTimer,
                                                 &gSurfaceDeviceInfo, ias, 40u);
    gPublished = (pubSt == kIOReturnSuccess);
    IOLog("Surface GPU live publish: st=0x%x ias=%u tbl=%u timer=%s:%x ticks=%llu->%llu coh=%u/%u\n", unsigned(pubSt), ias,
          gSubmit.tableMode(), timerSrc, unsigned(timerSt), static_cast<unsigned long long>(t1),
          static_cast<unsigned long long>(t2), native_adreno_io_coherent, unsigned(NativeAdrenoUserClient::ownedCoherent()));
    if (!gPublished) return false;
    __atomic_store_n(&gLiveActive, true, __ATOMIC_RELEASE);

    // Stage 12: the same end-to-end test the X1E path runs: a process address space, buffers, an indirect
    // buffer with three CP_MEM_WRITEs, a submission and its fence, all through the published user client.
    surfaceStage(12u, "selftest");
    runPublishedSelfTest(native_adreno_published_service());
    surfaceHangTest();

    // Stage 13: the Metal accelerator service only on request (gpu-metal=1); the user-space plugin for this
    // generation does not exist yet.
    unsigned wantMetal = 0;
    PE_parse_boot_argn("gpu-metal", &wantMetal, sizeof(wantMetal));
    if (wantMetal == 1u) {
        surfaceStage(13u, "metal");
        publishMetalAccelerator();
        IOLog("Surface Metal: stage=%u kext=0x%x status=0x%x reg=%u\n", gMetalStage, unsigned(gMetalKext),
              unsigned(gMetalStatus), gMetalRegistered);
    }
    surfaceStage(14u, "done");
    surfaceStartClock();
    return true;
}

}  // namespace

// The periodic state of the live GPU (fences, interrupt count, user-client opens); nothing when it is not up.
extern "C" void surface_gpu_live_report(void);
// The kernel's memory, for the log (boots 21 to 24: the kernel manages 5.77 GiB of this machine's 16, the framework's idle
// compressor starts within a minute and free memory was 92 to 143 MiB when it first ran). Page counts as MiB of 4 KiB pages.
extern "C" {
extern unsigned int vm_page_free_count, vm_page_wire_count, vm_page_active_count, vm_page_inactive_count;
extern unsigned int vm_page_speculative_count, vm_page_throttled_count;
extern unsigned int vm_page_pageable_internal_count, vm_page_pageable_external_count;
extern uint32_t c_segment_pages_compressed;
extern uint64_t vm_idle_compress_runs, vm_idle_compress_pages_moved;
void surface_vm_report(void);
}
// For the menu bar app (surface_optim_ctl.c: kern.surface_temp_chip, kern.surface_temp_gpu): tenths of a degree, 0 while no sensor is
// mapped or valid. Readings only, of registers this file reads anyway.
// 1: off, 0: on again; interrupts masked, the last core (SurfaceSave.cpp). 0 done, below zero why not: -1 not running, -2 not idle, -3 a job
// not finished, -4 it did not come back.
extern "C" int surface_gpu_rest(int rest);
extern "C" int surface_gpu_rest(int rest) {
    SurfaceGpuNap &n = gSurfaceNap;
    const uint64_t began = ringNow(nullptr);
    if (rest) {
        n.why = surfaceGpuDown();
        n.stopUs = uint32_t(ringNow(nullptr) - began);
        return n.why;
    }
    if (!n.down) return 0;
    n.why = surfaceGpuUp();
    n.startUs = uint32_t(ringNow(nullptr) - began);
    return n.why;
}
extern "C" void surface_gpu_rest_report(void);
extern "C" void surface_gpu_rest_report(void) {
    const SurfaceGpuNap &n = gSurfaceNap;
    IOLog("Surface save: GPU: %s (%d), off in %u us (slumber %d, quiet %u, controller asleep %u, power %x, domain %x, bus %x/%x), on in %u us, try %u: %s, %s, fence %u; its controller woken: %s (state %x, answer %x, busy %x)\n",
          n.lost ? "DID NOT COME BACK" : n.why ? "left on" : "off and on again", n.why, n.stopUs, n.off.slumber, unsigned(n.off.quiet), unsigned(n.off.slept), n.off.power,
          n.off.domain, n.off.gbifAck[0], n.off.gbifAck[1], n.startUs, n.tries, n.phase ? n.phase : "-", n.step ? n.step : "-", n.fence, n.woken ? "yes" : "NO", n.wake[0], n.wake[1], n.wake[2]);
}
extern "C" int surface_temperature(int gpu);
extern "C" int surface_temperature(int gpu) {
    uint32_t chip = 0;
    const uint32_t own = surfaceGpuHeat(&chip);
    return static_cast<int>(gpu ? own : chip);
}

extern "C" void surface_vm_report(void) {
    const auto mib = [](uint64_t pages) { return static_cast<unsigned long long>(pages >> 8); };
    IOLog("Yoga VM: free=%lluM wired=%lluM active=%lluM inactive=%lluM spec=%lluM throttled=%lluM | anon=%lluM file=%lluM | "
          "compressed=%lluM idle_runs=%llu idle_moved=%lluM\n",
          mib(vm_page_free_count), mib(vm_page_wire_count), mib(vm_page_active_count), mib(vm_page_inactive_count),
          mib(vm_page_speculative_count), mib(vm_page_throttled_count), mib(vm_page_pageable_internal_count),
          mib(vm_page_pageable_external_count), mib(c_segment_pages_compressed),
          static_cast<unsigned long long>(vm_idle_compress_runs), mib(vm_idle_compress_pages_moved));
}
extern "C" void surface_gpu_live_report(void) {
    if (gSurface && __atomic_load_n(&gLiveActive, __ATOMIC_ACQUIRE)) yoga_gpu_live_status_report();
    if (gSurfaceClock.points > 1u) {
        const auto &c = gSurfaceClock;
        IOLog("Surface GPU clock: now %u MHz, limit %u, busy %u%%, votes %u (%u refused), %u.%u C at most (chip %u.%u), held back %u times, hangs %u; s at 410/572/760/915: %llu/%llu/%llu/%llu\n",
              c.khz[c.now] / 1000u, c.khz[c.limit] / 1000u, c.busy, c.votes, c.failed, c.hot / 10u, c.hot % 10u, c.chipHot / 10u, c.chipHot % 10u, c.cooled, c.dropped,
              c.spent[1] / 1000u, c.spent[2] / 1000u, c.spent[3] / 1000u, c.spent[4] / 1000u);
    }
}

// The Metal plugin's own account of the render server, as the framework driver keeps it: up to 48 text rows the plugin sends through
// open-type markers (patches/adreno-metal/0001-surface-port.patch puts the problem rows first; boot argument metal-rows=1), the
// latest sixteen progress markers and one failure line per other client process. Printed when the rows changed, at most 24 times.
struct SurfaceClientText { char name[20]; char text[64]; };
extern "C" char native_adreno_metal_rows[48][96];
extern "C" volatile uint32_t native_adreno_metal_rows_seq;
extern "C" SurfaceClientText native_adreno_client_text[8];
extern "C" void surface_gpu_rows_report(void);
extern "C" void surface_gpu_rows_report(void) {
    static uint32_t seen, prints, marksSeen;
    if (!gSurface || !__atomic_load_n(&gLiveActive, __ATOMIC_ACQUIRE)) return;
    const auto &d = native_adreno_metal_diag;
    if (d.marks_total != marksSeen) {
        marksSeen = d.marks_total;
        const unsigned at = marksSeen & 15u;   // the slot the next marker goes to: the oldest of the sixteen
        IOLog("Surface Metal marks: n=%u %x %x %x %x %x %x %x %x %x %x %x %x %x %x %x %x\n", marksSeen,
              d.marks[at & 15u], d.marks[(at + 1u) & 15u], d.marks[(at + 2u) & 15u], d.marks[(at + 3u) & 15u],
              d.marks[(at + 4u) & 15u], d.marks[(at + 5u) & 15u], d.marks[(at + 6u) & 15u], d.marks[(at + 7u) & 15u],
              d.marks[(at + 8u) & 15u], d.marks[(at + 9u) & 15u], d.marks[(at + 10u) & 15u], d.marks[(at + 11u) & 15u],
              d.marks[(at + 12u) & 15u], d.marks[(at + 13u) & 15u], d.marks[(at + 14u) & 15u], d.marks[(at + 15u) & 15u]);
        if (d.report[0] || d.report2[0]) IOLog("Surface Metal lines: r1='%.63s' r2='%.63s'\n", d.report, d.report2);
        for (const auto &client : native_adreno_client_text)
            if (client.name[0]) IOLog("Surface Metal client %.19s: %.63s\n", client.name, client.text);
    }
    const uint32_t seq = native_adreno_metal_rows_seq;
    if (seq == seen || prints >= 24u) return;
    seen = seq;
    ++prints;
    for (unsigned row = 0; row < 48u; ++row) {
        char text[96];
        memcpy(text, native_adreno_metal_rows[row], sizeof(text));
        text[95] = 0;
        if (text[0]) IOLog("Surface Metal row %u.%u: %s\n", prints, row, text);
    }
}

extern "C" bool surface_gpu_live_bringup(void);
extern "C" bool surface_gpu_live_bringup(void) {
    unsigned live = 0;
    if (!PE_parse_boot_argn("surface-gpu-live", &live, sizeof(live)) || live != 1u) return false;
    if (gAttempted) return gLiveActive;
    gAttempted = true;
    gSurface = true;
    // surface-import-maint=0: the experiment of patches/adreno740/0002 (no CPU cache maintenance over imported memory the GPU wrote).
    unsigned importMaint = 1;
    if (PE_parse_boot_argn("surface-import-maint", &importMaint, sizeof(importMaint)) && importMaint == 0) {
        native_adreno_import_acquire_skip[0] = 1;
        IOLog("Surface GPU live: surface-import-maint=0, imported memory is not maintained after GPU writes\n");
    }
    const bool ok = surfaceLiveBringup();
    IOLog("Surface GPU live: %s at stage %u, restart_asks=%u\n", ok ? "up" : "STOPPED", gSurfaceStage, gSurfaceRestartAsks);
    return ok;
}
