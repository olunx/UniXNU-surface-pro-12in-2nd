// SPDX-License-Identifier: MIT
#pragma once
// Surface Pro 12-inch 2nd Edition: bounded cold boot of the Adreno X2 GMU (A8xx GEN2, gen80100 firmware) from EL1.
//
// The order and values follow mainline drm/msm (a6xx_gmu_resume, a6xx_gmu_fw_start, a6xx_gmu_fw_load,
// a6xx_gmu_start, a6xx_gmu_hfi_start) for adreno_is_a8xx; the SMMU context for the GMU stream (SID 5) and the
// HFI table are those of YogaGpuBringup.h, which ran on the X1-85. Mode 1 stops after the HFI control handshake
// (run on the device in boot 10). Mode 2 goes on as a6xx_hfi_start and a6xx_gmu_set_oob do: performance table
// (HFI_H2F_MSG_TABLE, the a8xx form), bus table, core firmware start, start, one GX_BW_PERF_VOTE for the lowest
// operating point, then the GPU_SET out-of-band request that makes the GMU power the GX domain. It reads the
// power status and RBBM_STATUS, and shuts down as a6xx_gmu_shutdown does: release the request, prepare-slumber,
// reset the core, RSC sleep request. In every mode the SMMU entry is removed and every clock bit that was changed
// is restored before it returns.
//
// Register offsets: a6xx_gmu.xml and a6xx.xml (dwords from the GPU base 0x03d00000), gpucc-glymur.c,
// gcc-glymur.c (gcc_gpu_gemnoc_gfx_clk).
#include "YogaGpuBringup.h"

struct SurfaceGmuArena {
    uint8_t *cb1TablesVa = nullptr;   // page tables of the GMU context, contiguous
    uint64_t cb1TablesPa = 0;
    uint32_t cb1TablesBytes = 0;
    uint8_t *miscVa = nullptr;        // 64 KiB contiguous: dummy 16K, spare 16K, hfi 16K, log 16K
    uint64_t miscPa = 0;
    uint8_t *debugVa = nullptr;       // 32 KiB contiguous, mapped at 0x60400000 as mainline does
    uint64_t debugPa = 0;
    uint8_t *icacheVa = nullptr;      // 16 MiB - 16 KiB, page-mapped
    uint32_t icacheBytes = 0;
};

struct SurfaceGmuReport {
    struct Fault {
        uint8_t step = 0;     // 1 clocks, 2 smmu audit, 3 smmu program, 4 gmu load, 5 gmu start, 6 quiesce, 7 hfi, 8 gx, 9 slumber
        uint8_t region = 0;   // 1 gpucc, 2 smmu, 3 gpu/gmu, 4 gcc, 5 cx_misc, 6 cmd-db
        uint8_t isWrite = 0;
        uint32_t off = 0;
        uint64_t esr = 0;
    };
    const char *phase = "not-run";
    uint32_t lastStep = 0, faultCount = 0;
    Fault faults[6] = {};

    uint32_t cxGdscr = 0, gemnocBefore = 0, gemnocAfter = 0;
    uint32_t clkBefore[6] = {}, clkAfter[6] = {}, clkReadyMask = 0;
    uint32_t gmuRcgCmd = 0, gmuRcgCfg = 0, hubRcgCmd = 0, hubRcgCfg = 0, pll0Mode = 0, pll0L = 0;

    uint32_t smmuScr0 = 0, smmuIdr0 = 0, smmuIdr1 = 0, smmuIdr2 = 0, smmuGfsr = 0;
    uint32_t smmuValidSmr = 0, validSmrIndex[4] = {}, validSmr[4] = {}, validS2cr[4] = {};
    uint32_t cb1TablesUsed = 0, smmuScr0After = 0, smr5Rb = 0, s2cr5Rb = 0, cb1SctlrRb = 0;

    uint32_t tcmRet = 0, sliceMask = 0, swFuse = 0;
    uint32_t itcmWords = 0, dtcmWords = 0, icacheBytesLoaded = 0, dummyBytesLoaded = 0, unmatchedBlocks = 0;
    uint32_t firstUnmatchedAddr = 0, coreFwVer = 0;
    uint32_t fwInitResult = 0, fwInitPolls = 0, hfiStatus = 0, hfiPolls = 0, hfiVersion = 0;
    uint32_t pwrClkStatus = 0, aoIntStatus = 0, fenceStatus = 0;
    uint32_t g2hInfo = 0, cb1Fsr = 0, cb1FarLo = 0, cb1FarHi = 0, cb1Fsynr0 = 0;
    uint32_t gmuLog[8] = {};
    bool gmuReady = false, hfiReady = false;

    // mode 2
    uint32_t cmdDbMagic = 0, cmdDbFound = 0;
    uint16_t gfxLevels[8] = {}, cxLevels[8] = {}, mxLevels[8] = {};
    uint32_t gfxCount = 0, secCount = 0, mxCount = 0, cxCount = 0, gbxCount = 0;
    uint32_t gxVote[2] = {}, depVote[2] = {}, cxVote[2] = {};
    uint32_t bcmAddr[4] = {}, bcmUnit[3] = {}, bcmWidthVcd[3] = {}, bwVote[2][3] = {}, ddrWait = 0;
    uint32_t hfiStepMask = 0, hfiRxId = 0, hfiRxWords[4] = {}, hfiErrCode = 0, hfiErrPayload[2] = {};
    int32_t hfiLastErr = 0;
    uint32_t oobG2h = 0, oobPolls = 0, gxPwrStatus = 0xffffffffu, gxGdscr = 0, rbbmStatus = 0, cxMiscPwr = 0;
    int32_t slumberErr = 0;
    uint32_t busyStatus = 0, busyPolls = 0, rscStatus = 0, rscPolls = 0, pwrAfter = 0, gxGdscrAfter = 0;
    bool gxOn = false, slumbered = false, rscSlept = false;

