// SPDX-License-Identifier: MIT
#pragma once
// Included in the deferred NativeUfs translation unit for IOKit registration.
#include "YogaAdreno.h"
#include "YogaCxVote.h"
#include "YogaGpuBringup.h"
#include "SurfaceGpuGmu.h"
#include "YogaGen70500Fw.h"
#include <pexpert/pexpert.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/task.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>

static bool yogaGpuReadyForProbe;
static bool yogaReadGpuStatus(uint32_t pa, uint32_t &value)
{
    uint32_t checked;
    uint32_t base = pa < 0x03d6a000 ? 0x03d00000 : 0x03d6a000;
    if (!YogaAdreno::registerAddress(base, pa - base, checked)) return false;
    auto *page = IODeviceMemory::withRange(checked & ~4095u, 4096);
    auto *map = page ? page->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly) : nullptr;
    if (page) page->release();
    if (!map) return false;
    bool valid = map->getVirtualAddress() && map->getLength() == 4096 &&
                 map->getPhysicalAddress() == (checked & ~4095u);
    if (valid) value = *reinterpret_cast<volatile const uint32_t *>(
        map->getVirtualAddress() + (checked & 4095));
    map->release();
    return valid;
}

extern "C" bool yoga_gpu_live_bringup(void);
extern "C" bool yoga_gpu_live_is_active(void);
extern "C" void yoga_gpu_live_status_report(void);
extern "C" const uint8_t *yoga_gen70500_gmu_fw(uint32_t *len);
extern "C" const uint8_t *yoga_gen70500_sqe_fw(uint32_t *len);
extern "C" const uint8_t *yoga_gen70500_gmu_fw(uint32_t *len)
{
    if (len) *len = kYogaGen70500GmuFwLen;
    return kYogaGen70500GmuFw;
}
extern "C" const uint8_t *yoga_gen70500_sqe_fw(uint32_t *len)
{
    if (len) *len = kYogaGen70500SqeFwLen;
    return kYogaGen70500SqeFw;
}
// Surface: the Adreno X2 images (0 GMU, 1 SQE, 2 AQE) for the driver glue, which is a separate object; the
// arrays stay in this one so that the kernel carries one copy.
extern "C" const uint8_t *surface_gen80100_fw(unsigned which, uint32_t *len);
extern "C" const uint8_t *surface_gen80100_fw(unsigned which, uint32_t *len)
{
    const uint8_t *fw = which == 0u ? kSurfaceGen80100GmuFw : which == 1u ? kSurfaceGen80100SqeFw
                      : which == 2u ? kSurfaceGen80100AqeFw : nullptr;
    if (len) *len = which == 0u ? kSurfaceGen80100GmuFwLen : which == 1u ? kSurfaceGen80100SqeFwLen
                  : which == 2u ? kSurfaceGen80100AqeFwLen : 0u;
    return fw;
}

// Observe live GPU/Metal state when active, or passive CX rail status otherwise.
extern "C" void yoga_gpu_power_report(void);
extern "C" void yoga_gpu_power_report(void)
{
    if (!__atomic_load_n(&yogaGpuReadyForProbe, __ATOMIC_ACQUIRE)) return;
    if (yoga_gpu_live_is_active()) {
        yoga_gpu_live_status_report();
        return;
    }
    YogaAdreno::Power p = {};
    const char *phase = p.power(yogaReadGpuStatus);
    IOLog("Yoga GPU: userspace %s cx=%x hw=%x busclk=%x gmuclk=%x owned=0\n",
          phase ? phase : "cx-on", p.cx, p.hw, p.busClock, p.gmuClock);
}

extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern "C" bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t val, uint64_t *fault_esr);

static IOMemoryMap *yogaMapMem(uint32_t base, uint32_t size, IOOptionBits cacheMode, IOOptionBits opts)
{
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

static IOMemoryMap *yogaMapMmio(uint32_t base, uint32_t size, IOOptionBits opts)
{
    return yogaMapMem(base, size, kIOMapInhibitCache, opts);
}

static void yogaCleanVa(const void *va, size_t len)
{
    uintptr_t p = reinterpret_cast<uintptr_t>(va) & ~uintptr_t(63);
    const uintptr_t end = (reinterpret_cast<uintptr_t>(va) + len + 63u) & ~uintptr_t(63);
    while (p < end) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
        p += 64u;
    }
    __asm__ volatile("dsb sy; isb" ::: "memory");
}

struct YogaDmaBuf {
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

extern "C" void yoga_gpu_cx_probe(void);
extern "C" void yoga_gpu_cx_probe(void)
{
    if (!__atomic_load_n(&yogaGpuReadyForProbe, __ATOMIC_ACQUIRE)) return;
    unsigned live = 0;
    if (PE_parse_boot_argn("yoga-gpu-live", &live, sizeof(live)) && live == 1u) {
        (void)yoga_gpu_live_bringup();
        return;
    }
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("yoga-cx-probe", &enabled, sizeof(enabled)) || enabled != 1) return;
    unsigned bringup = 0;
    PE_parse_boot_argn("yoga-gpu-bringup", &bringup, sizeof(bringup));

    auto *ccMap = yogaMapMmio(0x03d90000u, 0x10000u, 0);
    if (!ccMap) {
        IOLog("Yoga CX: no validated GPUCC mapping\n");
        return;
    }
    auto *gccMap = yogaMapMmio(0x00171000u, 4096u, kIOMapReadOnly);
    auto *voteMap = yogaMapMmio(0x00152000u, 4096u, kIOMapReadOnly);
    auto *smmuMap = yogaMapMmio(0x03da0000u, bringup == 1 ? 0x40000u : 4096u,
                                bringup == 1 ? 0 : kIOMapReadOnly);
    auto *gpuMap = bringup == 1 ? yogaMapMmio(0x03d00000u, 0x90000u, 0) : nullptr;
    auto *cmdDbMap = bringup == 1
        ? yogaMapMem(0x81c60000u, 0x20000u, kIOMapWriteCombineCache, kIOMapReadOnly)
        : nullptr;

