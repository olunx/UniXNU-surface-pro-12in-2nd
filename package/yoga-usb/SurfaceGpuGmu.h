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
// is restored before it returns. Mode 5 is mode 4 for a core that rest() has switched off for a sleep of the system: the I/O memory
// unit still has the driver's entries (streams 0 and 1) and the GMU's own, which are left or written again; anything else there stops it.
//
// Register offsets: a6xx_gmu.xml and a6xx.xml (dwords from the GPU base 0x03d00000), gpucc-glymur.c,
// gcc-glymur.c (gcc_gpu_gemnoc_gfx_clk).
#include "YogaGpuBringup.h"
#include "SurfaceGpuX2Tables.h"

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
    uint32_t cacheSlice1 = 0;         // the GPU's slice of the chip's system cache, plus one, when it is in use (SurfaceLlcc.cpp); 0: none
    // mode 3
    uint8_t *gpuTablesVa = nullptr;   // page tables of the GPU context, contiguous
    uint64_t gpuTablesPa = 0;
    uint32_t gpuTablesBytes = 0;
    uint8_t *gpuMemVa = nullptr;      // 256 KiB contiguous: SQE 128K, AQE 32K, ring 32K, memptrs 4K, pwrup 4K
    uint64_t gpuMemPa = 0;
    uint32_t gpuMemBytes = 0;
    // The operating points the GMU is given, slowest first, from the GPU table of glymur.dtsi: 310 MHz at LOW_SVS_D1 (56) with
    // 2136719 kB/s unless the caller sets others. acd is the point's word for the adaptive clock distribution, which stretches the
    // clock when the supply dips; only 310 and 410 MHz are marked to run without it. The GMU starts at point number `start` (1 is the first).
    struct Point { uint32_t khz, level, kbps, acd; };
    static constexpr uint32_t kMaxPoints = 7u;
    Point point[kMaxPoints] = {{310000u, 56u, 2136719u, 0u}};
    uint32_t points = 1u, start = 1u;
};

struct SurfaceGmuReport {
    struct Fault {
        uint8_t step = 0;     // 1 clocks, 2 smmu audit, 3 smmu program, 4 gmu load, 5 gmu start, 6 quiesce, 7 hfi, 8 gx, 9 slumber,
                              // 10 gpu smmu, 11 hw init, 12 cp init, 13 secure exit, 14 cp fence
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
    uint32_t gxVote[8] = {}, depVote[8] = {}, cxVote[2] = {};
    uint32_t bcmAddr[4] = {}, bcmUnit[3] = {}, bcmWidthVcd[3] = {}, bwVote[8][3] = {}, ddrWait = 0;
    uint32_t bwLevels = 0, bwIndex[8] = {};   // bus rows besides "off"; the row of each operating point (several points can share one)
    uint32_t hfiStepMask = 0, hfiRxId = 0, hfiRxWords[4] = {}, hfiErrCode = 0, hfiErrPayload[2] = {};
    int32_t hfiLastErr = 0;
    uint32_t hfiSequence = 0;     // of the last message to the GMU; later ones go on from here
    uint32_t oobG2h = 0, oobPolls = 0, gxPwrStatus = 0xffffffffu, gxGdscr = 0, rbbmStatus = 0, cxMiscPwr = 0;
    int32_t slumberErr = 0;
    uint32_t busyStatus = 0, busyPolls = 0, rscStatus = 0, rscPolls = 0, pwrAfter = 0, gxGdscrAfter = 0;
    bool gxOn = false, slumbered = false, rscSlept = false;
    uint32_t rscWakeBefore = 0, rscWakeAck = 0, rscWakeBusy = 0;   // mode 5: the GMU's power controller woken before the start
    bool rscWoken = false;

    // mode 3
    const char *gpuPhase = "not-run";
    uint32_t cb0TablesUsed = 0, smr0Rb = 0, smr1Rb = 0, s2cr0Rb = 0, cb0SctlrRb = 0;
    uint32_t cacheCntl0 = 0, cacheCntl1 = 0;      // the bus interface's two words naming the system cache's slice, read back
    uint32_t rbbmBefore = 0, int0Before = 0, sqeBaseRb = 0, sqeCntlRb = 0, protectCntlRb = 0, protect0Rb = 0;
    uint32_t cpInitWptr = 0, cpInitRptr = 0, cpInitPolls = 0, rbbmAfterInit = 0, int0AfterInit = 0;
    uint32_t cpGlobalAfterInit = 0, brHwFault = 0, brIntStatus = 0, brSqeStatus = 0, brPipeStatus = 0;
    uint32_t secvidRb = 0xffffffffu, gmemProtectRb = 0, int0AfterSecure = 0;
    uint32_t fenceWptr = 0, fenceRptr = 0, fenceGot = 0, fencePolls = 0, shadowRptr = 0;
    uint32_t rbbmEnd = 0, int0End = 0, cpGlobalEnd = 0, gfsrEnd = 0;
    uint32_t cb0Fsr = 0, cb0FarLo = 0, cb0FarHi = 0, cb0Fsynr0 = 0;
    uint32_t gbifAck[2] = {}, gbifPolls[2] = {};
    uint32_t gxBranch[4] = {};
    bool cpInitOk = false, fenceOk = false;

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
    static constexpr uint32_t kGbifScacheCntl0 = 0x03c01u, kGbifScacheCntl1 = 0x03c02u;    // Linux a6xx.xml GBIF_SCACHE_CNTL0/1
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
    static constexpr uint32_t kRscControlReq = 0x23b07u, kRscControlAck = 0x23b08u, kCxBusyStatus = 0x23b0cu, kAoAhbFenceCtrl = 0x23b10u;
    static constexpr uint32_t kRbbmStatus = 0x00012u;             // A8XX
    static constexpr uint32_t kGxGdscr = (0x64000u + 0x4024u) / 4u;  // gxclkctl
    static constexpr uint32_t kRscStatus0Drv0 = 0x50000u / 4u + 0x4u;  // RSCC is at GPU base + 0x50000 on a8xx
    static constexpr uint32_t kRscSeqBusyDrv0 = 0x50000u / 4u + 0x101u;  // RSCC_SEQ_BUSY_DRV0
    static constexpr uint32_t kCxMiscPwrClk = 0x20cu;