    void recordFault(uint8_t step, uint8_t region, uint8_t isWrite, uint32_t off, uint64_t esr) {
        if (faultCount < 6u) faults[faultCount] = {step, region, isWrite, off, esr};
        ++faultCount;
    }
};

struct SurfaceGpuGmu {
    // GPUCC byte offsets (gpucc-glymur.c)
    static constexpr uint32_t kCxGdscr = 0x9080u;
    static constexpr uint32_t kClkOffsets[6] = {
        0x90bcu,  // gpu_cc_ahb_clk
        0x90d4u,  // gpu_cc_cx_gmu_clk
        0x90e4u,  // gpu_cc_cxo_clk
        0x90e8u,  // gpu_cc_hub_cx_int_clk
        0x93e8u,  // gpu_cc_rscc_hub_aon_clk
        0x7000u,  // gpu_cc_gpu_smmu_vote_clk
    };
    static constexpr uint32_t kGmuRcgCmd = 0x9318u, kHubRcgCmd = 0x93f0u;

    // Mainline catalog entry 0x44060000 (three slices at most, the DEV_0FF5 platform): gmu_chipid.
    static constexpr uint32_t kGmuChipId = 0x080a0000u;

    // IOVA layout of the GMU context
    static constexpr uint32_t kIcacheVa = 0x00004000u, kIcacheSize = 0x00ffc000u;
    static constexpr uint32_t kDummyVa = 0x60000000u, kHfiVa = 0x60008000u, kLogVa = 0x6000c000u;
    static constexpr uint32_t kDebugVa = 0x60400000u, kDebugSize = 0x8000u;

    // dword offsets from the GPU base
    static constexpr uint32_t kGbifCxConfig = 0x03c00u, kGbifQsbSide0 = 0x03c03u;
    static constexpr uint32_t kItcmStart = 0x1b400u, kDtcmStart = 0x1c400u, kCoreFwVersion = 0x1d3f8u;
    static constexpr uint32_t kIcacheCfg = 0x1f400u, kDcacheCfg = 0x1f401u, kSysBusCfg = 0x1f40fu;
    static constexpr uint32_t kMrcGbifQos = 0x1f50bu;
    static constexpr uint32_t kPwrClkStatus = 0x1f7e8u, kFalIntf = 0x1f7ecu, kFalNextIntf = 0x1f7edu;
    static constexpr uint32_t kCm3SysReset = 0x1f800u, kCm3BootCfg = 0x1f801u, kFwInitResult = 0x1f81cu;
    static constexpr uint32_t kCm3Cfg = 0x1f82du;
    static constexpr uint32_t kHfiStatus = 0x1f980u, kHfiVersion = 0x1f981u, kHfiQtblInfo = 0x1f984u;
    static constexpr uint32_t kHfiQtblAddr = 0x1f985u, kHfiCtrlInit = 0x1f986u;
    static constexpr uint32_t kG2hIrqClr = 0x1f991u, kG2hIrqInfo = 0x1f992u, kG2hIrqMask = 0x1f993u;
    static constexpr uint32_t kH2gIrqSet = 0x1f994u, kPowerCounterEnable = 0x1fc10u;
    static constexpr uint32_t kRscControlReq = 0x23b07u, kCxBusyStatus = 0x23b0cu, kAoAhbFenceCtrl = 0x23b10u;
    static constexpr uint32_t kRbbmStatus = 0x00012u;             // A8XX
    static constexpr uint32_t kGxGdscr = (0x64000u + 0x4024u) / 4u;  // gxclkctl
    static constexpr uint32_t kRscStatus0Drv0 = 0x50000u / 4u + 0x4u;  // RSCC is at GPU base + 0x50000 on a8xx
    static constexpr uint32_t kCxMiscPwrClk = 0x20cu;

    // Lowest operating point of glymur.dtsi: 310 MHz at LOW_SVS_D1 with 2136719 kB/s; GMU at LOW_SVS.
    static constexpr uint32_t kGpuFreqKhz = 310000u, kGpuLevel = 56u, kGpuBwKbps = 2136719u;
    static constexpr uint32_t kGmuFreqKhz = 575000u, kGmuLevel = 64u;
    static constexpr uint32_t kAcvPerfMode = 1u << 2, kAcvPerfModeBw = 16500000u;

    struct Arc {
        uint16_t level[32] = {};
        uint32_t count = 0;   // without trailing zero padding, as a6xx_gmu_rpmh_read_arc
        void load(const YogaGpuBringup::CmdDbEntry &e) {
            count = 0;
            for (uint32_t i = 0; i < 32u && 2u * i + 1u < e.len; ++i) {
                level[i] = uint16_t(uint32_t(e.aux[2u * i]) | (uint32_t(e.aux[2u * i + 1u]) << 8));
                if (level[i]) count = i + 1u;
            }
        }
        // First index whose level is at least the target; the highest one when none is and clamp is set.
        int index(uint32_t target, bool clamp) const {
            for (uint32_t i = 0; i < count; ++i)
                if (level[i] >= target) return int(i);
            return clamp && count ? int(count - 1u) : -1;
        }
    };
    static constexpr uint32_t kGeneral8 = 0x1f9c8u, kGeneral9 = 0x1f9c9u, kGeneral10 = 0x1f9cau;
    static constexpr uint32_t kAoIntClr = 0x23b04u, kAoIntStatus = 0x23b05u, kAoIntMask = 0x23b06u;
    static constexpr uint32_t kAhbFenceRange0 = 0x23b11u, kAhbFenceStatus = 0x23b13u;

    // CX_MISC byte offsets from 0x03d9e000
    static constexpr uint32_t kCxMiscTcmRet = 0x0e4u, kCxMiscSliceFinal = 0x21cu, kCxMiscSwFuse = 0x1000u;