    auto *cc = reinterpret_cast<volatile uint32_t *>(ccMap->getVirtualAddress());
    auto *gcc = gccMap ? reinterpret_cast<volatile const uint32_t *>(gccMap->getVirtualAddress()) : nullptr;
    auto *gccVote = voteMap ? reinterpret_cast<volatile const uint32_t *>(voteMap->getVirtualAddress()) : nullptr;
    auto *smmu = smmuMap ? reinterpret_cast<volatile uint32_t *>(smmuMap->getVirtualAddress()) : nullptr;
    auto *gpu = gpuMap ? reinterpret_cast<volatile uint32_t *>(gpuMap->getVirtualAddress()) : nullptr;
    auto *cmdDb = cmdDbMap ? reinterpret_cast<volatile const uint32_t *>(cmdDbMap->getVirtualAddress()) : nullptr;

    YogaDmaBuf bCb1Pt, bGmuMisc, bIcache, bCb0Pt, bSqe, bRb0, bMemptrs, bTrap, bRt;
    bool dmaOk = false;
    if (bringup == 1 && gpu && smmu && cmdDb) {
        dmaOk = bCb1Pt.alloc(128u * 1024u, true) &&
                bGmuMisc.alloc(64u * 1024u, true) &&
                bIcache.alloc(YogaGpuBringup::kGmuIcacheSize, false) &&
                bCb0Pt.alloc(64u * 1024u, true) &&
                bSqe.alloc(128u * 1024u, true) &&
                bRb0.alloc(32u * 1024u, true) &&
                bMemptrs.alloc(4u * 1024u, true) &&
                bTrap.alloc(4u * 1024u, true) &&
                bRt.alloc(64u * 1024u, true);
    }