    // Mode 3: the GPU's own address space (SMMU context 0, stream ids 0 and 1 as glymur.dtsi) and the dword
    // register offsets of a8xx_gpu.c hw_init, resolved through a6xx.xml.
    static constexpr uint32_t kGpuSqeVa = 0x00100000u, kGpuAqeVa = 0x00180000u, kGpuRingVa = 0x00200000u;
    static constexpr uint32_t kGpuMemptrsVa = 0x00300000u, kGpuPwrupVa = 0x00301000u;
    static constexpr uint32_t kSqeOff = 0x00000u, kAqeOff = 0x20000u, kRingOff = 0x28000u;
    static constexpr uint32_t kMemptrsOff = 0x30000u, kPwrupOff = 0x31000u, kGpuMemBytes = 0x32000u;
    static constexpr uint32_t kRingDwords = 8192u;
    static constexpr uint64_t kUcheTrapBase = 0x1fffffffff000ULL;   // adreno_gpu->uche_trap_base
    static constexpr uint32_t kApertureHost = 0x0081cu;
    static constexpr uint32_t kGbifHalt = 0x03c45u, kGbifHaltAck = 0x03c46u, kRbbmGbifHalt = 0x0000au;
    static constexpr uint32_t kSecvidTsbBase = 0x0f800u, kSecvidTsbSize = 0x0f802u, kSecvidTsbCntl = 0x0f803u;
    static constexpr uint32_t kSecvidTrustCntl = 0x0f400u;
    static constexpr uint32_t kPerfctrGpuBusyMasked = 0x0019eu, kPerfctrCntl = 0x00460u, kSlicePerfctrCntl = 0x00500u;
    static constexpr uint32_t kCcheGmemRangeMin = 0x00f08u, kHlsqGmemRangeMin = 0x0ae10u;
    static constexpr uint32_t kUcheTrap = 0x00e08u, kUcheWriteThru = 0x00e06u, kCcheTrap = 0x00f06u;
    static constexpr uint32_t kCcheWriteThru = 0x00f04u, kUcheClientPf = 0x00e11u;
    static constexpr uint32_t kCpPerfctrCpSel0 = 0x008d0u;
    static constexpr uint32_t kGrasNcMode = 0x08700u, kRbCcuNcMode = 0x08e08u, kRbCmpNcMode = 0x08f00u;
    static constexpr uint32_t kSpNcMode = 0x0ae02u, kTpl1NcMode = 0x0b604u, kTpl1Bicubic = 0x0b606u;
    static constexpr uint32_t kHangIntCntl = 0x0002fu, kSliceHangIntCntl = 0x0058fu;
    static constexpr uint32_t kPowerCounterSelect0 = 0x1fc40u, kPowerCounterSelect1 = 0x1fc41u, kAoCxBusyMask = 0x23b0eu;
    static constexpr uint32_t kCpProtectCntlPipe = 0x0084eu, kCpProtectGlobal = 0x00850u, kCpProtectPipe = 0x008a0u;
    static constexpr uint32_t kRbGmemSaveRestore = 0x08e50u, kRbGmemProtect = 0x08e09u;
    static constexpr uint32_t kCpAprivCntlPipe = 0x0084du, kCpIntMaskPipe = 0x008b8u, kCpHwFaultMaskPipe = 0x008b4u;
    static constexpr uint32_t kCpIntMaskGlobal = 0x008b6u, kCpIntStatusGlobal = 0x008b5u;
    static constexpr uint32_t kCpHwFaultStatusPipe = 0x008b3u, kCpIntStatusPipe = 0x008b7u;
    static constexpr uint32_t kCpPipeStatusPipe = 0x008b9u, kCpSqeStatusPipe = 0x008bbu;
    static constexpr uint32_t kRbbmInt0Mask = 0x00062u, kRbbmInt0Status = 0x0006au, kRbbmIntClear = 0x00061u;
    static constexpr uint32_t kCpSqeInstrBase = 0x00816u, kCpAqeInstrBase0 = 0x00818u, kCpSqeCntl = 0x00815u;
    static constexpr uint32_t kCpRbBase = 0x00800u, kCpRbCntl = 0x00802u, kCpRbRptrAddr = 0x00804u;
    static constexpr uint32_t kCpRbRptr = 0x00806u, kCpRbWptr = 0x00807u, kCpRbRptrAddrBv = 0x00808u;
    static constexpr uint32_t kPipeNone = 0u, kPipeBr = 1u, kPipeBv = 2u, kPipeLpac = 3u, kPipeLast = 7u;

    // The GPU's operating points are the arena's; the GMU runs at LOW_SVS.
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

    // The register writes of mainline a8xx_gpu.c hw_init for the X2 family, in its order, up to and including
    // the CP interrupt masks: everything before the microcode and ring addresses. Returns the value
    // RB_GC_GMEM_PROTECT must be given again once the core has left secure mode. Device result: boot 13.
    // a8xx_llc_activate (Linux a8xx_gpu.c, after the GMU's resume and before hw_init): the bus interface is told the system cache's
    // slice for each of its five kinds of traffic (GBIF_SCACHE_CNTL1, six bits each) and for three more with bit 8 (GBIF_SCACHE_CNTL0).
    // Only when the cache controller has the slice in use (slice1: its number plus one). The two words are read back for the log.
    template <typename Wr, typename Rd>
    static void cacheSliceRegs(Wr &&writeGpu, Rd &&readGpu, uint32_t slice1, uint32_t &cntl0, uint32_t &cntl1) {
        const uint32_t scid = (slice1 - 1u) & 0x3fu;
        writeGpu(kGbifScacheCntl1, scid << 24 | scid << 18 | scid << 12 | scid << 6 | scid);
        writeGpu(kGbifScacheCntl0, scid << 22 | scid << 16 | scid << 10 | 1u << 8);
        cntl0 = readGpu(kGbifScacheCntl0);
        cntl1 = readGpu(kGbifScacheCntl1);
    }