    template <typename RdCc, typename WrCc, typename RdGpu, typename WrGpu, typename RdSmmu, typename WrSmmu,
              typename RdGcc, typename WrGcc, typename RdCxMisc, typename RdCmdDb,
              typename IcachePagePa, typename CleanVa, typename DelayUs, typename Stage>
    static void run(unsigned mode, const SurfaceGmuArena &arena, const uint8_t *fw, uint32_t fwLen,
                    RdCc safeReadCc, WrCc safeWriteCc, RdGpu safeReadGpu, WrGpu safeWriteGpu,
                    RdSmmu safeReadSmmu, WrSmmu safeWriteSmmu, RdGcc safeReadGcc, WrGcc safeWriteGcc,
                    RdCxMisc safeReadCxMisc, RdCmdDb safeReadCmdDb,
                    IcachePagePa icachePagePa, CleanVa cleanVa, DelayUs delayUs, Stage stage,
                    SurfaceGmuReport &rep) {
        rep = {};
        if (!arena.cb1TablesVa || !arena.miscVa || !arena.debugVa || !arena.icacheVa ||
            arena.icacheBytes < kIcacheSize || !fw || fwLen < 16u) {
            rep.phase = "bad-arena";
            return;
        }
        uint8_t curStep = 1u;
        auto setStep = [&](uint8_t s) { curStep = s; rep.lastStep = s; };
        auto rd = [&](auto &fn, uint8_t region, uint32_t off) -> uint32_t {
            uint32_t v = ~0u;
            uint64_t esr = 0;
            if (!fn(off, v, esr)) rep.recordFault(curStep, region, 0u, off, esr);
            return v;
        };
        auto wr = [&](auto &fn, uint8_t region, uint32_t off, uint32_t v) {
            uint64_t esr = 0;
            if (!fn(off, v, esr)) rep.recordFault(curStep, region, 1u, off, esr);
        };
        auto readCc = [&](uint32_t off) { return rd(safeReadCc, 1u, off); };
        auto writeCc = [&](uint32_t off, uint32_t v) { wr(safeWriteCc, 1u, off, v); };
        auto readSmmu = [&](uint32_t off) { return rd(safeReadSmmu, 2u, off); };
        auto writeSmmu = [&](uint32_t off, uint32_t v) { wr(safeWriteSmmu, 2u, off, v); };
        auto readGpu = [&](uint32_t dw) { return rd(safeReadGpu, 3u, dw); };
        auto writeGpu = [&](uint32_t dw, uint32_t v) { wr(safeWriteGpu, 3u, dw, v); };

        // Step 1: the CX domain must already be up (the firmware leaves it on); turn on the GMU and SMMU clock
        // branches that are off and remember which bits were changed.
        setStep(1u);
        stage("clocks");
        rep.cxGdscr = readCc(kCxGdscr);
        if (rep.faultCount || !(rep.cxGdscr >> 31)) {
            rep.phase = rep.faultCount ? "gpucc-fault" : "cx-domain-off";
            return;
        }
        rep.gmuRcgCmd = readCc(kGmuRcgCmd);
        rep.gmuRcgCfg = readCc(kGmuRcgCmd + 4u);
        rep.hubRcgCmd = readCc(kHubRcgCmd);
        rep.hubRcgCfg = readCc(kHubRcgCmd + 4u);
        rep.pll0Mode = readCc(0x0u);
        rep.pll0L = readCc(0x4u);
        bool clkChanged[6] = {};
        for (unsigned i = 0; i < 6u; ++i) {
            const uint32_t f0 = rep.faultCount;
            const uint32_t before = readCc(kClkOffsets[i]);
            rep.clkBefore[i] = rep.clkAfter[i] = before;
            if (rep.faultCount != f0) continue;
            if (!(before & 1u)) {
                writeCc(kClkOffsets[i], before | 1u);
                clkChanged[i] = rep.faultCount == f0;
            }
            uint32_t v = before;
            for (unsigned t = 0; t < 200u; ++t) {
                v = readCc(kClkOffsets[i]);
                if (rep.faultCount != f0 || !(v >> 31)) break;
                delayUs(50u);
            }
            rep.clkAfter[i] = v;
            if (rep.faultCount == f0 && !(v >> 31)) rep.clkReadyMask |= 1u << i;
        }
        bool gemnocChanged = false;
        {
            const uint32_t f0 = rep.faultCount;
            uint32_t v = ~0u;
            uint64_t esr = 0;
            if (!safeReadGcc(0x10u, v, esr)) rep.recordFault(1u, 4u, 0u, 0x10u, esr);
            rep.gemnocBefore = rep.gemnocAfter = v;
            if (rep.faultCount == f0 && !(v & 1u)) {
                if (!safeWriteGcc(0x10u, v | 1u, esr)) rep.recordFault(1u, 4u, 1u, 0x10u, esr);
                gemnocChanged = rep.faultCount == f0;
                delayUs(200u);
                if (!safeReadGcc(0x10u, rep.gemnocAfter, esr)) rep.recordFault(1u, 4u, 0u, 0x10u, esr);
            }
        }
        auto restoreClocks = [&]() {
            setStep(6u);
            uint64_t esr = 0;
            if (gemnocChanged) (void)safeWriteGcc(0x10u, rep.gemnocBefore, esr);
            for (int i = 5; i >= 0; --i) {
                if (!clkChanged[i]) continue;
                const uint32_t cur = readCc(kClkOffsets[i]);
                if (cur != ~0u) writeCc(kClkOffsets[i], cur & ~1u);
            }
        };
        if (rep.faultCount || rep.clkReadyMask != 0x3fu) {
            rep.phase = rep.faultCount ? "clock-fault" : "clock-not-running";
            restoreClocks();
            return;
        }
        {
            uint64_t esr = 0;
            (void)safeReadCxMisc(kCxMiscTcmRet, rep.tcmRet, esr);
            (void)safeReadCxMisc(kCxMiscSliceFinal, rep.sliceMask, esr);
            (void)safeReadCxMisc(kCxMiscSwFuse, rep.swFuse, esr);
        }

        // Step 2: look at the SMMU before changing it. This sequence only handles an SMMU nobody else has set
        // up: no valid stream match entry, 4 KiB pages, context banks at 0x20000.
        setStep(2u);
        stage("smmu audit");
        rep.smmuScr0 = readSmmu(0x0000u);
        rep.smmuIdr0 = readSmmu(0x0020u);
        rep.smmuIdr1 = readSmmu(0x0024u);
        rep.smmuIdr2 = readSmmu(0x0028u);
        rep.smmuGfsr = readSmmu(0x0048u);
        const uint32_t numSmr = rep.smmuIdr0 & 0xffu;
        const uint32_t numCb = rep.smmuIdr1 & 0xffu;
        const uint32_t pageSz = (rep.smmuIdr1 >> 31) ? 0x10000u : 0x1000u;
        const uint32_t cbBase = (1u << (((rep.smmuIdr1 >> 28) & 7u) + 1u)) * pageSz;
        for (uint32_t i = 0; !rep.faultCount && i < (numSmr > 128u ? 128u : numSmr); ++i) {
            const uint32_t v = readSmmu(0x0800u + 4u * i);
            if (rep.faultCount || !(v >> 31)) continue;
            if (rep.smmuValidSmr < 4u) {
                rep.validSmrIndex[rep.smmuValidSmr] = i;
                rep.validSmr[rep.smmuValidSmr] = v;
                rep.validS2cr[rep.smmuValidSmr] = readSmmu(0x0c00u + 4u * i);
            }
            ++rep.smmuValidSmr;
        }
        if (rep.faultCount) {
            rep.phase = "smmu-audit-fault";
            restoreClocks();
            return;
        }
        if (numCb < 2u || numSmr < 6u || pageSz != 0x1000u || cbBase != 0x20000u || rep.smmuValidSmr != 0u) {
            rep.phase = "smmu-guard";
            restoreClocks();
            return;
        }

        // Step 3: page tables and context bank 1 for the GMU stream (SID 5), as YogaGpuBringup does.
        setStep(3u);
        stage("smmu program");
        auto smmuTlbi = [&](uint32_t cb) {
            const uint32_t cbb = cbBase + cb * 0x1000u;
            const uint32_t f0 = rep.faultCount;
            writeSmmu(cbb + 0x610u, cb);
            writeSmmu(cbb + 0x7f0u, 0u);
            for (unsigned t = 0; rep.faultCount == f0 && t < 200u; ++t) {
                if (!(readSmmu(cbb + 0x7f4u) & 1u)) break;
                delayUs(50u);
            }
        };
        YogaGpuBringup::LpaeTable pt;
        bool ptOk = pt.init(arena.cb1TablesVa, arena.cb1TablesPa, arena.cb1TablesBytes);
        for (uint32_t off = 0; ptOk && off < kIcacheSize; off += 4096u)
            ptOk = pt.mapPage(kIcacheVa + off, icachePagePa(off), YogaGpuBringup::kPrivRw);
        ptOk = ptOk && pt.mapContiguous(kDummyVa, arena.miscPa, 0x4000u, YogaGpuBringup::kPrivRw);
        ptOk = ptOk && pt.mapContiguous(kHfiVa, arena.miscPa + 0x8000u, 0x4000u, YogaGpuBringup::kUnprivRw);
        ptOk = ptOk && pt.mapContiguous(kLogVa, arena.miscPa + 0xc000u, 0x4000u, YogaGpuBringup::kUnprivRw);
        ptOk = ptOk && pt.mapContiguous(kDebugVa, arena.debugPa, kDebugSize, YogaGpuBringup::kPrivRw);
        rep.cb1TablesUsed = pt.used;
        if (!ptOk) {
            rep.phase = "cb1-pt-fail";
            restoreClocks();
            return;
        }
        memset(arena.miscVa, 0, 0x10000u);
        memset(arena.debugVa, 0, kDebugSize);
        memset(arena.icacheVa, 0, arena.icacheBytes < 0x400000u ? arena.icacheBytes : 0x400000u);
        cleanVa(arena.miscVa, 0x10000u);
        cleanVa(arena.debugVa, kDebugSize);
        cleanVa(arena.icacheVa, arena.icacheBytes < 0x400000u ? arena.icacheBytes : 0x400000u);
        cleanVa(arena.cb1TablesVa, pt.used);

        const uint32_t cb1 = cbBase + 0x1000u;
        const uint32_t origScr0 = rep.smmuScr0;
        writeSmmu(0x0000u, (origScr0 | (1u << 10)) & ~1u);
        writeSmmu(0x0c00u + 4u * 5u, 2u << 16);
        writeSmmu(0x0800u + 4u * 5u, 0u);
        writeSmmu(cb1 + 0x000u, 0u);
        writeSmmu(cb1 + 0x004u, (3u << 8) | 3u);
        writeSmmu(0x1800u + 4u * 1u, 1u);
        writeSmmu(0x1000u + 4u * 1u, (1u << 16) | (0xfu << 12) | (3u << 8));
        writeSmmu(cb1 + 0x010u, 2u | (7u << 15) | (1u << 4));
        writeSmmu(cb1 + 0x030u, (2u << 12) | 32u | (1u << 23));
        writeSmmu(cb1 + 0x020u, uint32_t(pt.rootPa() & 0xffffffffu));
        writeSmmu(cb1 + 0x024u, uint32_t((pt.rootPa() >> 32) | (1u << 16)));
        writeSmmu(cb1 + 0x028u, 0u);
        writeSmmu(cb1 + 0x02cu, 1u << 16);
        writeSmmu(cb1 + 0x038u, 0xf404ff44u);
        writeSmmu(cb1 + 0x03cu, 0u);
        writeSmmu(cb1 + 0x058u, 0xffffffffu);
        writeSmmu(cb1 + 0x000u, (1u << 0) | (1u << 1) | (1u << 2) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 12));
        if (!rep.faultCount) {
            smmuTlbi(1u);
            writeSmmu(0x0c00u + 4u * 5u, 1u);
            writeSmmu(0x0800u + 4u * 5u, (1u << 31) | 5u);
        }
        rep.smmuScr0After = readSmmu(0x0000u);
        rep.smr5Rb = readSmmu(0x0800u + 4u * 5u);
        rep.s2cr5Rb = readSmmu(0x0c00u + 4u * 5u);
        rep.cb1SctlrRb = readSmmu(cb1 + 0x000u);
        auto removeCb1 = [&]() {
            setStep(6u);
            writeSmmu(0x0c00u + 4u * 5u, 2u << 16);
            writeSmmu(0x0800u + 4u * 5u, 0u);
            writeSmmu(cb1 + 0x000u, 0u);
            smmuTlbi(1u);
            writeSmmu(0x0000u, origScr0);
        };
        if (rep.faultCount) {
            rep.phase = "smmu-cb1-fault";
            removeCb1();
            restoreClocks();
            return;
        }
        auto quiesce = [&]() {
            setStep(6u);
            rep.g2hInfo = readGpu(kG2hIrqInfo);
            rep.aoIntStatus = readGpu(kAoIntStatus);
            rep.fenceStatus = readGpu(kAhbFenceStatus);
            rep.pwrClkStatus = readGpu(kPwrClkStatus);
            rep.cb1Fsr = readSmmu(cb1 + 0x058u);
            rep.cb1FarLo = readSmmu(cb1 + 0x060u);
            rep.cb1FarHi = readSmmu(cb1 + 0x064u);
            rep.cb1Fsynr0 = readSmmu(cb1 + 0x068u);
            cleanVa(arena.miscVa + 0xc000u, 64u);
            auto *lg = reinterpret_cast<const volatile uint32_t *>(arena.miscVa + 0xc000u);
            for (unsigned i = 0; i < 8u; ++i) rep.gmuLog[i] = lg[i];
            writeGpu(kCm3SysReset, 1u);
            removeCb1();
            restoreClocks();
        };