    IOLog("Yoga CX: bounded X1E %s vote begin (cc=%llx smmu=%llx gpu=%llx cmddb=%llx dma=%u)\n",
          bringup == 1 ? "Stage-4/5" : "Stage-3",
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(cc)),
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(smmu)),
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(gpu)),
          static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(cmdDb)),
          unsigned(dmaOk));
    YogaCxVote state = {};
    YogaGpuStage3 stage3 = {};
    YogaGpuBringupReport rep4 = {};
    bool ranStage3 = false;
    bool ranBringup = false;

    const char *phase = state.run(
        [cc]() { return cc[0x9108 / 4]; },
        [cc]() { return cc[0x953c / 4]; },
        [cc](uint32_t v) {
            cc[0x9108 / 4] = v;
            __asm__ volatile("dsb sy" ::: "memory");
        },
        [](unsigned us) { IODelay(us); },
        [&](uint32_t &busClk, uint32_t &gmuClk) {
            if (bringup == 1 && dmaOk) {
                ranBringup = true;
                YogaGpuDmaArena arena = {};
                arena.cb1TablesVa = bCb1Pt.va;
                arena.cb1TablesPa = bCb1Pt.pa;
                arena.cb1TablesBytes = bCb1Pt.bytes;
                arena.gmuMiscVa = bGmuMisc.va;
                arena.gmuMiscPa = bGmuMisc.pa;
                arena.icacheVa = bIcache.va;
                arena.icacheBytes = bIcache.bytes;
                arena.cb0TablesVa = bCb0Pt.va;
                arena.cb0TablesPa = bCb0Pt.pa;
                arena.cb0TablesBytes = bCb0Pt.bytes;
                arena.sqeVa = bSqe.va;
                arena.sqePa = bSqe.pa;
                arena.rb0Va = bRb0.va;
                arena.rb0Pa = bRb0.pa;
                arena.memptrsVa = bMemptrs.va;
                arena.memptrsPa = bMemptrs.pa;
                arena.trapVa = bTrap.va;
                arena.trapPa = bTrap.pa;
                arena.rtVa = bRt.va;
                arena.rtPa = bRt.pa;

                YogaGpuBringup::run(
                    arena,
                    kYogaGen70500GmuFw, kYogaGen70500GmuFwLen,
                    kYogaGen70500SqeFw, kYogaGen70500SqeFwLen,
                    [cc](uint32_t off, uint32_t &v, uint64_t &esr) {
                        if (off >= 0x10000u) { v = ~0u; esr = 0; return false; }
                        return yoga_safe_mmio_rd32(cc + off / 4u, &v, &esr);
                    },
                    [cc](uint32_t off, uint32_t v, uint64_t &esr) {
                        if (off >= 0x10000u) { esr = 0; return false; }
                        return yoga_safe_mmio_wr32(cc + off / 4u, v, &esr);
                    },
                    [gpu](uint32_t dw, uint32_t &v, uint64_t &esr) {
                        if ((dw * 4u) >= 0x90000u) { v = ~0u; esr = 0; return false; }
                        return yoga_safe_mmio_rd32(gpu + dw, &v, &esr);
                    },
                    [gpu](uint32_t dw, uint32_t v, uint64_t &esr) {
                        if ((dw * 4u) >= 0x90000u) { esr = 0; return false; }
                        return yoga_safe_mmio_wr32(gpu + dw, v, &esr);
                    },
                    [smmu](uint32_t off, uint32_t &v, uint64_t &esr) {
                        if (off >= 0x40000u) { v = ~0u; esr = 0; return false; }
                        return yoga_safe_mmio_rd32(smmu + off / 4u, &v, &esr);
                    },
                    [smmu](uint32_t off, uint32_t v, uint64_t &esr) {
                        if (off >= 0x40000u) { esr = 0; return false; }
                        return yoga_safe_mmio_wr32(smmu + off / 4u, v, &esr);
                    },
                    [cmdDb](uint32_t off, uint32_t &v, uint64_t &esr) {
                        if (off >= 0x20000u) { v = ~0u; esr = 0; return false; }
                        return yoga_safe_mmio_rd32(cmdDb + off / 4u, &v, &esr);
                    },
                    [&bIcache](uint32_t off) { return bIcache.pagePa(off); },
                    [](const void *va, size_t len) { yogaCleanVa(va, len); },
                    [](unsigned us) { IODelay(us); },
                    rep4);
                busClk = rep4.clkAfter[1];
                gmuClk = rep4.clkAfter[2];
                return;
            }
            ranStage3 = true;
            stage3.run(
                [gcc](uint32_t off) { return (gcc && off < 4096u) ? gcc[off / 4] : ~0u; },
                [gccVote]() { return gccVote ? gccVote[0] : ~0u; },
                [cc](uint32_t off) { return off < 0xa000u ? cc[off / 4] : ~0u; },
                [cc](uint32_t off, uint32_t v) {
                    if (off == 0x911c || off == 0x7000) {
                        cc[off / 4] = v;
                        __asm__ volatile("dsb sy" ::: "memory");
                    }
                },
                [smmu](uint32_t off) { return (smmu && off < 4096u) ? smmu[off / 4] : ~0u; },
                [](unsigned us) { IODelay(us); });
            busClk = stage3.ahbAfter;
            gmuClk = stage3.cxGmu;
        });

    bRt.free();
    bTrap.free();
    bMemptrs.free();
    bRb0.free();
    bSqe.free();
    bCb0Pt.free();
    bIcache.free();
    bGmuMisc.free();
    bCb1Pt.free();
    if (cmdDbMap) cmdDbMap->release();
    if (gpuMap) gpuMap->release();
    if (smmuMap) smmuMap->release();
    if (voteMap) voteMap->release();
    if (gccMap) gccMap->release();
    ccMap->release();

    IOLog("Yoga CX: %s before=%x/%x vote=%x hw=%x busclk=%x gmuclk=%x polls=%u restored=%x/%x owned=0\n",
          phase, state.before, state.initial, state.during, state.observed,
          state.busClock, state.gmuClock, state.polls,
          state.after, state.finalStatus);
    if (ranBringup) {
        IOLog("Yoga GPU4: phase=%s step=%u faults=%u clk_mask=%x clk=%x/%x/%x/%x/%x/%x/%x/%x\n",
              rep4.phase, rep4.lastStep, rep4.faultCount, rep4.clkReadyMask,
              rep4.clkAfter[0], rep4.clkAfter[1], rep4.clkAfter[2], rep4.clkAfter[3],
              rep4.clkAfter[4], rep4.clkAfter[5], rep4.clkAfter[6], rep4.clkAfter[7]);
        IOLog("Yoga GPU4 SMMU: scr0=%x->%x idr=%x/%x/%x gfsr=%x valid=%u cb1_pt=%u cb0_pt=%u rb5=%x/%x/%x rb0=%x/%x/%x cb1_fsr=%x far=%x:%x syn=%x cb0_fsr=%x\n",
              rep4.smmuScr0, rep4.smmuScr0After, rep4.smmuIdr0, rep4.smmuIdr1, rep4.smmuIdr2, rep4.smmuGfsr,
              rep4.smmuValidSmr, rep4.cb1TablesUsed, rep4.cb0TablesUsed,
              rep4.smr5Rb, rep4.s2cr5Rb, rep4.cb1SctlrRb,
              rep4.smr0Rb, rep4.s2cr0Rb, rep4.cb0SctlrRb,
              rep4.cb1Fsr, rep4.cb1FarHi, rep4.cb1FarLo, rep4.cb1Fsynr0, rep4.cb0Fsr);
        if (rep4.faultCount > 0u) {
            const unsigned n = rep4.faultCount > 6u ? 6u : rep4.faultCount;
            for (unsigned i = 0; i < n; ++i) {
                const auto &f = rep4.faults[i];
                IOLog("Yoga GPU4 FAULT[%u/%u]: step=%u reg=%u off=0x%x %s esr=0x%llx\n",
                      i, rep4.faultCount, unsigned(f.step), unsigned(f.region), f.off,
                      f.isWrite ? "WR" : "RD", static_cast<unsigned long long>(f.esr));
            }
        }
        IOLog("Yoga GPU4 GMU: fw=%u/%u/%uB ver=%x init=%x ready=%u hfi=%x ready=%u g2h=%x log=%x/%x/%x/%x\n",
              rep4.itcmWords, rep4.dtcmWords, rep4.icacheBytesLoaded, rep4.coreFwVer,
              rep4.fwInitResult, unsigned(rep4.gmuReady), rep4.hfiStatus, unsigned(rep4.hfiReady),
              rep4.g2hInfo, rep4.gmuLog[0], rep4.gmuLog[1], rep4.gmuLog[2], rep4.gmuLog[3]);
        IOLog("Yoga GPU4 HFI: cmddb=%x mask=%x gx=%x/%x cx=%x/%x steps=%x err=%d oob=%x pwr=%x gx_on=%u rbbm=%x\n",
              rep4.cmdDbMagic, rep4.cmdDbFoundMask, rep4.gxVote0, rep4.gxVote1, rep4.cxVote0, rep4.cxVote1,
              rep4.hfiStepMask, rep4.hfiLastErr, rep4.oobG2h, rep4.gxPwrStatus,
              unsigned(rep4.gxOn), rep4.rbbmStatus);
        IOLog("Yoga GPU4 SQE: fence=%x ok=%u r=%u w=%u rbbm=%x int=%x hwf=%x a2d_fence=%x px=%x/%x ok=%u\n",
              rep4.sqeFenceGot, unsigned(rep4.sqeFenceOk), rep4.sqeRptr, rep4.sqeWptr,
              rep4.sqeRbbm, rep4.sqeInt, rep4.sqeHwf,
              rep4.a2dFenceGot, rep4.a2dPx0, rep4.a2dPxMid, unsigned(rep4.a2dOk));
    }
    if (ranStage3) {
        IOLog("Yoga GPU3 GCC: cfg=%x qmip=%x memnoc=%x dvm=%x axi=%x pllvote=%x\n",
              stage3.gccCfgAhb, stage3.gccQmipAhb, stage3.gccMemnoc,
              stage3.gccDvm, stage3.gccDdrssAxi, stage3.gccPllVote);
        IOLog("Yoga GPU3 CC: gx=%x pll1=%x/%x/%x/%x gmu_rcg=%x/%x hub_rcg=%x/%x cxo_aon=%x demet=%x cxo=%x hub_int=%x\n",
              stage3.gxGdscr, stage3.pll1Mode, stage3.pll1Opmode, stage3.pll1L, stage3.pll1User,
              stage3.gmuCmd, stage3.gmuCfg, stage3.hubCmd, stage3.hubCfg,
              stage3.cxoAon, stage3.demet, stage3.cxo, stage3.hubCxInt);
        IOLog("Yoga GPU3 CLK: ahb=%x->%x->%x smmu=%x->%x->%x polls=%u ready=%u\n",
              stage3.ahbBefore, stage3.ahbAfter, stage3.ahbRestored,
              stage3.smmuClkBefore, stage3.smmuClkAfter, stage3.smmuClkRestored,
              stage3.smmuClkPolls, unsigned(stage3.clocksReady));
        IOLog("Yoga GPU3 SMMU: read=%u scr0=%x idr0=%x idr1=%x idr2=%x gfsr=%x num_smr=%u num_cb=%u valid=%u first=%x/%x/%x\n",
              unsigned(stage3.smmuRead), stage3.scr0, stage3.idr0, stage3.idr1, stage3.idr2, stage3.gfsr,
              stage3.idr0 & 0xffu, stage3.idr1 & 0xffu, stage3.smrValidCount,
              stage3.smrFirstIdx, stage3.smrFirstVal, stage3.s2crFirstVal);
    }
}