    template <typename Wr, typename Rd>
    static uint32_t hwInitRegs(Wr &&writeGpu, Rd &&readGpu) {
        auto wr64 = [&](uint32_t dw, uint64_t v) {
            writeGpu(dw, uint32_t(v & 0xffffffffu));
            writeGpu(dw + 1u, uint32_t(v >> 32));
        };
        auto aperture = [&](uint32_t pipe) { writeGpu(kApertureHost, pipe << 12); };
        aperture(kPipeNone);
        writeGpu(kGbifHalt, 0u);
        (void)readGpu(kGbifHalt);
        writeGpu(kRbbmGbifHalt, 0u);
        (void)readGpu(kRbbmGbifHalt);
        writeGpu(kSecvidTsbCntl, 0u);
        wr64(kSecvidTsbBase, 0u);
        writeGpu(kSecvidTsbSize, 0u);
        writeGpu(kPerfctrGpuBusyMasked, 0xffffffffu);
        wr64(kCcheGmemRangeMin, 0x04000000u);
        wr64(kHlsqGmemRangeMin, 0x04000000u);
        wr64(kUcheTrap, kUcheTrapBase);
        wr64(kUcheWriteThru, kUcheTrapBase);
        wr64(kCcheTrap, kUcheTrapBase);
        wr64(kCcheWriteThru, kUcheTrapBase);
        writeGpu(kPerfctrCntl, 1u);
        writeGpu(kSlicePerfctrCntl, 1u);
        writeGpu(kPowerCounterSelect1, 4u);
        writeGpu(kCpPerfctrCpSel0, 1u);
        // a8xx_set_ubwc_config with highest bank bit 16, UBWC 5, both swizzle levels on. These are the
        // values of the Adreno 830 port; they are not read from this board and only matter for UBWC surfaces.
        aperture(kPipeBv);
        writeGpu(kGrasNcMode, 3u << 5);
        aperture(kPipeBr);
        writeGpu(kGrasNcMode, 3u << 5);
        writeGpu(kRbCcuNcMode, 3u << 1);
        writeGpu(kRbCmpNcMode, 0x00020006u);
        aperture(kPipeNone);
        writeGpu(kSpNcMode, (2u << 4) | (3u << 1));
        writeGpu(kTpl1NcMode, 3u << 1);
        static constexpr uint32_t kBicubic[20] = {
            0x00000000u, 0x3fe05ff4u, 0x3fa0ebeeu, 0x3f5193edu, 0x3f0243f0u, 0x00000000u, 0x3fd093e8u,
            0x3f4133dcu, 0x3ea1dfdbu, 0x3e0283e0u, 0x0000ac2bu, 0x0000f01du, 0x00114412u, 0x0021980au,
            0x0051ec05u, 0x0000380eu, 0x3ff09001u, 0x3fc10bfau, 0x3f9193f7u, 0x3f7227f7u};
        for (unsigned i = 0; i < 20u; ++i) writeGpu(kTpl1Bicubic + i, kBicubic[i]);
        writeGpu(kUcheClientPf, (1u << 7) | 1u);
        uint32_t gmemProtect = 0;
        for (uint32_t pipe = kPipeNone; pipe <= kPipeLast; ++pipe) {
            if (pipe == kPipeLpac) continue;
            aperture(pipe);
            for (const auto &r : kSurfaceGpuX2Nonctxt) {
                if (!(r.pipes & (1u << pipe))) continue;
                if (r.reg == kRbGmemProtect) gmemProtect = r.value;
                writeGpu(r.reg, r.value);
            }
        }
        aperture(kPipeNone);
        writeGpu(kHangIntCntl, (1u << 30) | 0x00cfffffu);
        writeGpu(kSliceHangIntCntl, 1u << 30);
        writeGpu(kAoCxBusyMask, 0xff000000u);
        writeGpu(kPowerCounterSelect0, (readGpu(kPowerCounterSelect0) & ~0xffu) | (1u << 5));
        writeGpu(kPowerCounterEnable, 1u);
        // a8xx_set_cp_protect
        constexpr uint32_t protectCntl = 0xffff0000u | (1u << 3) | (1u << 1) | (1u << 0);
        aperture(kPipeBr);
        writeGpu(kCpProtectCntlPipe, protectCntl);
        aperture(kPipeBv);
        writeGpu(kCpProtectCntlPipe, protectCntl);
        aperture(kPipeNone);
        constexpr unsigned protectCount = sizeof(kSurfaceGpuX2Protect) / sizeof(kSurfaceGpuX2Protect[0]);
        for (unsigned i = 0; i < protectCount; ++i) writeGpu(kCpProtectGlobal + i, kSurfaceGpuX2Protect[i]);
        aperture(kPipeBr);
        writeGpu(kCpProtectPipe + 15u, kSurfaceGpuX2Protect[protectCount - 1u]);
        aperture(kPipeBv);
        writeGpu(kCpProtectPipe + 15u, kSurfaceGpuX2Protect[protectCount - 1u]);
        aperture(kPipeNone);
        aperture(kPipeBr);
        writeGpu(kRbGmemSaveRestore, 1u);
        for (uint32_t pipe = kPipeBr; pipe <= kPipeLast; ++pipe) {
            if (pipe == kPipeLpac) continue;
            aperture(pipe);
            writeGpu(kCpAprivCntlPipe, pipe == kPipeBr ? 0x6fu : 0x0fu);
            writeGpu(kCpIntMaskPipe, 0x07e83f7fu);
            writeGpu(kCpHwFaultMaskPipe, 0x0000077fu);
        }
        aperture(kPipeNone);
        writeGpu(kCpIntMaskGlobal, 0x007f007fu);
        return gmemProtect;
    }

    // One message to the GMU and its answer: commands in queue 0, answers in queue 1 of the HFI page. 0, or the step that failed.
    template <typename Rd, typename Wr, typename Clean, typename DelayUs>
    static int32_t hfiMessage(uint8_t *hfiVa, uint32_t msgId, const uint32_t *payload, uint32_t payloadDw, Rd &&readGpu,
                              Wr &&writeGpu, Clean &&cleanVa, DelayUs &&delayUs, SurfaceGmuReport &rep) {
        uint32_t &hfiSeq = rep.hfiSequence;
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
    }