        // Step 4: hold the GMU core in reset, keep its interrupts masked (nothing here takes them), load the
        // image into the two TCMs and the icache/dummy memory, and write the boot registers.
        setStep(4u);
        stage("gmu load");
        const uint32_t faultsBeforeGmu = rep.faultCount;
        writeGpu(kCm3SysReset, 1u);
        writeGpu(kAoIntClr, 0xffffffffu);
        writeGpu(kAoIntMask, 0xffffffffu);
        writeGpu(kG2hIrqClr, 0xffffffffu);
        writeGpu(kG2hIrqMask, 0xffffffffu);
        writeGpu(kFalNextIntf, 1u);
        writeGpu(kFalIntf, 1u);
        for (uint32_t off = 0; off + 16u <= fwLen && rep.faultCount == faultsBeforeGmu;) {
            const uint32_t addr = YogaGpuBringup::le32(fw + off);
            const uint32_t size = YogaGpuBringup::le32(fw + off + 4u);
            const uint8_t *data = fw + off + 16u;
            if (size > fwLen - (off + 16u)) {
                ++rep.unmatchedBlocks;
                break;
            }
            off += 16u + size;
            if (!size) continue;
            if (addr < 0x4000u && size <= 0x4000u - addr) {
                for (uint32_t k = 0; k + 4u <= size; k += 4u) {
                    writeGpu(kItcmStart + (addr + k) / 4u, YogaGpuBringup::le32(data + k));
                    ++rep.itcmWords;
                }
            } else if (addr >= 0x10004000u && addr < 0x10008000u && size <= 0x10008000u - addr) {
                for (uint32_t k = 0; k + 4u <= size; k += 4u) {
                    writeGpu(kDtcmStart + (addr - 0x10004000u + k) / 4u, YogaGpuBringup::le32(data + k));
                    ++rep.dtcmWords;
                }
            } else if (addr >= kIcacheVa && addr - kIcacheVa <= arena.icacheBytes &&
                       size <= arena.icacheBytes - (addr - kIcacheVa)) {
                memcpy(arena.icacheVa + (addr - kIcacheVa), data, size);
                cleanVa(arena.icacheVa + (addr - kIcacheVa), size);
                rep.icacheBytesLoaded += size;
            } else if (addr >= kDummyVa && addr - kDummyVa <= 0x4000u && size <= 0x4000u - (addr - kDummyVa)) {
                memcpy(arena.miscVa + (addr - kDummyVa), data, size);
                cleanVa(arena.miscVa + (addr - kDummyVa), size);
                rep.dummyBytesLoaded += size;
            } else {
                if (!rep.unmatchedBlocks) rep.firstUnmatchedAddr = addr;
                ++rep.unmatchedBlocks;
            }
        }
        rep.coreFwVer = readGpu(kCoreFwVersion);