class YogaAdrenoPlatform final : public IOService {
    OSDeclareDefaultStructors(YogaAdrenoPlatform)
public:
    bool start(IOService *provider) override {
        auto *node = IORegistryEntry::fromPath("/chosen/yoga-gpu", gIODTPlane);
        if (!node) return false;
        const char *bad = YogaAdreno::probe([&](const char *key, uint32_t &value) {
            auto *p = OSDynamicCast(OSData, node->getProperty(key));
            if (!p || p->getLength() != sizeof(value)) return false;
            memcpy(&value, p->getBytesNoCopy(), sizeof(value));
            return true;
        });
        node->release();
        if (bad) {
            IOLog("Yoga GPU: rejected ADT field %s\n", bad);
            return false;
        }
        if (!IOService::start(provider)) return false;
        OSArray *regions = OSArray::withCapacity(3);
        bool ok = regions && setProperty("chip-id", 0x43050c01, 32) &&
                  setProperty("HardwareAcceleration", false);
        // Descriptors only. Power, firmware, IOMMU and interrupt routing
        // must be established before a GMU client can map these ranges.
        for (unsigned i = 0; ok && i < 3; ++i) {
            const uint32_t bases[] = {0x03d00000, 0x03d6a000, 0x03da0000};
            const uint32_t sizes[] = {0x40000, 0x35000, 0x40000};
            uint32_t end;
            if (!YogaAdreno::registerAddress(bases[i], sizes[i] - 4, end) ||
                end != bases[i] + sizes[i] - 4) {
                ok = false;
                break;
            }
            auto *mem = IODeviceMemory::withRange(bases[i], sizes[i]);
            ok = mem && regions->setObject(mem);
            if (mem) mem->release();
        }
        if (ok) setDeviceMemory(regions);
        if (regions) regions->release();
        if (!ok || getDeviceMemoryCount() != 3) {
            IOService::stop(provider);
            return false;
        }
        YogaAdreno::State state = {};
        const char *phase = state.sample(yogaReadGpuStatus);
        __atomic_store_n(&yogaGpuReadyForProbe, true, __ATOMIC_RELEASE);
        setProperty("PowerAndRingState", phase);
        IOLog("Yoga GPU: %s cx=%x hw=%x busclk=%x gmuclk=%x gx=%x ahb=%x rbbm=%x sqe=%x rb=%x r=%u w=%u words=%u owned=0\n",
              phase, state.cx, state.hw, state.busClock, state.gmuClock,
              state.gx, state.ahb, state.status, state.sqe,
              state.control, state.read, state.write, state.words);
        setName("Yoga Adreno X1-85 platform");
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(YogaAdrenoPlatform, IOService)

// Surface: one read-only look at the Adreno X2 power state, called once from the sampler. Nothing is written.
// Addresses are those of mainline glymur.dtsi (gpucc 0x03d90000, gxclkctl 0x03d64000, cx_mem 0x03d9e000,
// adreno_smmu 0x03da0000, qfprom 0x361c8000); the DSDT of this board gives the same GFX_REGS base 0x03d00000.
// Register offsets: gpucc-glymur.c, gxclkctl-kaanapali.c and the A8XX CX_MISC block of a6xx.xml.
static bool surfaceGpuRead(const char *what, uint32_t address, bool settle, uint32_t &value)
{
    value = 0;
    if (settle) {
        // The log writer commits every 2 s. If this read stalls the bus, the line below is already on the disk.
        IOLog("Surface GPU: next %s @0x%x\n", what, address);
        IOSleep(2500);
    }
    auto *map = yogaMapMem(address & ~4095u, 4096u, kIOMapInhibitCache, kIOMapReadOnly);
    if (!map) {
        IOLog("Surface GPU: %s @0x%x map failed\n", what, address);
        return false;
    }
    uint64_t esr = 0;
    const bool ok = yoga_safe_mmio_rd32(
        reinterpret_cast<const volatile uint32_t *>(map->getVirtualAddress() + (address & 4095u)), &value, &esr);
    map->release();
    IOLog("Surface GPU: %s @0x%x = 0x%08x %s esr=0x%llx\n", what, address, value, ok ? "ok" : "FAULT",
          (unsigned long long)esr);
    return ok;
}

extern "C" void surface_gpu_probe(void);
extern "C" void surface_gpu_probe(void)
{
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("surface-gpu-probe", &enabled, sizeof(enabled)) || enabled != 1) return;
    IOLog("Surface GPU: read-only probe start\n");
    uint32_t bin = 0, cx = 0, value = 0, ahb = 0, smmuVote = 0;
    if (surfaceGpuRead("qfprom gpu-speed-bin", 0x361c8138u, true, bin))
        IOLog("Surface GPU: speed bin field = 0x%x\n", bin & 0x1ffu);
    if (!surfaceGpuRead("gpucc cx_gdscr", 0x03d99080u, true, cx)) {
        IOLog("Surface GPU: probe end, GPUCC not readable\n");
        return;
    }
    surfaceGpuRead("gpucc ahb_clk", 0x03d990bcu, false, ahb);
    surfaceGpuRead("gpucc cx_gmu_clk", 0x03d990d4u, false, value);
    surfaceGpuRead("gpucc cxo_clk", 0x03d990e4u, false, value);
    surfaceGpuRead("gpucc hub_cx_int_clk", 0x03d990e8u, false, value);
    surfaceGpuRead("gpucc rscc_hub_aon_clk", 0x03d993e8u, false, value);
    surfaceGpuRead("gpucc gx_ahb_ff_clk", 0x03d99064u, false, value);
    surfaceGpuRead("gpucc gpu_smmu_vote_clk", 0x03d97000u, false, smmuVote);
    const bool cxOn = cx >> 31, ahbOn = !(ahb >> 31);
    IOLog("Surface GPU: cx_gdsc %s, ahb_clk %s, smmu_vote %s\n", cxOn ? "ON" : "off", ahbOn ? "running" : "off",
          !(smmuVote >> 31) ? "running" : "off");
    if (!cxOn || !ahbOn) {
        // Registers behind a collapsed domain are left alone: a read there can stall instead of faulting.
        IOLog("Surface GPU: probe end, CX domain is down: CX_MISC, GX and SMMU registers not read\n");
        return;
    }
    surfaceGpuRead("cx_misc gfx_pwr_clk_status", 0x03d9e20cu, true, value);
    surfaceGpuRead("cx_misc slice_enable_final", 0x03d9e21cu, false, value);
    surfaceGpuRead("cx_misc sw_fuse_value", 0x03d9f000u, true, value);
    surfaceGpuRead("gxclkctl gx_gdscr", 0x03d68024u, true, value);
    if (!(smmuVote >> 31)) {
        surfaceGpuRead("smmu idr0", 0x03da0020u, true, value);
        surfaceGpuRead("smmu idr1", 0x03da0024u, false, value);
        surfaceGpuRead("smmu idr2", 0x03da0028u, false, value);
    }
    IOLog("Surface GPU: probe end\n");
}

// Surface: bounded cold boot of the Adreno X2 GMU with the public gen80100 image, called once from the sampler
// after the read-only probe. surface-gpu-gmu=1 stops at the HFI control handshake; =2 goes on through the HFI
// start messages and one GX power-on, then lets the GMU slumber. SurfaceGpuGmu::run undoes its own changes.
extern "C" void surface_gpu_gmu_boot(void);
extern "C" void surface_gpu_gmu_boot(void)
{
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("surface-gpu-gmu", &enabled, sizeof(enabled)) || (enabled < 1 || enabled > 3)) return;
    IOLog("Surface GMU: bounded boot start, mode %u, image %u bytes\n", enabled, kSurfaceGen80100GmuFwLen);
    auto *ccMap = yogaMapMmio(0x03d90000u, 0xa000u, 0);
    auto *gpuMap = yogaMapMmio(0x03d00000u, 0x90000u, 0);
    auto *smmuMap = yogaMapMmio(0x03da0000u, 0x40000u, 0);
    auto *gccMap = yogaMapMmio(0x00171000u, 0x1000u, 0);
    auto *cxMap = yogaMapMmio(0x03d9e000u, 0x2000u, kIOMapReadOnly);
    // The AOP command database (aop-cmd-db@81c60000 in glymur.dtsi) holds the rail levels and bus nodes.
    auto *cmdDbMap = enabled >= 2 ? yogaMapMem(0x81c60000u, 0x20000u, kIOMapWriteCombineCache, kIOMapReadOnly) : nullptr;
    YogaDmaBuf tables, misc, debug, icache, gpuTables, gpuMem;
    const bool dma = tables.alloc(128u * 1024u, true) && misc.alloc(64u * 1024u, true) &&
                     debug.alloc(SurfaceGpuGmu::kDebugSize, true) && icache.alloc(SurfaceGpuGmu::kIcacheSize, false) &&
                     (enabled < 3 || (gpuTables.alloc(64u * 1024u, true) && gpuMem.alloc(256u * 1024u, true)));
    SurfaceGmuReport rep = {};
    if (ccMap && gpuMap && smmuMap && gccMap && cxMap && dma && (enabled == 1 || cmdDbMap)) {
        auto *cc = reinterpret_cast<volatile uint32_t *>(ccMap->getVirtualAddress());
        auto *gpu = reinterpret_cast<volatile uint32_t *>(gpuMap->getVirtualAddress());
        auto *smmu = reinterpret_cast<volatile uint32_t *>(smmuMap->getVirtualAddress());
        auto *gcc = reinterpret_cast<volatile uint32_t *>(gccMap->getVirtualAddress());
        auto *cx = reinterpret_cast<volatile const uint32_t *>(cxMap->getVirtualAddress());
        auto *cmdDb = cmdDbMap ? reinterpret_cast<volatile const uint32_t *>(cmdDbMap->getVirtualAddress()) : nullptr;
        SurfaceGmuArena arena = {};
        arena.cb1TablesVa = tables.va;
        arena.cb1TablesPa = tables.pa;
        arena.cb1TablesBytes = tables.bytes;
        arena.miscVa = misc.va;
        arena.miscPa = misc.pa;
        arena.debugVa = debug.va;
        arena.debugPa = debug.pa;
        arena.icacheVa = icache.va;
        arena.icacheBytes = icache.bytes;
        if (enabled >= 3) {
            arena.gpuTablesVa = gpuTables.va;
            arena.gpuTablesPa = gpuTables.pa;
            arena.gpuTablesBytes = gpuTables.bytes;
            arena.gpuMemVa = gpuMem.va;
            arena.gpuMemPa = gpuMem.pa;
            arena.gpuMemBytes = gpuMem.bytes;
        }
        SurfaceGpuGmu::run(
            enabled, arena, kSurfaceGen80100GmuFw, kSurfaceGen80100GmuFwLen,
            kSurfaceGen80100SqeFw, kSurfaceGen80100SqeFwLen, kSurfaceGen80100AqeFw, kSurfaceGen80100AqeFwLen,
            [cc](uint32_t off, uint32_t &v, uint64_t &esr) {
                if (off >= 0xa000u) { v = ~0u; esr = 0; return false; }
                return yoga_safe_mmio_rd32(cc + off / 4u, &v, &esr);
            },
            [cc](uint32_t off, uint32_t v, uint64_t &esr) {
                if (off >= 0xa000u) { esr = 0; return false; }
                return yoga_safe_mmio_wr32(cc + off / 4u, v, &esr);
            },
            [gpu](uint32_t dw, uint32_t &v, uint64_t &esr) {
                if (dw >= 0x90000u / 4u) { v = ~0u; esr = 0; return false; }
                return yoga_safe_mmio_rd32(gpu + dw, &v, &esr);
            },
            [gpu](uint32_t dw, uint32_t v, uint64_t &esr) {
                if (dw >= 0x90000u / 4u) { esr = 0; return false; }
                return yoga_safe_mmio_wr32(gpu + dw, v, &esr);
            },
            [smmu](uint32_t off, uint32_t &v, uint64_t &esr) {
                if (off >= 0x40000u) { v = ~0u; esr = 0; return false; }
                return yoga_safe_mmio_rd32(smmu + off / 4u, &v, &esr);
            },
            [smmu](uint32_t off, uint32_t v, uint64_t &esr) {
                if (off >= 0x40000u) { esr = 0; return false; }
                return yoga_safe_mmio_wr32(smmu + off / 4u, v, &esr);
            },
            [gcc](uint32_t off, uint32_t &v, uint64_t &esr) {
                if (off >= 0x1000u) { v = ~0u; esr = 0; return false; }
                return yoga_safe_mmio_rd32(gcc + off / 4u, &v, &esr);
            },
            [gcc](uint32_t off, uint32_t v, uint64_t &esr) {
                if (off != 0x10u) { esr = 0; return false; }
                return yoga_safe_mmio_wr32(gcc + off / 4u, v, &esr);
            },
            [cx](uint32_t off, uint32_t &v, uint64_t &esr) {
                if (off >= 0x2000u) { v = ~0u; esr = 0; return false; }
                return yoga_safe_mmio_rd32(cx + off / 4u, &v, &esr);
            },
            [cmdDb](uint32_t off, uint32_t &v, uint64_t &esr) {
                if (!cmdDb || off >= 0x20000u) { v = ~0u; esr = 0; return false; }
                return yoga_safe_mmio_rd32(cmdDb + off / 4u, &v, &esr);
            },
            [&icache](uint32_t off) { return icache.pagePa(off); },
            [](const void *va, size_t len) { yogaCleanVa(va, len); },
            [](unsigned us) { IODelay(us); },
            [](const char *name) {
                // Console lines reach the on-disk log late (boot 10: up to ~12 s after IOLog returned), so a
                // stage that stalls may not leave its name; the pause gives the writer its best chance.
                IOLog("Surface GMU: next %s\n", name);
                IOSleep(4000);
            },
            rep);
    } else {
        rep.phase = "no-resources";
    }
    IOLog("Surface GMU: phase=%s step=%u faults=%u maps=%u%u%u%u%u dma=%u\n", rep.phase, rep.lastStep, rep.faultCount,
          unsigned(!!ccMap), unsigned(!!gpuMap), unsigned(!!smmuMap), unsigned(!!gccMap), unsigned(!!cxMap), unsigned(dma));
    IOLog("Surface GMU clk: cx_gdscr=%x ready=%x ahb=%x>%x gmu=%x>%x cxo=%x>%x hub=%x>%x rscc=%x>%x smmu=%x>%x gemnoc=%x>%x\n",
          rep.cxGdscr, rep.clkReadyMask, rep.clkBefore[0], rep.clkAfter[0], rep.clkBefore[1], rep.clkAfter[1],
          rep.clkBefore[2], rep.clkAfter[2], rep.clkBefore[3], rep.clkAfter[3], rep.clkBefore[4], rep.clkAfter[4],
          rep.clkBefore[5], rep.clkAfter[5], rep.gemnocBefore, rep.gemnocAfter);
    IOLog("Surface GMU rcg: gmu=%x/%x hub=%x/%x pll0=%x l=%x tcm_ret=%x slices=%x sw_fuse=%x\n", rep.gmuRcgCmd,
          rep.gmuRcgCfg, rep.hubRcgCmd, rep.hubRcgCfg, rep.pll0Mode, rep.pll0L, rep.tcmRet, rep.sliceMask, rep.swFuse);
    IOLog("Surface GMU smmu: scr0=%x>%x idr=%x/%x/%x gfsr=%x valid=%u pt=%u smr5=%x s2cr5=%x cb1_sctlr=%x\n",
          rep.smmuScr0, rep.smmuScr0After, rep.smmuIdr0, rep.smmuIdr1, rep.smmuIdr2, rep.smmuGfsr, rep.smmuValidSmr,
          rep.cb1TablesUsed, rep.smr5Rb, rep.s2cr5Rb, rep.cb1SctlrRb);
    for (unsigned i = 0; i < rep.smmuValidSmr && i < 4u; ++i)
        IOLog("Surface GMU smmu: valid smr[%u]=%x s2cr=%x\n", rep.validSmrIndex[i], rep.validSmr[i], rep.validS2cr[i]);
    IOLog("Surface GMU fw: itcm=%u dtcm=%u icache=%uB dummy=%uB unmatched=%u@%x ver=%x\n", rep.itcmWords,
          rep.dtcmWords, rep.icacheBytesLoaded, rep.dummyBytesLoaded, rep.unmatchedBlocks, rep.firstUnmatchedAddr,
          rep.coreFwVer);
    IOLog("Surface GMU start: init=%x polls=%u ready=%u hfi=%x polls=%u ready=%u hfi_ver=%x\n", rep.fwInitResult,
          rep.fwInitPolls, unsigned(rep.gmuReady), rep.hfiStatus, rep.hfiPolls, unsigned(rep.hfiReady), rep.hfiVersion);
    IOLog("Surface GMU end: g2h=%x ao_int=%x fence=%x pwr_clk=%x cb1_fsr=%x far=%x:%x syn=%x log=%x/%x/%x/%x/%x/%x/%x/%x\n",
          rep.g2hInfo, rep.aoIntStatus, rep.fenceStatus, rep.pwrClkStatus, rep.cb1Fsr, rep.cb1FarHi, rep.cb1FarLo,
          rep.cb1Fsynr0, rep.gmuLog[0], rep.gmuLog[1], rep.gmuLog[2], rep.gmuLog[3], rep.gmuLog[4], rep.gmuLog[5],
          rep.gmuLog[6], rep.gmuLog[7]);
    if (enabled >= 2) {
        IOLog("Surface GMU cmddb: magic=%x found=%x gfx=%u:%u/%u/%u/%u/%u/%u/%u/%u sec=%u mx=%u:%u/%u/%u/%u cx=%u:%u/%u/%u/%u gbx=%u\n",
              rep.cmdDbMagic, rep.cmdDbFound, rep.gfxCount, rep.gfxLevels[0], rep.gfxLevels[1], rep.gfxLevels[2],
              rep.gfxLevels[3], rep.gfxLevels[4], rep.gfxLevels[5], rep.gfxLevels[6], rep.gfxLevels[7], rep.secCount,
              rep.mxCount, rep.mxLevels[0], rep.mxLevels[1], rep.mxLevels[2], rep.mxLevels[3], rep.cxCount,
              rep.cxLevels[0], rep.cxLevels[1], rep.cxLevels[2], rep.cxLevels[3], rep.gbxCount);
        IOLog("Surface GMU votes: gx=%x/%x dep=%x/%x cx=%x/%x bcm=%x/%x/%x cn0=%x unit=%x/%x/%x wv=%x/%x/%x bw0=%x/%x/%x bw1=%x/%x/%x wait=%x\n",
              rep.gxVote[0], rep.gxVote[1], rep.depVote[0], rep.depVote[1], rep.cxVote[0], rep.cxVote[1],
              rep.bcmAddr[0], rep.bcmAddr[1], rep.bcmAddr[2], rep.bcmAddr[3], rep.bcmUnit[0], rep.bcmUnit[1],
              rep.bcmUnit[2], rep.bcmWidthVcd[0], rep.bcmWidthVcd[1], rep.bcmWidthVcd[2], rep.bwVote[0][0],
              rep.bwVote[0][1], rep.bwVote[0][2], rep.bwVote[1][0], rep.bwVote[1][1], rep.bwVote[1][2], rep.ddrWait);
        IOLog("Surface GMU hfi: steps=%x err=%d rx_id=%u rx=%x/%x/%x/%x fw_err=%x:%x/%x\n", rep.hfiStepMask,
              rep.hfiLastErr, rep.hfiRxId, rep.hfiRxWords[0], rep.hfiRxWords[1], rep.hfiRxWords[2], rep.hfiRxWords[3],
              rep.hfiErrCode, rep.hfiErrPayload[0], rep.hfiErrPayload[1]);
        IOLog("Surface GMU gx: oob=%x polls=%u pwr=%x gdscr=%x cx_misc=%x on=%u rbbm=%x\n", rep.oobG2h, rep.oobPolls,
              rep.gxPwrStatus, rep.gxGdscr, rep.cxMiscPwr, unsigned(rep.gxOn), rep.rbbmStatus);
        IOLog("Surface GMU down: slumber=%d busy=%x polls=%u ok=%u pwr=%x gdscr=%x rsc=%x polls=%u slept=%u\n",
              rep.slumberErr, rep.busyStatus, rep.busyPolls, unsigned(rep.slumbered), rep.pwrAfter, rep.gxGdscrAfter,
              rep.rscStatus, rep.rscPolls, unsigned(rep.rscSlept));
    }
    if (enabled >= 3) {
        IOLog("Surface GPU: phase=%s pt=%u smr=%x/%x s2cr0=%x cb0_sctlr=%x gx_clk=%x/%x/%x/%x\n", rep.gpuPhase,
              rep.cb0TablesUsed, rep.smr0Rb, rep.smr1Rb, rep.s2cr0Rb, rep.cb0SctlrRb, rep.gxBranch[0], rep.gxBranch[1],
              rep.gxBranch[2], rep.gxBranch[3]);
        IOLog("Surface GPU init: rbbm=%x int0=%x sqe_base=%x sqe_cntl=%x prot_cntl=%x prot0=%x wptr=%u rptr=%u polls=%u ok=%u\n",
              rep.rbbmBefore, rep.int0Before, rep.sqeBaseRb, rep.sqeCntlRb, rep.protectCntlRb, rep.protect0Rb,
              rep.cpInitWptr, rep.cpInitRptr, rep.cpInitPolls, unsigned(rep.cpInitOk));
        IOLog("Surface GPU cp: rbbm=%x int0=%x global=%x br_hwfault=%x br_int=%x br_pipe=%x br_sqe=%x\n", rep.rbbmAfterInit,
              rep.int0AfterInit, rep.cpGlobalAfterInit, rep.brHwFault, rep.brIntStatus, rep.brPipeStatus, rep.brSqeStatus);
        IOLog("Surface GPU fence: secvid=%x gmem_protect=%x int0=%x wptr=%u rptr=%u shadow=%u got=%x polls=%u ok=%u\n",
              rep.secvidRb, rep.gmemProtectRb, rep.int0AfterSecure, rep.fenceWptr, rep.fenceRptr, rep.shadowRptr,
              rep.fenceGot, rep.fencePolls, unsigned(rep.fenceOk));
        IOLog("Surface GPU end: rbbm=%x int0=%x global=%x gfsr=%x cb0_fsr=%x far=%x:%x syn=%x gbif=%x/%x polls=%u/%u\n",
              rep.rbbmEnd, rep.int0End, rep.cpGlobalEnd, rep.gfsrEnd, rep.cb0Fsr, rep.cb0FarHi, rep.cb0FarLo, rep.cb0Fsynr0,
              rep.gbifAck[0], rep.gbifAck[1], rep.gbifPolls[0], rep.gbifPolls[1]);
    }
    for (unsigned i = 0; i < rep.faultCount && i < 6u; ++i) {
        const auto &f = rep.faults[i];
        IOLog("Surface GMU FAULT[%u/%u]: step=%u region=%u off=0x%x %s esr=0x%llx\n", i, rep.faultCount,
              unsigned(f.step), unsigned(f.region), f.off, f.isWrite ? "WR" : "RD",
              static_cast<unsigned long long>(f.esr));
    }
    gpuMem.free();
    gpuTables.free();
    icache.free();
    debug.free();
    misc.free();
    tables.free();
    if (cmdDbMap) cmdDbMap->release();
    if (cxMap) cxMap->release();
    if (gccMap) gccMap->release();
    if (smmuMap) smmuMap->release();
    if (gpuMap) gpuMap->release();
    if (ccMap) ccMap->release();
}