    // a8xx_set_hwcg(gpu, true) for the x285 family (gmu_cgc_mode is 0 in its catalog entries). False when the
    // P2S transfer did not report done within 10 ms; the global clock control is then left at 1 as Linux leaves it.
    static constexpr uint32_t kRbbmCgc0Pc = 0x0010bu, kRbbmClockCntlGlobal = 0x0009au, kRbbmCgcLoadCmd = 0x0009bu;
    static constexpr uint32_t kRbbmCgcP2sTrig = 0x0009cu, kRbbmCgcP2sStatus = 0x0009fu;
    static constexpr uint32_t kAoCgcMode = 0x23b09u, kAoCgcDelay = 0x23b0au, kAoCgcHyst = 0x23b0bu;
    template <typename Wr, typename Rd, typename DelayUs>
    static bool enableHwcg(Wr &&writeGpu, Rd &&readGpu, DelayUs &&delayUs, uint32_t &statusOut) {
        writeGpu(kRbbmCgc0Pc, 0x00000702u);
        writeGpu(kAoCgcMode, 0u);
        writeGpu(kAoCgcDelay, 0x00110111u);
        writeGpu(kAoCgcHyst, 0x00055555u);
        writeGpu(kRbbmClockCntlGlobal, 1u);
        writeGpu(kRbbmCgcLoadCmd, 1u);
        writeGpu(kRbbmCgcP2sTrig, 1u);
        for (unsigned t = 0; t < 100u; ++t) {
            statusOut = readGpu(kRbbmCgcP2sStatus);
            if (statusOut & 1u) {
                writeGpu(kRbbmClockCntlGlobal, 0u);
                return true;
            }
            delayUs(100u);
        }
        return false;
    }

    // a8xx_patch_pwrup_reglist: the current values of the IFPC and power-up registers and, per pipe, of the
    // dynamic ones. dynamic gets {pipe << 12, register, value} triplets; returns their count.
    static constexpr unsigned kIfpcCount = sizeof(kSurfaceGpuX2Ifpc) / sizeof(kSurfaceGpuX2Ifpc[0]);
    static constexpr unsigned kPwrupCount = sizeof(kSurfaceGpuX2Pwrup) / sizeof(kSurfaceGpuX2Pwrup[0]);
    // Every row can name up to the seven pipes BR..DDE_BV (the CP mask rows name six of them).
    static constexpr unsigned kDynMax = 7u * sizeof(kSurfaceGpuX2Dyn) / sizeof(kSurfaceGpuX2Dyn[0]);
    template <typename Wr, typename Rd>
    static unsigned readPwrupValues(Wr &&writeGpu, Rd &&readGpu, uint32_t *ifpc, uint32_t *pwrup, uint32_t *dynamic) {
        writeGpu(kApertureHost, 0u);
        for (unsigned i = 0; i < kIfpcCount; ++i) ifpc[i] = readGpu(kSurfaceGpuX2Ifpc[i]);
        for (unsigned i = 0; i < kPwrupCount; ++i) pwrup[i] = readGpu(kSurfaceGpuX2Pwrup[i]);
        unsigned count = 0;
        for (uint32_t pipe = kPipeBr; pipe <= kPipeLast; ++pipe) {
            bool selected = false;
            for (const auto &r : kSurfaceGpuX2Dyn) {
                if (!(r.pipes & (1u << pipe)) || count >= kDynMax) continue;
                if (!selected) {
                    writeGpu(kApertureHost, pipe << 12);
                    selected = true;
                }
                dynamic[3u * count] = pipe << 12;
                dynamic[3u * count + 1u] = r.reg;
                dynamic[3u * count + 2u] = readGpu(r.reg);
                ++count;
            }
        }
        writeGpu(kApertureHost, 0u);
        return count;
    }

    // The core that mode 4 left running, off for a sleep of the system: steps 9 and 6 of the bounded start below, in their order (boots
    // 12 and 13 ran them on the machine), without taking anything back that the driver needs again: the I/O memory unit's
    // entries and the clock branches stay. The caller has seen the ring empty and masked the core's interrupts. Mode 5 of run()
    // brings the core up again. Nothing here sleeps: it is called on the last core with interrupts masked.
    struct Rest { uint32_t gbifAck[2], busy, rsc, power, domain; int32_t slumber; bool quiet, slept; };
    template <typename Rd, typename Wr, typename Clean, typename DelayUs>
    static Rest rest(uint8_t *hfiVa, Rd &&readGpu, Wr &&writeGpu, Clean &&cleanVa, DelayUs &&delayUs, SurfaceGmuReport &rep) {
        Rest r = {};
        writeGpu(kH2gIrqSet, 1u << 31);                     // GPU_SET released
        delayUs(5000u);
        for (unsigned k = 0; k < 2u; ++k) {
            writeGpu(kGbifHalt, 1u << k);
            for (unsigned t = 0; t < 1000u; ++t) {
                r.gbifAck[k] = readGpu(kGbifHaltAck);
                if (r.gbifAck[k] & (1u << k)) break;
                delayUs(100u);
            }
        }
        writeGpu(kGbifHalt, 0u);
        writeGpu(kPowerCounterEnable, 0u);
        const uint32_t zero[2] = {0u, 0u};
        r.slumber = hfiMessage(hfiVa, 33u, zero, 2u, readGpu, writeGpu, cleanVa, delayUs, rep);
        writeGpu(kAoAhbFenceCtrl, 0u);
        writeGpu(kFalNextIntf, 1u);
        for (unsigned t = 0; !r.slumber && t < 1000u && !r.quiet; ++t) {
            r.busy = readGpu(kCxBusyStatus);
            r.quiet = !(r.busy & (1u << 30));
            if (!r.quiet) delayUs(100u);
        }
        r.power = readGpu(kPwrClkStatus);
        r.domain = readGpu(kGxGdscr);
        writeGpu(kCm3SysReset, 1u);
        writeGpu(kRscControlReq, 1u);
        for (unsigned t = 0; t < 1000u && !r.slept; ++t) {
            r.rsc = readGpu(kRscStatus0Drv0);
            r.slept = r.rsc >> 16 & 1u;
            if (!r.slept) delayUs(100u);
        }
        writeGpu(kRscControlReq, 0u);
        return r;
    }