        uint8_t *hfiVa = arena.miscVa + 0x8000u;
        auto *table = reinterpret_cast<uint32_t *>(hfiVa);
        table[0] = 0u;
        table[1] = 24u + 3u * 48u;
        table[2] = 6u;
        table[3] = 12u;
        table[4] = 3u;
        table[5] = 3u;
        for (uint32_t q = 0; q < 3u; ++q) {
            uint32_t *header = table + 6u + q * 12u;
            header[0] = 1u;
            header[1] = kHfiVa + 4096u * (q + 1u);
            header[2] = (10u << 8) | q;
            header[3] = 1024u;
            header[6] = 1u;
            header[7] = 1u;
            header[8] = 1u;
        }
        cleanVa(hfiVa, 0x4000u);

        writeGpu(kFwInitResult, 0u);
        writeGpu(kCm3BootCfg, 0x02u);
        writeGpu(kHfiQtblAddr, kHfiVa);
        writeGpu(kHfiQtblInfo, 1u);
        writeGpu(kAhbFenceRange0, (1u << 31) | (0x32u << 18) | 0x8c0u);
        writeGpu(kCm3Cfg, 0x4052u);
        writeGpu(kGeneral10, kGmuChipId);
        writeGpu(kGeneral8, (kLogVa & 0xfffff000u) | 3u);
        for (uint32_t i = 0; i < 4u; ++i) writeGpu(kGbifQsbSide0 + i, 0x00071e20u);
        writeGpu(kGbifCxConfig, 0x20023000u);
        writeGpu(kMrcGbifQos, 0x33u);
        writeGpu(kSysBusCfg, 1u);
        writeGpu(kIcacheCfg, 1u);
        writeGpu(kDcacheCfg, 1u);
        if (rep.faultCount != faultsBeforeGmu || rep.unmatchedBlocks) {
            rep.phase = rep.unmatchedBlocks ? "gmu-image-unmatched" : "gmu-mmio-fault";
            quiesce();
            return;
        }