static void yogaPublishPlatform(IOService *provider, IOService *service, const char *kind)
{
    const bool attached = service && service->init(static_cast<OSDictionary *>(nullptr)) &&
                          service->attach(provider);
    const bool started = attached && service->start(provider);
    if (attached && !started) service->detach(provider);
    if (service) service->release();
    IOLog("Yoga %s: registered=%u\n", kind, (unsigned)started);
}
extern "C" IOService *yoga_keyevents_allocate(void);
extern "C" IOService *yoga_watchdog_allocate(void);
extern "C" void yoga_start_services(IOService *, bool, bool);
extern "C" void yoga_start_services(IOService *provider, bool events, bool watchdog)
{
    if (watchdog) yogaPublishPlatform(provider, yoga_watchdog_allocate(), "WD status");
    if (events) yogaPublishPlatform(provider, yoga_keyevents_allocate(), "AKS software dev client (no SEP)");
    // Surface: YogaAdrenoPlatform::start samples Adreno X1-85 power and ring registers at 0x03d00000.. without a
    // guard. This board has another GPU (X2-45) whose power state at boot is unknown, so the platform is not
    // published; yogaGpuReadyForProbe then stays false and the periodic GPU reports return at once.
    (void)sizeof(YogaAdrenoPlatform);
    IOLog("Surface: Adreno platform not published on this board\n");
}
