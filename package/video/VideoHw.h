// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 3365412ecd7bfe63fd7a7c83e309a25c8bec6119, by way of
// yzddmr6/onepluspad-2pro-macos 1.0.1 (drivers/soc/video/VideoHw.h).
// Changed for this port (2026-12-29): the video unit of the X2 Plus is the next generation (3.6 for 3.5). What is this chip's comes from
// SurfaceVideoTables.h, generated from Linux: addresses, clocks, the oscillator, power switches, streams, the firmware's memory, the
// ranges for the secure world, the core's fuse word. What stays is the unit's own register layout and its firmware's language, which
// Linux's driver treats alike for both. The parts for that machine's votes, operating points and hypervisor are gone.
#pragma once
#include <stdint.h>
#include "SurfaceVideoTables.h"

namespace sm8750video {

// ----------------------------------------------------------------------------------------------------------------- blocks
constexpr uint64_t kIris = surfaceVideo::kUnit;
constexpr uint32_t kIrisBytes = surfaceVideo::kUnitBytes;
constexpr uint64_t kVideoCc = surfaceVideo::kClocksAt;
constexpr uint32_t kVideoCcBytes = 0x10000;
constexpr uint64_t kGcc = surfaceVideo::kGccAt;
constexpr uint32_t kGccBytes = 0x1f9000;
constexpr uint64_t kSmmu = 0x15000000;
constexpr uint32_t kSmmuBytes = 0x100000;
// The registers of the clock blocks under the names the other files here know.
constexpr uint32_t kGccVideoAhb = surfaceVideo::kGccBus, kGccVideoXo = surfaceVideo::kGccCrystal, kGccVideoAxi0 = surfaceVideo::kGccMemory0,
                   kGccVideoAxi1 = surfaceVideo::kGccMemory;   // "axi1" there is the controller's way to memory, AXI0C here
constexpr uint32_t kCcPll0 = 0x0000, kPllOpmode = 0x04, kPllState = 0x08, kPllL = 0x10, kPllAlpha = 0x14;
constexpr uint32_t kCcMvs0Rcg = surfaceVideo::kSource, kCcMvs0cGdsc = surfaceVideo::kPowerControl, kCcMvs0cClk = surfaceVideo::kControl,
                   kCcMvs0cFreerun = surfaceVideo::kControlFree, kCcMvs0Gdsc = surfaceVideo::kPower0, kCcMvs0Clk = surfaceVideo::kCore0,
                   kCcMvs0Freerun = surfaceVideo::kCore0Free, kCcMvs0Div = surfaceVideo::kDivider0;
constexpr uint32_t kGdscCfg = 0x4;            // a power switch's second word: bit 16 it is up, bit 15 it is down

// ------------------------------------------------------------------------------------------------------------- the core
// iris_vpu_register_defines.h / iris_vpu_common.c / iris_vpu3x.c, offsets from kIris. Regions: VCODEC 0x00000 (the codec, MVS0
// domain), CPU (CPU_CS / CPU_IC) 0xa0000, WRAPPER 0xb0000, WRAPPER_TZ 0xc0000, AON 0xe0000 (these four: the controller, MVS0C).
constexpr uint32_t kVcodecIdleStatus = 0x70;  // VCODEC_SS_IDLE_STATUSN + 4 x pipe (4 VPP pipes on SM8750); bit 22 idle
constexpr unsigned kVppPipes = 4;
constexpr uint32_t kAonNocResetReq = 0x1f000, kAonNocResetAck = 0x1f004;   // AON_WRAPPER_MVP_NOC_RESET_REQ/ACK (codec space)
constexpr uint32_t kCpuCsA2hSoftIntClr = 0xa001c;   // write-to-clear: never loaded by the survey
constexpr uint32_t kClearXtensa2HostIntr = 1u << 0; // CLEAR_XTENSA2HOST_INTR (iris_vpu_register_defines.h)
constexpr uint32_t kCtrlInit = 0xa0048;       // CTRL_INIT: bit 0 written by the host to start the firmware's HFI
constexpr uint32_t kCtrlStatus = 0xa004c;     // CTRL_STATUS: bit 0 init done, 7:1 error (0x4: bad UC region), bit 8 PC_READY, bit 30
                                              // idle message
constexpr uint32_t kQtblInfo = 0xa0050, kQtblAddr = 0xa0054;   // queue table: enable bit 0; its device (IOVA) address
constexpr uint32_t kSciaCmdArg3 = 0xa0058;    // CPU_CS_SCIACMDARG3 (the host writes 1 at boot)
constexpr uint32_t kSfrAddr = 0xa005c;        // the subsystem-failure-reason buffer's IOVA (+ the core arch)
constexpr uint32_t kUcRegionAddr = 0xa0064, kUcRegionSize = 0xa0068;   // the uncached region (queues + SFR), 1 MiB aligned
constexpr uint32_t kH2xSoftIntEn = 0xa0148;   // CPU_CS_H2XSOFTINTEN: bit 0 host-to-firmware interrupt enable
constexpr uint32_t kCpuIcSoftInt = 0xa0150;   // CPU_IC_SOFTINT: a write rings the firmware: never loaded by the survey
constexpr uint32_t kAhbBridgeSyncReset = 0xa0160;
constexpr uint32_t kX2Rpmh = 0xa0168;         // CPU_CS_X2RPMH: bit 0 mask the firmware's signal, bit 1 mask core power-on
constexpr uint32_t kWrapperHwVersion = 0xb0000;   // venus WRAPPER_HW_VERSION at the v6 wrapper base (inferred for VPU 3.5):
                                                  // major 30:28 (mask 0x78000000), minor 27:16, step 15:0
constexpr uint32_t kWrapperIntrStatus = 0xb000c;  // bit 2 A2H (a message), bit 3 A2H watchdog
constexpr uint32_t kWrapperIntrMask = 0xb0010;    // bit 2 / bit 3 masked when set
constexpr uint32_t kWrapperIntrA2hCpu = 1u << 2;  // WRAPPER_INTR_STATUS_A2H_BMSK / WRAPPER_INTR_MASK_A2HCPU_BMSK
constexpr uint32_t kWrapperIntrA2hWd = 1u << 3;   // WRAPPER_INTR_STATUS_A2HWD_BMSK / WRAPPER_INTR_MASK_A2HWD_BMSK
constexpr uint32_t kDebugBridgeLpiCtl = 0xb0054, kDebugBridgeLpiStatus = 0xb0058;
constexpr uint32_t kCpuNocLpiCtl = 0xb005c, kCpuNocLpiStatus = 0xb0060;   // status: bit 0 done, 1 deny, 2 active
constexpr uint32_t kWrapperSpare0 = 0xb0078;      // VPU 3.5 boot register (the host writes 1 before CTRL_INIT)
constexpr uint32_t kCorePowerStatus = 0xb0080;    // bit 1: the codec (MVS0) is powered
constexpr uint32_t kCoreClockConfig = 0xb0088;    // 0 = core clock runs (the host writes 0 at power-on)
constexpr uint32_t kTzCpuStatus = 0xc0010;        // bit 0: the firmware's CPU is in WFI
constexpr uint32_t kTzAxiClockConfig = 0xc0014, kTzQns4pdxFifoReset = 0xc0018;
constexpr uint32_t kAonNocLpiCtl = 0xe0000, kAonNocLpiStatus = 0xe0004;
constexpr uint32_t kAonNocCoreSwReset = 0xe0018, kAonNocCoreClkCtl = 0xe0020, kAonSpare = 0xe0028;
constexpr uint32_t kAonVideoCtlNocLpiCtl = 0xe002c, kAonVideoCtlNocLpiStatus = 0xe0030;

// ------------------------------------------------------------------------------------------------- firmware and the secure world
constexpr uint32_t kPasId = 9;                // iris_firmware.c: the video firmware's number there (1 and 36 are the audio processor's)
constexpr uint32_t kCmdProtectVideo = 0x08;   // qcom_scm.c QCOM_SCM_MP_VIDEO_VAR, in the memory service (0x0c)
// The highest address the unit may be given. Linux says 0xffe00000 for this chip and 0xe0000000 for every other unit of this kind; the
// lower one costs nothing.
constexpr uint64_t kIovaLimit = 0xe0000000;
constexpr uint32_t kFuseMonitor = 0xb0008;    // WRAPPER_EFUSE_MONITOR

// --------------------------------------------------------------------------------------------------------- HFI (level 4 = V3)
// iris_hfi_queue.h: one queue table (a 288-byte table header, then three 56-byte queue headers: command, message, debug; 456
// bytes), then three queues of 1024 x 64 x 16 bytes (1 MiB each, variable-size packets in 32-bit words, read/write indices in words); the SFR is
// 4 KiB. iris_hfi_gen2_packet.h: a 32-byte header {size, session_id, header_id, reserved[4], num_packets} followed by packets of
// a 32-byte {size, type, flags, payload_info, port, packet_id, reserved[2]} plus the payload.
constexpr uint32_t kHfiQueueBytes = 1024u * 64u * 16u;
constexpr uint32_t kHfiCmdInit = 0x01000001, kHfiPropImageVersion = 0x03000001;

// ============================================================================================================================
// Levels 2-4 of sm8750-video (the ladder's V1-V3). The facts the writes take, each with its source.
// ============================================================================================================================

// ------------------------------------------------------------------------------------------------- clock switches
constexpr uint32_t kCbcrEnable = 1u << 0, kCbcrHwcg = 1u << 1, kCbcrAres = 1u << 2, kCbcrOff = 1u << 31;
constexpr uint32_t kCbcrNocFsmShift = 28, kCbcrNocFsmOn = 2;   // clk-branch.h: CBCR_NOC_FSM_STATUS 30:28, FSM_STATUS_ON
constexpr uint32_t kBranchHaltUs = 200;                        // clk_branch_wait: 200 x 1 us
constexpr uint32_t kBranchVotedOffUs = 10;                     // a voted branch's disable: a 10 us delay instead of a poll

// ------------------------------------------------------------------------------------------------- the clock block
// The oscillator (Taycan EKO_T has the ELU's registers and is driven the same way: clk-alpha-pll.h, clk-alpha-pll.c).
constexpr uint32_t kPllStatus = 0x0c, kPllUserCtl = 0x18, kPllUserCtlU = 0x1c, kPllConfigCtl = 0x20, kPllConfigCtlU = 0x24,
                   kPllConfigCtlU1 = 0x28, kPllTestCtl = 0x2c, kPllTestCtlU = 0x30;
constexpr uint32_t kPllOutctrl = 1u << 0, kPllResetN = 1u << 2, kPllPcalNotDone = 1u << 8,
                   kPllAckLatch = 1u << 13, kPllLatchInput = 1u << 14, kPllLockDet = 1u << 31;
constexpr uint32_t kPllStandby = 0, kPllRun = 1, kPllLValMask = 0xffffu;
constexpr uint32_t kPllOutMask = 7, kPllEnableVoteRun = 1u << 25;   // USER_CTL: the outputs; FSM (voted) mode
constexpr uint32_t kPllCalL = 0x44u << 16;                          // TRION_PLL_CAL_VAL in L_VAL 31:16 (no cal_l in the config)
constexpr uint32_t kPllLockUs = 1500;                               // wait_for_pll: 1500 x 1 us for LOCK_DET
// RCG2 (clk-rcg2.c): CMD UPDATE 0, ROOT_EN 1, ROOT_OFF 31; CFG source 10:8, half-divider 4:0 (hid_width 5), mode 13:12, HW_CLK_CTRL 20.
constexpr uint32_t kRcgUpdate = 1u << 0, kRcgRootEn = 1u << 1, kRcgRootOff = 1u << 31;
constexpr uint32_t kRcgCfgMask = 0x1fu | 7u << 8 | 3u << 12 | 1u << 20;
// video_cc_mvs0_clk_src F(720000000, P_VIDEO_CC_PLL0_OUT_MAIN, 1, 0, 0) (videocc-glymur.c): source 1 (parent_map_1), pre_div 2 * 1 - 1 = 1. Shared
// RCG (clk_rcg2_shared_ops): enable = force ROOT_EN, CFG, UPDATE, release; disable = park on the safe source (XO, CFG 0) the same way.
constexpr uint32_t kMvs0Cfg720 = 1u << 8 | 1u, kRcgCfgXo = 0;
constexpr uint32_t kRcgUpdateUs = 500;                              // update_config / clk_rcg2_set_force_enable: 500 x 1 us
constexpr uint32_t kMvs0DivFor240 = 2;                              // video_cc_mvs0_div_clk_src (read only): 720 MHz / (2 + 1)
// GDSC (gdsc.c), both video GDSCs POLL_CFG_GDSCR | RETAIN_FF_ENABLE, en_rest_wait 2, en_few_wait 2, clk_dis_wait 6; MVS0 also
// HW_CTRL_TRIGGER (hardware mode switched by the iris driver: on after the firmware boots, off before the power-off).
constexpr uint32_t kGdscCollapse = 1u << 0, kGdscHwControl = 1u << 1, kGdscSwOverride = 1u << 2, kGdscRetainFf = 1u << 11,
                   kGdscPwrOn = 1u << 31;
constexpr uint32_t kGdscWaitMask = 0xfu << 20 | 0xfu << 16 | 0xfu << 12, kGdscWaits = surfaceVideo::kPowerWaits;
constexpr uint32_t kGdscPowerUpComplete = 1u << 16, kGdscPowerDownComplete = 1u << 15;   // CFG_GDSCR (GDSCR + 4)
constexpr uint32_t kGdscPollUs = 2000;                              // STATUS_POLL_TIMEOUT_US
// ------------------------------------------------------------------------------------------------------- the core (V1, V3)
// iris_vpu3x.c iris_vpu33_power_off_hardware (VPU 3.5's codec power-off), iris_vpu_common.c iris_vpu35_vpu4x_power_off_controller,
// iris_vpu_set_preset_registers, iris_vpu_boot_firmware, iris_vpu_prepare_pc.
constexpr uint32_t kVcodecIdle = 1u << 22;                          // VCODEC_SS_IDLE_STATUSN: readl_poll_timeout(.., 2000, 20000)
constexpr uint32_t kIdlePollUs = 20000, kIdleStepUs = 2000;
constexpr uint32_t kLpiReq = 1u << 0;                               // REQ_POWER_DOWN_PREP
constexpr uint32_t kLpiDone = 1u << 0, kLpiDeny = 1u << 1, kLpiActive = 1u << 2;
constexpr uint32_t kLpiPollUs = 2000, kLpiStepUs = 200;             // readl_poll_timeout(.., 200, 2000)
constexpr unsigned kLpiRetries = 1000;                              // "Retry up to 1000 times as recommended by hardware documentation"
constexpr uint32_t kLpiRetryUsCodec = 15, kLpiRetryUsCtl = 10;      // udelay(15) (codec MVP NoC), usleep_range(10, 20) (video-ctl NoC)
constexpr uint32_t kBridgeSwReset = 1u << 0, kBridgeHwResetDisable = 1u << 1;
constexpr uint32_t kX2RpmhMaskAll = 3;                              // MSK_SIGNAL_FROM_TENSILICA | MSK_CORE_POWER_ON
constexpr uint32_t kCorePowered = 1u << 1;                          // WRAPPER_CORE_POWER_STATUS bit 1
constexpr uint32_t kCtrlStatusInitDone = 1u << 0, kCtrlStatusErrorMask = 0xfe, kCtrlStatusErrorUcRegion = 0x4,
                   kCtrlStatusPcReady = 0x100, kCtrlStatusIdle = 1u << 30;
constexpr unsigned kBootPolls = 1000;                               // iris_vpu_boot_firmware: 1000 x usleep_range(50, 100)
constexpr uint32_t kBootPollUs = 100;
constexpr uint32_t kPcPollUs = 2500, kPcStepUs = 250;               // iris_vpu_prepare_pc: readl_poll_timeout(.., 250, 2500)
constexpr uint32_t kUcRegionAlign = 1u << 20, kSfrBytes = 4096, kSfrCoreArch = 1;   // SFR_ADDR = SFR IOVA + VIDEO_ARCH_LX (1)
constexpr uint32_t kH2xEnable = 1, kSoftIntH2a = 1;                 // HOST2XTENSA_INTR_ENABLE; 1 << CPU_IC_SOFTINT_H2A_SHFT (0)
constexpr uint32_t kHfiResponseMs = 1000;                           // HW_RESPONSE_TIMEOUT_VALUE
constexpr uint32_t kIdleCollapseMs = 1500;                          // AUTOSUSPEND_DELAY_VALUE = HW_RESPONSE_TIMEOUT_VALUE + 500

// ------------------------------------------------------------------------------------------------------ the unit's own addresses
// From 0x80000000: above what the non-pixel streams cannot reach (kLowestAddress), below the limit. The queues, 1 MiB aligned, first.
constexpr uint32_t kIovaBase = 0x80000000u;
constexpr uint32_t kQueueTableBytes = 456;                          // 288 + 3 x 56
constexpr uint32_t kQueueAreaBytes = (kQueueTableBytes + 3 * kHfiQueueBytes + 4095) & ~4095u;   // 0x301000
constexpr uint32_t kSfrOffset = kQueueAreaBytes;                    // the SFR right after the queues, inside the UC region
constexpr uint32_t kUcBytes = kQueueAreaBytes + kSfrBytes;          // 0x302000 bytes backed by memory
constexpr uint32_t kUcRegionBytes = (kUcBytes + kUcRegionAlign - 1) & ~(kUcRegionAlign - 1);   // 0x400000 declared
static_assert(kUcRegionBytes == 0x400000, "the UC region the firmware is told about");
static_assert(kIovaBase >= surfaceVideo::kLowestAddress && kIovaBase % kUcRegionAlign == 0 && kIovaBase + kUcRegionBytes <= kIovaLimit, "the window");

// ---------------------------------------------------------------------------------------------------------- HFI gen2 (V3)
// iris_hfi_common.h / iris_hfi_gen2_defines.h / iris_hfi_gen2_packet.c / iris_hfi_queue.c / ubwc_config.c (sm8750_data).
constexpr uint32_t kHfiHeaderBytes = 32, kHfiPacketBytes = 32, kHfiCorePacketBytes = 4096;   // IFACEQ_CORE_PKT_SIZE
constexpr uint32_t kHfiCmdPowerCollapse = 0x01000002, kHfiCmdBegin = 0x01000000, kHfiCmdEnd = 0x01ffffff;
constexpr uint32_t kHfiPropIntraFramePc = 0x03000002, kHfiPropUbwcMaxChannels = 0x03000003, kHfiPropUbwcMalLength = 0x03000004,
                   kHfiPropUbwcHbb = 0x03000005, kHfiPropUbwcSwzl1 = 0x03000006, kHfiPropUbwcSwzl2 = 0x03000007,
                   kHfiPropUbwcSwzl3 = 0x03000008, kHfiPropUbwcBankSpreading = 0x03000009;
constexpr uint32_t kHfiPropBegin = 0x03000000, kHfiPropEnd = 0x03ffffff, kHfiSysErrorBegin = 0x05000000, kHfiSysErrorEnd = 0x05ffffff;
constexpr uint32_t kHfiHostIntr = 1, kHfiHostResponse = 2, kHfiHostNonDiscardable = 4, kHfiHostGetProperty = 8;
constexpr uint32_t kHfiFwSuccess = 1, kHfiFwInformation = 2, kHfiFwSessionError = 4, kHfiFwSystemError = 8;
constexpr uint32_t kHfiPayloadNone = 0, kHfiPayloadU32 = 1, kHfiPortNone = 0, kHfiArchLx = 1;
constexpr uint32_t kHfiVersionChars = 128;                          // IRIS_FW_VERSION_LENGTH
// ubwc_config.c glymur_data (Kalambo has it too): compression 5.0, both swizzles off, highest bank bit 16; from that: eight channels
// (macrotile), 32 bytes at least, spread over the banks.
constexpr uint32_t kUbwcMaxChannels = 8, kUbwcMalLength = 32, kUbwcHbb = 16, kUbwcSwzl1 = 0, kUbwcSwzl2 = 0, kUbwcSwzl3 = 0,
                   kUbwcBankSpreading = 1;
constexpr uint32_t kIfaceqDefaultHeader = 0x0101;                   // IFACEQ_DFLT_QHDR

}  // namespace sm8750video