        // Step 5: release the core and wait for its init result, then start the HFI queues. Mainline waits
        // 100 ms and 10 ms; the GMU clock rate left by the firmware is not known here, so wait longer.
        setStep(5u);
        stage("gmu start");
        const bool oldStyle = rep.coreFwVer <= 0x20010004u;
        writeGpu(kCm3SysReset, 1u);
        writeGpu(kGeneral9, 0u);
        writeGpu(kCm3SysReset, 0u);
        for (unsigned t = 0; t < 30000u && rep.faultCount == faultsBeforeGmu; ++t) {
            rep.fwInitResult = readGpu(kFwInitResult);
            rep.fwInitPolls = t + 1u;
            if (oldStyle ? rep.fwInitResult == 0xbabefaceu : (rep.fwInitResult & 0x1ffu) == 0x100u) {
                rep.gmuReady = true;
                break;
            }
            delayUs(100u);
        }
        if (!rep.gmuReady) {
            rep.phase = rep.faultCount != faultsBeforeGmu ? "gmu-start-fault" : "gmu-fw-timeout";
            quiesce();
            return;
        }
        writeGpu(kHfiCtrlInit, 1u);
        for (unsigned t = 0; t < 10000u && rep.faultCount == faultsBeforeGmu; ++t) {
            rep.hfiStatus = readGpu(kHfiStatus);
            rep.hfiPolls = t + 1u;
            if (rep.hfiStatus & 1u) {
                rep.hfiReady = true;
                break;
            }
            delayUs(100u);
        }
        rep.hfiVersion = readGpu(kHfiVersion);
        if (!rep.hfiReady || mode < 2u) {
            rep.phase = rep.hfiReady ? "hfi-ready" : "hfi-init-timeout";
            quiesce();
            return;
        }

        // From here the GMU may have sent votes through its RSC, so stopping it also asks the RSC to sleep
        // (a6xx_rpmh_stop; bit 16 of RSC_STATUS0_DRV0 for this family).
        auto stopGmu = [&]() {
            setStep(6u);
            rep.pwrAfter = readGpu(kPwrClkStatus);
            rep.gxGdscrAfter = readGpu(kGxGdscr);
            writeGpu(kCm3SysReset, 1u);
            writeGpu(kRscControlReq, 1u);
            for (unsigned t = 0; t < 10000u; ++t) {
                rep.rscStatus = readGpu(kRscStatus0Drv0);
                rep.rscPolls = t + 1u;
                if (rep.rscStatus & (1u << 16)) {
                    rep.rscSlept = true;
                    break;
                }
                delayUs(100u);
            }
            writeGpu(kRscControlReq, 0u);
            quiesce();
        };

        // Step 7: the tables the GMU needs before it can power anything, built from the command database the
        // way a6xx_gmu_rpmh_votes_init does.
        setStep(7u);
        stage("hfi tables");
        const uint32_t faultsBeforeTables = rep.faultCount;
        auto readCmdDb = [&](uint32_t off) { return rd(safeReadCmdDb, 6u, off); };
        YogaGpuBringup::CmdDbEntry eGfx, eGmxc, eMx, eCx, eGbx, eSh0, eMc0, eAcv, eCn0;
        const char *names[9] = {"gfx.lvl", "gmxc.lvl", "mx.lvl", "cx.lvl", "gbx.lvl", "SH0", "MC0", "ACV", "CN0"};
        YogaGpuBringup::CmdDbEntry *entries[9] = {&eGfx, &eGmxc, &eMx, &eCx, &eGbx, &eSh0, &eMc0, &eAcv, &eCn0};
        for (unsigned i = 0; i < 9u; ++i)
            if (YogaGpuBringup::lookupCmdDb(readCmdDb, names[i], *entries[i], rep.cmdDbMagic)) rep.cmdDbFound |= 1u << i;
        Arc gfx, sec, mx, cx, gbx;
        gfx.load(eGfx);
        sec.load(eGmxc.found ? eGmxc : eMx);
        mx.load(eMx);
        cx.load(eCx);
        if (eGbx.found) gbx.load(eGbx);
        rep.gfxCount = gfx.count;
        rep.secCount = sec.count;
        rep.mxCount = mx.count;
        rep.cxCount = cx.count;
        rep.gbxCount = gbx.count;
        for (unsigned i = 0; i < 8u; ++i) {
            rep.gfxLevels[i] = gfx.level[i];
            rep.cxLevels[i] = cx.level[i];
            rep.mxLevels[i] = mx.level[i];
        }
        auto arcVote = [](const Arc &pri, const Arc &second, uint32_t level, uint32_t &vote) {
            const int p = pri.index(level, false);
            if (p < 0) return false;
            const int q = second.index(pri.level[p], true);
            if (q < 0) return false;
            vote = (uint32_t(pri.level[p]) << 16) | (uint32_t(q) << 8) | uint32_t(p);
            return true;
        };
        bool votesOk = rep.faultCount == faultsBeforeTables && (rep.cmdDbFound & 0x1edu) == 0x1edu &&
                       gfx.count && sec.count && mx.count && cx.count;
        votesOk = votesOk && arcVote(gfx, sec, 0u, rep.gxVote[0]) && arcVote(gfx, sec, kGpuLevel, rep.gxVote[1]) &&
                  arcVote(cx, mx, 0u, rep.cxVote[0]) && arcVote(cx, mx, kGmuLevel, rep.cxVote[1]);
        if (votesOk) {
            rep.depVote[0] = 0xffffffffu;
            rep.depVote[1] = (0x3fffu << 14) | (uint32_t(mx.index(kGpuLevel, true)) << 8) | 0xffu;
            if (gbx.count) {
                const int bx = gbx.index(gfx.level[gfx.index(kGpuLevel, false)], true);
                rep.depVote[1] = (rep.depVote[1] & ~(0x3fu << 20)) | (uint32_t(bx) << 20);
            }
        }
        // Bus votes: SH0 (width 16), MC0 (width 4) and the fixed ACV, as the catalog lists them for this family.
        const YogaGpuBringup::CmdDbEntry *bcm[3] = {&eSh0, &eMc0, &eAcv};
        const uint32_t busWidth[3] = {16u, 4u, 0u};
        for (unsigned i = 0; votesOk && i < 3u; ++i) {
            rep.bcmAddr[i] = bcm[i]->addr;
            rep.bcmUnit[i] = YogaGpuBringup::le32(bcm[i]->aux);
            rep.bcmWidthVcd[i] = YogaGpuBringup::le32(bcm[i]->aux + 4u);
            if (bcm[i]->len < 8u || (i < 2u && (!rep.bcmUnit[i] || !(rep.bcmWidthVcd[i] & 0xffffu)))) votesOk = false;
        }
        rep.bcmAddr[3] = eCn0.addr;
        if (!votesOk) {
            rep.phase = rep.faultCount != faultsBeforeTables ? "cmddb-fault" : "cmddb-incomplete";
            stopGmu();
            return;
        }
        for (unsigned i = 0; i < 3u; ++i) {
            const bool commit = i == 2u || ((rep.bcmWidthVcd[i] >> 16) & 0xffu) != ((rep.bcmWidthVcd[i + 1u] >> 16) & 0xffu);
            rep.bwVote[0][i] = YogaGpuBringup::bcmCmd(commit, false, 0u, 0u);
            if (commit) rep.ddrWait |= 1u << i;
            if (i == 2u) {
                rep.bwVote[1][i] = YogaGpuBringup::bcmCmd(commit, true, 0u, kGpuBwKbps >= kAcvPerfModeBw ? kAcvPerfMode : 0u);
                continue;
            }
            uint64_t peak = uint64_t(kGpuBwKbps) * (rep.bcmWidthVcd[i] & 0xffffu) / busWidth[i];
            peak = peak * 1000u / rep.bcmUnit[i];
            const uint32_t vote = peak < 1u ? 1u : (peak > 0x3fffu ? 0x3fffu : uint32_t(peak));
            rep.bwVote[1][i] = YogaGpuBringup::bcmCmd(commit, true, vote, vote);
        }