    template <typename RdCc, typename WrCc, typename RdGpu, typename WrGpu, typename RdSmmu, typename WrSmmu,
              typename RdGcc, typename WrGcc, typename RdCxMisc, typename RdCmdDb,
              typename IcachePagePa, typename CleanVa, typename DelayUs, typename Stage>
    static void run(unsigned mode, const SurfaceGmuArena &arena, const uint8_t *fw, uint32_t fwLen,
                    const uint8_t *sqe, uint32_t sqeLen, const uint8_t *aqe, uint32_t aqeLen,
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
        if (mode == 3u && (!arena.gpuTablesVa || arena.gpuTablesBytes < 0x8000u || !arena.gpuMemVa ||
                           arena.gpuMemBytes < kGpuMemBytes || !sqe || sqeLen <= 4u || sqeLen - 4u > 0x20000u ||
                           !aqe || aqeLen <= 4u || aqeLen - 4u > 0x8000u)) {
            rep.phase = "bad-gpu-arena";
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
        uint32_t strange = rep.smmuValidSmr;
        if (mode == 5u) {
            strange = rep.smmuValidSmr > 3u ? 1u : 0u;
            for (uint32_t i = 0; i < rep.smmuValidSmr && i < 3u; ++i)
                if (rep.validSmrIndex[i] > 1u && rep.validSmrIndex[i] != 5u) strange = 1u;
        }
        if (numCb < 2u || numSmr < 6u || pageSz != 0x1000u || cbBase != 0x20000u || strange) {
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
        bool cb0Active = false;
        auto removeCb1 = [&]() {
            setStep(6u);
            if (cb0Active) {
                writeSmmu(0x0c00u + 0u, 2u << 16);
                writeSmmu(0x0800u + 0u, 0u);
                writeSmmu(0x0c00u + 4u, 2u << 16);
                writeSmmu(0x0800u + 4u, 0u);
                writeSmmu(cbBase + 0x000u, 0u);
                smmuTlbi(0u);
                cb0Active = false;
            }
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
        if (mode == 5u) {
            // rest() has put the GMU's own way to the power controller (its RSC) to sleep, and through a sleeping one the firmware cannot
            // vote: on the machine (build 1621796, the first sleep with kern.surface_sleep_save=2) every start after it ended in
            // "hfi-vote-fail", the core stayed off and the screen grey. Linux wakes it before every start of the GMU (a6xx_rpmh_start);
            // the same handshake for this family is in KGSL (gen8_rscc_wakeup_sequence) and in yzddmr6/onepluspad-2pro-macos (A830Gmu.cpp
            // wakeRscc, commit 4c19514f, BSD-2-Clause-Patent; A8XX_GMUAO_RSCC_CONTROL_ACK and A8XX_RSCC_SEQ_BUSY_DRV0 from its A830Regs.h):
            // request bit 1, its acknowledgement, the sequencer idle, the request taken back. 100 ms for each at the most.
            rep.rscWakeBefore = readGpu(kRscStatus0Drv0);
            writeGpu(kRscControlReq, 2u);
            for (unsigned t = 0; t < 1000u && !(rep.rscWakeAck & 2u) && rep.faultCount == faultsBeforeGmu; ++t) {
                rep.rscWakeAck = readGpu(kRscControlAck);
                if (!(rep.rscWakeAck & 2u)) delayUs(100u);
            }
            rep.rscWakeBusy = ~0u;
            for (unsigned t = 0; t < 1000u && rep.rscWakeBusy && rep.faultCount == faultsBeforeGmu; ++t) {
                rep.rscWakeBusy = readGpu(kRscSeqBusyDrv0);
                if (rep.rscWakeBusy) delayUs(100u);
            }
            writeGpu(kRscControlReq, 0u);
            rep.rscWoken = (rep.rscWakeAck & 2u) && !rep.rscWakeBusy;
        }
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
        const uint32_t points = arena.points;
        votesOk = votesOk && points && points <= SurfaceGmuArena::kMaxPoints && arena.start && arena.start <= points &&
                  arcVote(gfx, sec, 0u, rep.gxVote[0]) && arcVote(cx, mx, 0u, rep.cxVote[0]) && arcVote(cx, mx, kGmuLevel, rep.cxVote[1]);
        for (uint32_t n = 1; votesOk && n <= points; ++n) votesOk = arcVote(gfx, sec, arena.point[n - 1u].level, rep.gxVote[n]);
        if (votesOk) rep.depVote[0] = 0xffffffffu;
        for (uint32_t n = 1; votesOk && n <= points; ++n) {
            const uint32_t level = arena.point[n - 1u].level;
            rep.depVote[n] = (0x3fffu << 14) | (uint32_t(mx.index(level, true)) << 8) | 0xffu;
            if (gbx.count) {
                const int bx = gbx.index(gfx.level[gfx.index(level, false)], true);
                rep.depVote[n] = (rep.depVote[n] & ~(0x3fu << 20)) | (uint32_t(bx) << 20);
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
        // One bus row for each different bandwidth, as Linux's a6xx_gmu_build_bw_table; a point names its row.
        uint32_t rowKbps[SurfaceGmuArena::kMaxPoints + 1u] = {};
        rep.bwLevels = 0;
        for (uint32_t n = 1; n <= points; ++n) {
            uint32_t row = 1;
            while (row <= rep.bwLevels && rowKbps[row] != arena.point[n - 1u].kbps) ++row;
            if (row > rep.bwLevels) rowKbps[rep.bwLevels = row] = arena.point[n - 1u].kbps;
            rep.bwIndex[n] = row;
        }
        for (unsigned i = 0; i < 3u; ++i) {
            const bool commit = i == 2u || ((rep.bcmWidthVcd[i] >> 16) & 0xffu) != ((rep.bcmWidthVcd[i + 1u] >> 16) & 0xffu);
            rep.bwVote[0][i] = YogaGpuBringup::bcmCmd(commit, false, 0u, 0u);
            if (commit) rep.ddrWait |= 1u << i;
            for (uint32_t n = 1; n <= rep.bwLevels; ++n) {
                const uint32_t kbps = rowKbps[n];
                if (i == 2u) {
                    rep.bwVote[n][i] = YogaGpuBringup::bcmCmd(commit, true, 0u, kbps >= kAcvPerfModeBw ? kAcvPerfMode : 0u);
                    continue;
                }
                uint64_t peak = uint64_t(kbps) * (rep.bcmWidthVcd[i] & 0xffffu) / busWidth[i];
                peak = peak * 1000u / rep.bcmUnit[i];
                const uint32_t vote = peak < 1u ? 1u : (peak > 0x3fffu ? 0x3fffu : uint32_t(peak));
                rep.bwVote[n][i] = YogaGpuBringup::bcmCmd(commit, true, vote, vote);
            }
        }

        // HFI over the two queues set up above: commands in queue 0, answers in queue 1. Nothing takes the GMU
        // interrupt here, so the answer is polled. The GMU clock may still be the crystal, so the waits are long.
        auto hfiSend = [&](uint32_t msgId, const uint32_t *payload, uint32_t payloadDw) -> int32_t {
            return hfiMessage(hfiVa, msgId, payload, payloadDw, readGpu, writeGpu, cleanVa, delayUs, rep);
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
        uint32_t perf[4u + 3u * (SurfaceGmuArena::kMaxPoints + 1u) + 6u] = {0u, 1u, points + 1u, 3u};
        uint32_t perfWords = 4u;
        for (uint32_t n = 0; n <= points; ++n) {
            perf[perfWords++] = rep.gxVote[n];
            perf[perfWords++] = rep.depVote[n];
            perf[perfWords++] = n ? arena.point[n - 1u].khz : 0u;
        }
        const uint32_t own[6] = {2u, 2u, rep.cxVote[0], 0u, rep.cxVote[1], kGmuFreqKhz};
        for (const uint32_t word : own) perf[perfWords++] = word;
        // a6xx_hfi_msg_bw_table without its header: 5 counts and masks, 6 + 2*6 CNOC words, 8 + 16*8 DDR words.
        // Boot 11 sent 158 words and the GMU answered error 3 (invalid parameter).
        uint32_t bw[159] = {};
        bw[0] = rep.bwLevels + 1u;   // bw_level_num
        bw[1] = 1u;              // cnoc_cmds_num
        bw[2] = 3u;              // ddr_cmds_num
        bw[3] = 1u;              // cnoc_wait_bitmask
        bw[4] = rep.ddrWait;
        bw[5] = eCn0.addr;
        bw[11] = YogaGpuBringup::bcmCmd(true, false, 0u, 0u);
        bw[17] = YogaGpuBringup::bcmCmd(true, true, 0u, 1u);
        for (unsigned i = 0; i < 3u; ++i) {
            bw[23u + i] = rep.bcmAddr[i];
            for (uint32_t n = 0; n <= rep.bwLevels; ++n) bw[31u + 8u * n + i] = rep.bwVote[n][i];
        }
        // a6xx_hfi_enable_acd: the feature on (HFI_FEATURE_ACD 12), then its table without the header: version, the points that have a
        // word (bit n for perf index n), stride, count, 32 words. Only if a point needs it; the caller has told the AOSS before.
        const uint32_t acdOn[3] = {12u, 1u, 0u};
        uint32_t acd[36] = {1u, 0u, 1u, 0u};
        for (uint32_t n = 1; n <= points; ++n) {
            if (!arena.point[n - 1u].acd) continue;
            acd[1] |= 1u << n;
            acd[4u + acd[3]++] = arena.point[n - 1u].acd;
        }
        const uint32_t zero[2] = {0u, 0u};
        const uint32_t vote[3] = {1u, arena.start, rep.bwIndex[arena.start]};   // ack_type blocking, perf index, bus index
        const bool started = step(0u, "hfi-perf-fail", 15u, perf, perfWords) && step(1u, "hfi-bw-fail", 3u, bw, 159u) &&
                             (!acd[3] || (step(5u, "hfi-acd-feature-fail", 11u, acdOn, 3u) && step(6u, "hfi-acd-fail", 7u, acd, 36u))) &&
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

        // Mode 4: the caller is a driver that keeps the core. GPU_SET stays requested, so the GMU keeps the GX
        // domain on; the GMU, its SMMU context and the clock bits are left as they are.
        if ((mode == 4u || mode == 5u) && rep.gxOn && rep.faultCount == faultsBeforeTables) {
            rep.phase = "gx-held";
            return;
        }

        // Steps 10-14 (mode 3): with the GX domain held on, give the GPU its own SMMU context, program the
        // registers of a8xx_gpu.c hw_init with the X2 tables, start the command processor on the public
        // gen80100 SQE and AQE microcode, send CP_ME_INIT, leave secure mode the way Linux does on a board
        // without a zap shader, and have the CP write one word to memory. Interrupts stay masked (nothing here
        // takes them) and hardware clock gating is left off; both differ from Linux and are noted in the record.
        bool gpuStarted = false;
        if (mode == 3u && rep.gxOn) {
            setStep(10u);
            stage("gpu smmu");
            rep.gpuPhase = "gpu-smmu";
            // The four GX clock branches of gpucc-glymur.c (gx_gmu, gx_ahb_ff, gx_acd_ahb_ff, gx_rcg_ahb_ff) as
            // they stand while the GMU holds the domain on; bit 31 set means the branch is off. The GX core
            // clock itself belongs to the GMU-owned gxclkctl block, whose layout mainline does not describe.
            {
                static constexpr uint32_t kGxBranches[4] = {0x9060u, 0x9064u, 0x9068u, 0x906cu};
                for (unsigned i = 0; i < 4u; ++i) rep.gxBranch[i] = readCc(kGxBranches[i]);
            }
            const uint32_t faultsBeforeGpu = rep.faultCount;
            uint8_t *mem = arena.gpuMemVa;
            memset(mem, 0, kGpuMemBytes);
            memcpy(mem + kSqeOff, sqe + 4u, sqeLen - 4u);   // the first dword is the file's version word
            memcpy(mem + kAqeOff, aqe + 4u, aqeLen - 4u);
            cleanVa(mem, kGpuMemBytes);
            YogaGpuBringup::LpaeTable pt0;
            bool pt0Ok = pt0.init(arena.gpuTablesVa, arena.gpuTablesPa, arena.gpuTablesBytes);
            pt0Ok = pt0Ok && pt0.mapContiguous(kGpuSqeVa, arena.gpuMemPa + kSqeOff, 0x20000u, YogaGpuBringup::kUnprivRo);
            pt0Ok = pt0Ok && pt0.mapContiguous(kGpuAqeVa, arena.gpuMemPa + kAqeOff, 0x8000u, YogaGpuBringup::kUnprivRo);
            pt0Ok = pt0Ok && pt0.mapContiguous(kGpuRingVa, arena.gpuMemPa + kRingOff, 0x8000u, YogaGpuBringup::kPrivRw);
            pt0Ok = pt0Ok && pt0.mapContiguous(kGpuMemptrsVa, arena.gpuMemPa + kMemptrsOff, 0x1000u, YogaGpuBringup::kPrivRw);
            pt0Ok = pt0Ok && pt0.mapContiguous(kGpuPwrupVa, arena.gpuMemPa + kPwrupOff, 0x1000u, YogaGpuBringup::kPrivRw);
            rep.cb0TablesUsed = pt0.used;
            if (!pt0Ok) {
                rep.gpuPhase = "gpu-pt-fail";
            } else {
                cleanVa(arena.gpuTablesVa, pt0.used);
                // Context 0 for stream ids 0 and 1, programmed like context 1 above; ASID 0.
                const uint32_t cb0 = cbBase;
                writeSmmu(0x0c00u + 0u, 2u << 16);
                writeSmmu(0x0800u + 0u, 0u);
                writeSmmu(0x0c00u + 4u, 2u << 16);
                writeSmmu(0x0800u + 4u, 0u);
                writeSmmu(cb0 + 0x000u, 0u);
                cb0Active = true;
                writeSmmu(cb0 + 0x004u, (3u << 8) | 3u);
                writeSmmu(0x1800u + 0u, 1u);
                writeSmmu(0x1000u + 0u, (1u << 16) | (0xfu << 12) | (3u << 8));
                writeSmmu(cb0 + 0x010u, 2u | (7u << 15) | (1u << 4));
                writeSmmu(cb0 + 0x030u, (2u << 12) | 32u | (1u << 23));
                writeSmmu(cb0 + 0x020u, uint32_t(pt0.rootPa() & 0xffffffffu));
                writeSmmu(cb0 + 0x024u, uint32_t(pt0.rootPa() >> 32));
                writeSmmu(cb0 + 0x028u, 0u);
                writeSmmu(cb0 + 0x02cu, 0u);
                writeSmmu(cb0 + 0x038u, 0xf404ff44u);
                writeSmmu(cb0 + 0x03cu, 0u);
                writeSmmu(cb0 + 0x058u, 0xffffffffu);
                writeSmmu(cb0 + 0x000u, (1u << 0) | (1u << 1) | (1u << 2) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 12));
                if (rep.faultCount == faultsBeforeGpu) {
                    smmuTlbi(0u);
                    writeSmmu(0x0c00u + 0u, 0u);
                    writeSmmu(0x0800u + 0u, (1u << 31) | 0u);
                    writeSmmu(0x0c00u + 4u, 0u);
                    writeSmmu(0x0800u + 4u, (1u << 31) | 1u);
                }
                rep.smr0Rb = readSmmu(0x0800u + 0u);
                rep.smr1Rb = readSmmu(0x0800u + 4u);
                rep.s2cr0Rb = readSmmu(0x0c00u + 0u);
                rep.cb0SctlrRb = readSmmu(cb0 + 0x000u);
            }
            if (pt0Ok && rep.faultCount != faultsBeforeGpu) rep.gpuPhase = "gpu-smmu-fault";

            if (pt0Ok && rep.faultCount == faultsBeforeGpu) {
                setStep(11u);
                stage("gpu hw init");
                rep.gpuPhase = "hw-init";
                auto wr64 = [&](uint32_t dw, uint64_t v) {
                    writeGpu(dw, uint32_t(v & 0xffffffffu));
                    writeGpu(dw + 1u, uint32_t(v >> 32));
                };
                auto aperture = [&](uint32_t pipe) { writeGpu(kApertureHost, pipe << 12); };
                rep.rbbmBefore = readGpu(kRbbmStatus);
                rep.int0Before = readGpu(kRbbmInt0Status);
                if (arena.cacheSlice1) cacheSliceRegs(writeGpu, readGpu, arena.cacheSlice1, rep.cacheCntl0, rep.cacheCntl1);
                const uint32_t gmemProtect = hwInitRegs(writeGpu, readGpu);
                aperture(kPipeBr);
                rep.protectCntlRb = readGpu(kCpProtectCntlPipe);
                aperture(kPipeNone);
                rep.protect0Rb = readGpu(kCpProtectGlobal);
                writeGpu(kRbbmInt0Mask, 0u);   // Linux writes A8XX_INT_MASK here; no handler is attached in this test
                wr64(kCpSqeInstrBase, kGpuSqeVa);
                wr64(kCpAqeInstrBase0, kGpuAqeVa);
                wr64(kCpRbBase, kGpuRingVa);
                writeGpu(kCpRbCntl, 12u | (2u << 8));   // MSM_GPU_RB_CNTL_DEFAULT for a 32 KiB ring
                wr64(kCpRbRptrAddr, kGpuMemptrsVa);
                wr64(kCpRbRptrAddrBv, kGpuMemptrsVa + 8u);
                rep.sqeBaseRb = readGpu(kCpSqeInstrBase);

                auto *rb = reinterpret_cast<volatile uint32_t *>(mem + kRingOff);
                uint32_t wptr = 0;
                auto rbPut = [&](uint32_t v) {
                    rb[wptr] = v;
                    wptr = (wptr + 1u) & (kRingDwords - 1u);
                };
                auto rbFlush = [&]() {
                    cleanVa(mem + kRingOff, kRingDwords * 4u);
                    writeGpu(kCpRbWptr, wptr);
                };
                auto pipeStatus = [&]() {
                    aperture(kPipeBr);
                    rep.brHwFault = readGpu(kCpHwFaultStatusPipe);
                    rep.brIntStatus = readGpu(kCpIntStatusPipe);
                    rep.brPipeStatus = readGpu(kCpPipeStatusPipe);
                    rep.brSqeStatus = readGpu(kCpSqeStatusPipe);
                    aperture(kPipeNone);
                };

                if (rep.faultCount != faultsBeforeGpu) {
                    rep.gpuPhase = "hw-init-fault";
                } else {
                    setStep(12u);
                    stage("cp init");
                    rep.gpuPhase = "cp-init";
                    gpuStarted = true;
                    writeGpu(kCpSqeCntl, 1u);
                    rep.sqeCntlRb = readGpu(kCpSqeCntl);
                    // a8xx_cp_init: CP_THREAD_CONTROL (concurrent binning off), CP_ME_INIT with the register
                    // list address. The list page is all zero here, as it is on Linux's first CP_ME_INIT.
                    rbPut(YogaGpuBringup::pkt7(23u, 1u));
                    rbPut(1u << 27);
                    rbPut(YogaGpuBringup::pkt7(72u, 7u));
                    rbPut((1u << 0) | (1u << 1) | (1u << 3) | (1u << 6) | (1u << 8));
                    rbPut(0x00000003u);
                    rbPut(0x20000000u);
                    rbPut(0x00000002u);
                    rbPut(kGpuPwrupVa);
                    rbPut(0u);
                    rbPut(1u << 31);
                    rbFlush();
                    rep.cpInitWptr = wptr;
                    for (unsigned t = 0; t < 2000u && rep.faultCount == faultsBeforeGpu; ++t) {
                        rep.cpInitRptr = readGpu(kCpRbRptr);
                        rep.cpInitPolls = t + 1u;
                        if (rep.cpInitRptr == wptr) break;
                        delayUs(1000u);
                    }
                    delayUs(2000u);
                    rep.rbbmAfterInit = readGpu(kRbbmStatus);
                    rep.int0AfterInit = readGpu(kRbbmInt0Status);
                    rep.cpGlobalAfterInit = readGpu(kCpIntStatusGlobal);
                    pipeStatus();
                    rep.cpInitOk = rep.faultCount == faultsBeforeGpu && rep.cpInitRptr == wptr;
                    if (!rep.cpInitOk) {
                        rep.gpuPhase = rep.faultCount != faultsBeforeGpu ? "cp-init-fault" : "cp-init-timeout";
                    } else {
                        setStep(13u);
                        stage("secure exit");
                        rep.gpuPhase = "secure-exit";
                        // glymur.dtsi has no zap shader node, so Linux takes the register path on this platform.
                        writeGpu(kSecvidTrustCntl, 0u);
                        rep.secvidRb = readGpu(kSecvidTrustCntl);
                        aperture(kPipeBr);
                        writeGpu(kRbGmemProtect, gmemProtect);
                        rep.gmemProtectRb = readGpu(kRbGmemProtect);
                        aperture(kPipeNone);
                        rep.int0AfterSecure = readGpu(kRbbmInt0Status);
                    }
                    if (rep.cpInitOk && rep.faultCount != faultsBeforeGpu) {
                        rep.gpuPhase = "secure-exit-fault";
                    } else if (rep.cpInitOk) {
                        setStep(14u);
                        stage("cp fence");
                        rep.gpuPhase = "cp-fence";
                        constexpr uint32_t fenceValue = 0x58324735u;
                        rbPut(YogaGpuBringup::pkt7(23u, 1u));
                        rbPut((1u << 31) | 1u);   // CP_SYNC_THREADS | CP_SET_THREAD_BR, as a submission starts
                        rbPut(YogaGpuBringup::pkt7(61u, 3u));   // CP_MEM_WRITE
                        rbPut(kGpuMemptrsVa + 0x10u);
                        rbPut(0u);
                        rbPut(fenceValue);
                        rbFlush();
                        rep.fenceWptr = wptr;
                        for (unsigned t = 0; t < 2000u && rep.faultCount == faultsBeforeGpu; ++t) {
                            cleanVa(mem + kMemptrsOff, 64u);
                            rep.fenceGot = *reinterpret_cast<const volatile uint32_t *>(mem + kMemptrsOff + 0x10u);
                            rep.fencePolls = t + 1u;
                            if (rep.fenceGot == fenceValue) break;
                            delayUs(1000u);
                        }
                        rep.fenceRptr = readGpu(kCpRbRptr);
                        cleanVa(mem + kMemptrsOff, 64u);
                        rep.shadowRptr = *reinterpret_cast<const volatile uint32_t *>(mem + kMemptrsOff);
                        rep.fenceOk = rep.faultCount == faultsBeforeGpu && rep.fenceGot == fenceValue;
                        pipeStatus();
                        rep.gpuPhase = rep.fenceOk ? "cp-fence-ok"
                                                   : (rep.faultCount != faultsBeforeGpu ? "cp-fence-fault" : "cp-fence-timeout");
                    }
                }
                rep.rbbmEnd = readGpu(kRbbmStatus);
                rep.int0End = readGpu(kRbbmInt0Status);
                rep.cpGlobalEnd = readGpu(kCpIntStatusGlobal);
            }
            rep.gfsrEnd = readSmmu(0x0048u);
            rep.cb0Fsr = readSmmu(cbBase + 0x058u);
            rep.cb0FarLo = readSmmu(cbBase + 0x060u);
            rep.cb0FarHi = readSmmu(cbBase + 0x064u);
            rep.cb0Fsynr0 = readSmmu(cbBase + 0x068u);
        }

        // Step 9: release the request and let the GMU take everything down itself (a6xx_gmu_shutdown).
        setStep(9u);
        stage("slumber");
        writeGpu(kH2gIrqSet, 1u << 31);
        delayUs(5000u);
        if (gpuStarted) {
            // a8xx_bus_clear_pending_transactions(gx_off = false): stop new GBIF client requests, then all
            // AXI requests, and clear the halt again before the GMU powers the core down.
            for (unsigned k = 0; k < 2u; ++k) {
                writeGpu(kGbifHalt, 1u << k);
                for (unsigned t = 0; t < 1000u; ++t) {
                    rep.gbifAck[k] = readGpu(kGbifHaltAck);
                    rep.gbifPolls[k] = t + 1u;
                    if (rep.gbifAck[k] & (1u << k)) break;
                    delayUs(100u);
                }
            }
            writeGpu(kGbifHalt, 0u);
        }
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