        // HFI over the two queues set up above: commands in queue 0, answers in queue 1. Nothing takes the GMU
        // interrupt here, so the answer is polled. The GMU clock may still be the crystal, so the waits are long.
        auto loadHfi32 = [&](uint32_t off) -> uint32_t {
            cleanVa(hfiVa + off, 4u);
            return *reinterpret_cast<const volatile uint32_t *>(hfiVa + off);
        };
        auto storeHfi32 = [&](uint32_t off, uint32_t val) {
            // Drop the cached line first: the GMU updates its own index in the same line through DMA.
            cleanVa(hfiVa + off, 4u);
            *reinterpret_cast<volatile uint32_t *>(hfiVa + off) = val;
            cleanVa(hfiVa + off, 4u);
        };
        uint32_t hfiSeq = 0;
        auto hfiSend = [&](uint32_t msgId, const uint32_t *payload, uint32_t payloadDw) -> int32_t {
            constexpr uint32_t q0Hdr = 24u, q1Hdr = 24u + 48u, q0Dat = 4096u, q1Dat = 8192u, qSize = 1024u;
            uint32_t ridx = 0, widx = 0;
            for (unsigned t = 0; t < 2000u; ++t) {
                ridx = loadHfi32(q0Hdr + 40u);
                widx = loadHfi32(q0Hdr + 44u);
                if (ridx == widx) break;
                delayUs(500u);
            }
            if (ridx != widx) return -1;
            hfiSeq = (hfiSeq + 1u) & 0xfffu;
            cleanVa(hfiVa + q0Dat, 4096u);
            auto *q0 = reinterpret_cast<volatile uint32_t *>(hfiVa + q0Dat);
            uint32_t idx = widx;
            q0[idx] = (hfiSeq << 20) | ((1u + payloadDw) << 8) | (msgId & 0xffu);
            idx = (idx + 1u) % qSize;
            for (uint32_t i = 0; i < payloadDw; ++i) {
                q0[idx] = payload[i];
                idx = (idx + 1u) % qSize;
            }
            while (idx & 3u) {
                q0[idx] = 0xfafafafau;
                idx = (idx + 1u) % qSize;
            }
            cleanVa(hfiVa + q0Dat, 4096u);
            storeHfi32(q0Hdr + 44u, idx);
            writeGpu(kH2gIrqSet, 1u);
            for (unsigned round = 0; round < 8u; ++round) {
                uint32_t info = 0, rr = 0, rw = 0;
                for (unsigned t = 0; t < 2000u; ++t) {
                    info = readGpu(kG2hIrqInfo);
                    rr = loadHfi32(q1Hdr + 40u);
                    rw = loadHfi32(q1Hdr + 44u);
                    if ((info & 1u) || rr != rw) break;
                    delayUs(1000u);
                }
                if (!(info & 1u) && rr == rw) return -2;
                if (info & 1u) writeGpu(kG2hIrqClr, 1u);
                for (unsigned m = 0; m < 16u; ++m) {
                    rr = loadHfi32(q1Hdr + 40u);
                    rw = loadHfi32(q1Hdr + 44u);
                    if (rr == rw) break;
                    cleanVa(hfiVa + q1Dat, 4096u);
                    auto *q1 = reinterpret_cast<const volatile uint32_t *>(hfiVa + q1Dat);
                    const uint32_t w0 = q1[rr % qSize];
                    const uint32_t words = (w0 >> 8) & 0xffu;
                    rep.hfiRxId = w0 & 0xffu;
                    for (unsigned k = 0; k < 4u; ++k) rep.hfiRxWords[k] = q1[(rr + k) % qSize];
                    storeHfi32(q1Hdr + 40u, (rr + (words ? ((words + 3u) & ~3u) : 4u)) % qSize);
                    if (rep.hfiRxId == 100u) {   // HFI_F2H_MSG_ERROR
                        rep.hfiErrCode = rep.hfiRxWords[1];
                        rep.hfiErrPayload[0] = rep.hfiRxWords[2];
                        rep.hfiErrPayload[1] = rep.hfiRxWords[3];
                        return -3;
                    }
                    // The answer names the command it belongs to in its second word (a6xx_hfi_wait_for_ack).
                    if (((rep.hfiRxWords[1] >> 20) & 0xfffu) == hfiSeq) return rep.hfiRxWords[2] == 0u ? 0 : -4;
                }
            }
            return -5;
        };
        auto step = [&](unsigned bit, const char *failure, uint32_t msgId, const uint32_t *payload, uint32_t dw) {
            if ((rep.hfiLastErr = hfiSend(msgId, payload, dw)) != 0 || rep.faultCount != faultsBeforeTables) {
                rep.phase = failure;
                return false;
            }
            rep.hfiStepMask |= 1u << bit;
            return true;
        };
        // HFI_H2F_MSG_TABLE, type HFI_TABLE_GPU_PERF: {count, stride 3: vote, dependency vote, kHz} for the GPU,
        // then {count, stride 2: vote, kHz} for the GMU.
        const uint32_t perf[16] = {0u, 1u, 2u, 3u, rep.gxVote[0], rep.depVote[0], 0u, rep.gxVote[1], rep.depVote[1],
                                   kGpuFreqKhz, 2u, 2u, rep.cxVote[0], 0u, rep.cxVote[1], kGmuFreqKhz};
        // a6xx_hfi_msg_bw_table without its header: 5 counts and masks, 6 + 2*6 CNOC words, 8 + 16*8 DDR words.
        // Boot 11 sent 158 words and the GMU answered error 3 (invalid parameter).
        uint32_t bw[159] = {};
        bw[0] = 2u;              // bw_level_num
        bw[1] = 1u;              // cnoc_cmds_num
        bw[2] = 3u;              // ddr_cmds_num
        bw[3] = 1u;              // cnoc_wait_bitmask
        bw[4] = rep.ddrWait;
        bw[5] = eCn0.addr;
        bw[11] = YogaGpuBringup::bcmCmd(true, false, 0u, 0u);
        bw[17] = YogaGpuBringup::bcmCmd(true, true, 0u, 1u);
        for (unsigned i = 0; i < 3u; ++i) {
            bw[23u + i] = rep.bcmAddr[i];
            bw[31u + i] = rep.bwVote[0][i];
            bw[39u + i] = rep.bwVote[1][i];
        }
        const uint32_t zero[2] = {0u, 0u};
        const uint32_t vote[3] = {1u, 1u, 1u};   // ack_type blocking, perf index 1, bus index 1
        const bool started = step(0u, "hfi-perf-fail", 15u, perf, 16u) && step(1u, "hfi-bw-fail", 3u, bw, 159u) &&
                             step(2u, "hfi-cfw-fail", 14u, zero, 1u) && step(3u, "hfi-start-fail", 10u, nullptr, 0u) &&
                             step(4u, "hfi-vote-fail", 30u, vote, 3u);
        if (!started) {
            stopGmu();
            return;
        }

        // Step 8: ask the GMU to turn the GX domain on and keep it on (GMU_OOB_GPU_SET: request bit 30, answer 31).
        setStep(8u);
        stage("gx on");
        writeGpu(kH2gIrqSet, 1u << 30);
        for (unsigned t = 0; t < 30000u && rep.faultCount == faultsBeforeTables; ++t) {
            rep.oobG2h = readGpu(kG2hIrqInfo);
            rep.oobPolls = t + 1u;
            if (rep.oobG2h >> 31) break;
            delayUs(100u);
        }
        if (!(rep.oobG2h >> 31)) {
            rep.phase = "oob-timeout";
            writeGpu(kH2gIrqSet, 1u << 31);
            stopGmu();
            return;
        }
        writeGpu(kG2hIrqClr, 1u << 31);
        rep.gxPwrStatus = readGpu(kPwrClkStatus);
        rep.gxGdscr = readGpu(kGxGdscr);
        {
            uint64_t esr = 0;
            (void)safeReadCxMisc(kCxMiscPwrClk, rep.cxMiscPwr, esr);
        }
        rep.gxOn = (rep.gxPwrStatus & 3u) == 0u;
        if (rep.gxOn) rep.rbbmStatus = readGpu(kRbbmStatus);

        // Step 9: release the request and let the GMU take everything down itself (a6xx_gmu_shutdown).
        setStep(9u);
        stage("slumber");
        writeGpu(kH2gIrqSet, 1u << 31);
        delayUs(5000u);
        writeGpu(kPowerCounterEnable, 0u);
        rep.slumberErr = hfiSend(33u, zero, 2u);   // HFI_H2F_MSG_PREPARE_SLUMBER
        writeGpu(kAoAhbFenceCtrl, 0u);
        writeGpu(kFalNextIntf, 1u);
        for (unsigned t = 0; rep.slumberErr == 0 && t < 10000u; ++t) {
            rep.busyStatus = readGpu(kCxBusyStatus);
            rep.busyPolls = t + 1u;
            if (!(rep.busyStatus & (1u << 30))) {
                rep.slumbered = true;
                break;
            }
            delayUs(100u);
        }
        rep.phase = !rep.gxOn ? "gx-still-off" : (rep.slumbered ? "gx-on-then-slumber" : "gx-on-slumber-failed");
        stopGmu();
    }
};
