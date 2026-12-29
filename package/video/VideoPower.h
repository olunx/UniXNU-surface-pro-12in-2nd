// SPDX-License-Identifier: GPL-2.0-only
// The video unit's power and clocks, on and off, in Linux's order for the 3.6 unit with one core (iris_vpu3x.c iris_vpu36_ops, iris_vpu_common.c;
// the clock block as videocc-glymur.c, clk-alpha-pll.c, clk-rcg2.c, clk-branch.c and gdsc.c drive it), at the slowest working point: 720 MHz
// from the oscillator, 240 for the core. Rewritten for this port after VideoPower.h of yzddmr6/onepluspad-2pro-macos 1.0.1 (Leo Zhang,
// BSD-2-Clause-Patent; LICENSE here), which does this for the 3.5 unit: its structure, its waits and what it does when one of them fails.
//
// Whatever was switched on here is switched off again, also when a step fails. What the firmware had on already stays on: the display hangs on
// the same supply, and that supply (mmcx) is not touched at all.
// The owner's Hw adds to VideoOps.h's: bool supply(bool on) (mxc.lvl, nominal, shared with the cameras), bool way(void) (the voter MM1).
#pragma once
#include "VideoOps.h"

namespace sm8750video {

struct PowerState {
  bool supply = false, configured = false, gccAhb = false, gccXo = false, own[3] = {};
  bool controller = false, memory = false, pll = false, source = false, controlFree = false, control = false;
  bool core = false, memory0 = false, coreFree = false, coreClock = false, hardware = false;
  bool on = false;
  bool pasUnloaded = false;     // the secure world has stopped the firmware: the processor's own registers are left alone from then on
  int failedStep = 0;
  uint32_t failedValue = 0, offWarnings = 0;
};

template <class O>
class Power {
 public:
  Power(O &ops, PowerState &st) : ops(ops), st(st) {}
  O &ops;
  PowerState &st;

  bool clocksReadable() const { return st.supply && st.configured; }
  bool controllerReadable() const { return st.controller && st.memory && st.controlFree && st.control; }
  bool coreReadable() const { return controllerReadable() && st.core && st.memory0 && st.coreFree && st.coreClock; }

  int on()
  {
    const int rc = steps();
    if (rc) {
      ops.hw.note("power: %s at step %d (last value %08x): everything off again", errorName(rc), st.failedStep, st.failedValue);
      registers();
      off();
      return rc;
    }
    st.on = true;
    return kOk;
  }
  // Linux's order; a wait that fails is noted and the rest still happens, as there. kErrOffCheck: a power switch still says on.
  int off()
  {
    st.on = false;
    ops.hw.stage(kStepCodecOff, "the core off");
    coreOff();
    ops.hw.stage(kStepCtrlOff, "the controller off");
    controllerOff();
    int rc = kOk;
    if (clocksReadable()) {
      const uint32_t c = ops.rd(kVideoCc + kCcMvs0cGdsc), d = ops.rd(kVideoCc + kCcMvs0Gdsc);
      ops.hw.note("power: off: power switches %08x %08x, %u waits that failed", c, d, st.offWarnings);
      if ((c | d) & kGdscPwrOn) rc = kErrOffCheck;
      const uint32_t always[] = {surfaceVideo::kClockBus, surfaceVideo::kClockSleep, surfaceVideo::kClockCrystal};
      for (unsigned i = 3; i-- > 0;)
        if (st.own[i]) ops.clear(kVideoCc + always[i], kCbcrEnable, "clock block: one of its own clocks, as found");
    }
    if (st.gccXo) ops.clear(kGcc + kGccVideoXo, kCbcrEnable, "crystal clock: as found");
    if (st.gccAhb) ops.clear(kGcc + kGccVideoAhb, kCbcrEnable, "bus clock: as found");
    st.gccXo = st.gccAhb = st.configured = false;           // the next start sets the clock block up anew
    if (st.supply && ops.hw.supply(false)) st.supply = false;
    return rc;
  }
  // The core's power switch to the firmware, once that runs (iris_vpu36_set_hwmode), after a pulse on the bridge to the core.
  bool toFirmware()
  {
    bridge();
    ops.set(kVideoCc + kCcMvs0Gdsc, kGdscHwControl, "core power: the firmware switches it");
    ops.hw.delayUs(1);
    st.hardware = true;
    return ops.rd(kVideoCc + kCcMvs0Gdsc) & kGdscHwControl;
  }
  void registers()
  {
    if (clocksReadable())
      ops.hw.note("power: gcc %08x %08x %08x; oscillator %08x source %08x/%08x; power %08x/%08x core %08x/%08x; clocks %08x %08x core %08x %08x",
                  ops.rd(kGcc + kGccVideoAhb), ops.rd(kGcc + kGccVideoAxi1), ops.rd(kGcc + kGccVideoAxi0), ops.rd(kVideoCc + kCcPll0),
                  ops.rd(kVideoCc + kCcMvs0Rcg), ops.rd(kVideoCc + kCcMvs0Rcg + 4), ops.rd(kVideoCc + kCcMvs0cGdsc), ops.rd(kVideoCc + kCcMvs0cGdsc + 4),
                  ops.rd(kVideoCc + kCcMvs0Gdsc), ops.rd(kVideoCc + kCcMvs0Gdsc + 4), ops.rd(kVideoCc + kCcMvs0cClk), ops.rd(kVideoCc + kCcMvs0cFreerun),
                  ops.rd(kVideoCc + kCcMvs0Clk), ops.rd(kVideoCc + kCcMvs0Freerun));
    if (controllerReadable())
      ops.hw.note("unit: version %08x fuses %08x status %08x power %08x clock %08x processor %08x interrupts %08x/%08x", ops.rd(kIris + kWrapperHwVersion),
                  ops.rd(kIris + kFuseMonitor), ops.rd(kIris + kCtrlStatus), ops.rd(kIris + kCorePowerStatus), ops.rd(kIris + kCoreClockConfig),
                  ops.rd(kIris + kTzCpuStatus), ops.rd(kIris + kWrapperIntrStatus), ops.rd(kIris + kWrapperIntrMask));
  }

 private:
  int fail(int step, int error, uint32_t value)
  {
    st.failedStep = step;
    st.failedValue = value;
    return error;
  }
  void warn(const char *what)
  {
    ++st.offWarnings;
    ops.hw.note("power: off: %s (goes on, as Linux does)", what);
  }
  enum Halt : uint8_t { kSkip, kHalt, kVoted };
  static bool stands(uint32_t v) { return (v & kCbcrOff) && ((v >> kCbcrNocFsmShift) & 7u) != kCbcrNocFsmOn; }
  bool clockOn(uint64_t pa, Halt halt, bool gates, const char *what, uint32_t *last)
  {
    ops.set(pa, kCbcrEnable, what);
    const uint32_t now = ops.rd(pa);
    if (halt == kSkip || (gates && (now & kCbcrHwcg))) return true;
    return ops.pollFor(pa, [](uint32_t v) { return !stands(v); }, kBranchHaltUs, 1, last);
  }
  void clockOff(uint64_t pa, Halt halt, bool gates, const char *what)
  {
    ops.clear(pa, kCbcrEnable, what);
    if (halt == kSkip || (gates && (ops.rd(pa) & kCbcrHwcg))) return;
    if (halt == kVoted) ops.hw.delayUs(kBranchVotedOffUs);
    else if (!ops.poll(pa, kCbcrOff, kCbcrOff, kBranchHaltUs, 1)) warn(what);
  }
  bool switchOn(uint32_t at, const char *what, uint32_t *last)
  {
    ops.clear(kVideoCc + at, kGdscCollapse, what);
    if (!ops.poll(kVideoCc + at + kGdscCfg, kGdscPowerUpComplete, kGdscPowerUpComplete, kGdscPollUs, 1, last)) return false;
    ops.hw.delayUs(1);
    ops.set(kVideoCc + at, kGdscRetainFf, what);
    return true;
  }
  void switchOff(uint32_t at, const char *what)
  {
    ops.set(kVideoCc + at, kGdscCollapse, what);
    if (!ops.poll(kVideoCc + at + kGdscCfg, kGdscPowerDownComplete, kGdscPowerDownComplete, kGdscPollUs, 1)) warn(what);
  }
  void pulse(uint64_t pa, const char *what)
  {
    ops.set(pa, kCbcrAres, what);
    ops.hw.delayUs(1);
    ops.clear(pa, kCbcrAres, what);
  }
  void bridge()
  {
    ops.wr(kIris + kAhbBridgeSyncReset, kBridgeSwReset | kBridgeHwResetDisable, "bridge to the core: reset");
    ops.wr(kIris + kAhbBridgeSyncReset, kBridgeHwResetDisable, "bridge to the core: reset over");
    ops.wr(kIris + kAhbBridgeSyncReset, 0, "bridge to the core: released");
  }
  bool pllRuns() { return (ops.rd(kVideoCc + kCcPll0 + kPllOpmode) & kPllRun) && (ops.rd(kVideoCc + kCcPll0) & kPllOutctrl); }
  bool pllOn(uint32_t *last)
  {
    const uint64_t p = kVideoCc + kCcPll0;
    ops.set(p, kPllResetN, "oscillator: out of reset");
    ops.wr(p + kPllOpmode, kPllRun, "oscillator: run");
    if (!ops.poll(p, kPllLockDet, kPllLockDet, kPllLockUs, 1, last)) return false;
    ops.set(p + kPllUserCtl, kPllOutMask, "oscillator: outputs on");
    ops.set(p, kPllOutctrl, "oscillator: output let through");
    return true;
  }
  void pllOff()
  {
    const uint64_t p = kVideoCc + kCcPll0;
    ops.clear(p, kPllOutctrl, "oscillator: output shut");
    ops.clear(p + kPllUserCtl, kPllOutMask, "oscillator: outputs off");
    ops.wr(p + kPllOpmode, kPllStandby, "oscillator: standby");
  }
  bool sourceTo(uint32_t config, const char *what, uint32_t *last)
  {
    const uint64_t r = kVideoCc + kCcMvs0Rcg;
    ops.set(r, kRcgRootEn, "clock source: held on");
    bool ok = ops.poll(r, kRcgRootOff, 0, kRcgUpdateUs, 1, last);
    if (ok) {
      ops.update(r + 4, kRcgCfgMask, config, what);
      ops.set(r, kRcgUpdate, "clock source: take it");
      ok = ops.poll(r, kRcgUpdate, 0, kRcgUpdateUs, 1, last);
    }
    ops.clear(r, kRcgRootEn, "clock source: let go");
    return ok;
  }

  int steps()
  {
    uint32_t last = 0;
    st = PowerState{};
    ops.hw.stage(kStepRails, "the unit's supply, and its way to memory");
    if (!ops.hw.supply(true)) return fail(kStepRails, kErrRpmh, 0);
    st.supply = true;
    if (!ops.hw.way()) ops.hw.note("power: the voter for the way to memory was not reached: as the firmware left it");
    ops.hw.stage(kStepGcc, "the bus and crystal clocks of the chip's clock block");
    const struct { uint32_t at; bool *mine; const char *what; } chip[] = {{kGccVideoAhb, &st.gccAhb, "bus clock"}, {kGccVideoXo, &st.gccXo, "crystal clock"}};
    for (const auto &c : chip) {
      const uint32_t v = ops.rd(kGcc + c.at);
      if (v == 0xffffffffu) return fail(kStepGcc, kErrGcc, v);
      if (!(v & kCbcrEnable)) *c.mine = true;
      if (!clockOn(kGcc + c.at, kHalt, false, c.what, &last)) return fail(kStepGcc, kErrGcc, last);
    }
    ops.hw.stage(kStepCcInit, "the video clock block set up");
    if (ops.rd(kVideoCc + kCcMvs0cGdsc) == 0xffffffffu) return fail(kStepCcInit, kErrReadout, 0xffffffffu);
    st.configured = true;
    const uint64_t p = kVideoCc + kCcPll0;
    if (!pllRuns()) {
      ops.wr(p + kPllL, surfaceVideo::kPllL | kPllCalL, "oscillator: 720 MHz");
      ops.wr(p + kPllAlpha, surfaceVideo::kPllAlpha, "oscillator: 720 MHz, the fraction");
      ops.wr(p + kPllConfigCtl, surfaceVideo::kPllConfig, "oscillator: its set-up");
      ops.wr(p + kPllConfigCtlU, surfaceVideo::kPllConfigHigh, "oscillator: its set-up");
      ops.wr(p + kPllConfigCtlU1, surfaceVideo::kPllConfigHigh1, "oscillator: its set-up");
      ops.wr(p + kPllUserCtl, surfaceVideo::kPllUser, "oscillator: its outputs");
      ops.wr(p + kPllUserCtlU, surfaceVideo::kPllUserHigh, "oscillator: its outputs");
      ops.clear(p, kPllOutctrl, "oscillator: output shut");
      ops.wr(p + kPllOpmode, kPllStandby, "oscillator: standby");
      ops.set(p, kPllResetN, "oscillator: out of reset");
    }
    const uint32_t always[] = {surfaceVideo::kClockBus, surfaceVideo::kClockSleep, surfaceVideo::kClockCrystal};
    for (unsigned i = 0; i < 3; ++i)                        // the bus clock is not off, though not asked for here: it is left alone
      if (stands(ops.rd(kVideoCc + always[i]))) {
        st.own[i] = true;
        ops.set(kVideoCc + always[i], kCbcrEnable, "clock block: one of its own clocks");
      }
    ops.set(kVideoCc + surfaceVideo::kProbeBit0, 1, "clock block: as Linux sets it up");
    const uint32_t switches[] = {kCcMvs0cGdsc, kCcMvs0Gdsc};
    for (const uint32_t g : switches) ops.update(kVideoCc + g, kGdscHwControl | kGdscSwOverride | kGdscWaitMask, kGdscWaits, "power switch: its waits");

    ops.hw.stage(kStepCtrlGdsc, "the controller's power");
    st.controller = true;                                   // from the first write on it is switched off again
    if (!switchOn(kCcMvs0cGdsc, "controller power", &last)) return fail(kStepCtrlGdsc, kErrGdsc, last);
    ops.hw.stage(kStepCtrlClocks, "the oscillator and the controller's clocks");
    clockOn(kGcc + kGccVideoAxi1, kSkip, true, "controller's way to memory", &last);
    st.memory = true;
    st.pll = true;
    if (!pllRuns()) {
      if (ops.rd(p) & kPllPcalNotDone) {                    // once on and off for its own calibration
        if (!pllOn(&last)) return fail(kStepCtrlClocks, kErrPll, last);
        pllOff();
      }
      if (!pllOn(&last)) return fail(kStepCtrlClocks, kErrPll, last);
    }
    const uint32_t l = ops.rd(p + kPllL) & kPllLValMask, alpha = ops.rd(p + kPllAlpha) & 0xffffu;
    if (l != surfaceVideo::kPllL || alpha != surfaceVideo::kPllAlpha) return fail(kStepCtrlClocks, kErrPll, l << 16 | alpha);   // found running at another speed
    st.source = true;
    if (!sourceTo(kMvs0Cfg720, "clock source: the oscillator", &last)) return fail(kStepCtrlClocks, kErrRcg, last);
    const uint32_t divider = ops.rd(kVideoCc + kCcMvs0Div) & 0xfu;
    if (divider != kMvs0DivFor240) return fail(kStepCtrlClocks, kErrDivider, divider);
    st.controlFree = true;
    if (!clockOn(kVideoCc + kCcMvs0cFreerun, kHalt, false, "controller's free clock", &last)) return fail(kStepCtrlClocks, kErrBranch, last);
    st.control = true;
    if (!clockOn(kVideoCc + kCcMvs0cClk, kHalt, false, "controller's clock", &last)) return fail(kStepCtrlClocks, kErrBranch, last);

    ops.hw.stage(kStepCodecGdsc, "the core's power");
    st.core = true;
    if (!switchOn(kCcMvs0Gdsc, "core power", &last)) return fail(kStepCodecGdsc, kErrGdsc, last);
    ops.hw.stage(kStepCodecClocks, "the core's clocks");
    clockOn(kGcc + kGccVideoAxi0, kSkip, true, "core's way to memory", &last);
    st.memory0 = true;
    st.coreFree = true;
    if (!clockOn(kVideoCc + kCcMvs0Freerun, kHalt, false, "core's free clock", &last)) return fail(kStepCodecClocks, kErrBranch, last);
    st.coreClock = true;
    if (!clockOn(kVideoCc + kCcMvs0Clk, kVoted, true, "core's clock", &last)) return fail(kStepCodecClocks, kErrBranch, last);
    ops.hw.stage(kStepPreset, "the unit itself: its core clock let run");
    ops.wr(kIris + kCoreClockConfig, 0, "core clock: runs");
    return kOk;
  }

  // Asks a part of the unit's own network to be quiet until it says so. busy: it refused or was still at work.
  bool quiet(uint32_t request, uint32_t status, uint32_t eachUs, const char *what)
  {
    uint32_t v = 0;
    for (unsigned n = 0; n < kLpiRetries; ++n) {
      ops.wr(kIris + request, kLpiReq, what);
      ops.hw.delayUs(eachUs);
      v = ops.rd(kIris + status);
      if ((v & kLpiDone) || !(v & (kLpiDeny | kLpiActive))) break;
      ops.wr(kIris + request, 0, what);
      ops.hw.delayUs(eachUs);
    }
    const bool done = ops.poll(kIris + status, kLpiDone, kLpiDone, kLpiPollUs, kLpiStepUs);
    if (!done) warn(what);
    ops.wr(kIris + request, 0, what);                       // also after a failure: a request left standing spoils the next start
    return done;
  }
  void coreOff()
  {
    if (coreReadable() && (ops.rd(kIris + kCorePowerStatus) & kCorePowered)) {
      if (ops.rd(kIris + kCoreClockConfig)) ops.wr(kIris + kCoreClockConfig, 0, "core clock: runs");
      bool idle = true;
      for (unsigned i = 0; i < kVppPipes && idle; ++i) idle = ops.poll(kIris + kVcodecIdleStatus + 4 * i, kVcodecIdle, kVcodecIdle, kIdlePollUs, kIdleStepUs);
      if (!idle) warn("a part of the core is not idle");
      else if (quiet(kAonNocLpiCtl, kAonNocLpiStatus, kLpiRetryUsCodec, "the core's network") && !st.pasUnloaded) bridge();
    }
    if (st.hardware) {
      ops.clear(kVideoCc + kCcMvs0Gdsc, kGdscHwControl, "core power: switched from here again");
      ops.hw.delayUs(1);
      if (!ops.poll(kVideoCc + kCcMvs0Gdsc + kGdscCfg, kGdscPowerUpComplete, kGdscPowerUpComplete, kGdscPollUs, 1)) warn("core power not up after the firmware had it");
      st.hardware = false;
    }
    if (st.coreClock) clockOff(kVideoCc + kCcMvs0Clk, kVoted, true, "core's clock");
    if (st.coreFree) clockOff(kVideoCc + kCcMvs0Freerun, kHalt, false, "core's free clock");
    if (st.memory0) clockOff(kGcc + kGccVideoAxi0, kSkip, true, "core's way to memory");
    if (st.core) switchOff(kCcMvs0Gdsc, "core power");
    st.coreClock = st.coreFree = st.memory0 = st.core = false;
  }
  void controllerOff()
  {
    if (controllerReadable()) {
      ops.wr(kIris + kX2Rpmh, kX2RpmhMaskAll, "the firmware's power requests: shut out");
      ops.wr(kIris + kCpuNocLpiCtl, kLpiReq, "the processor's network");
      const bool done = ops.poll(kIris + kCpuNocLpiStatus, kLpiDone, kLpiDone, kLpiPollUs, kLpiStepUs);
      if (!done) warn("the processor's network");
      ops.wr(kIris + kCpuNocLpiCtl, 0, "the processor's network");
      if (done && quiet(kAonVideoCtlNocLpiCtl, kAonVideoCtlNocLpiStatus, kLpiRetryUsCtl, "the controller's network")) {
        ops.wr(kIris + kDebugBridgeLpiCtl, 0, "debug bridge");
        ops.poll(kIris + kDebugBridgeLpiStatus, ~0u, 0, kLpiPollUs, kLpiStepUs);     // Linux does not look at the outcome either
      }
    }
    if (st.control) clockOff(kVideoCc + kCcMvs0cClk, kHalt, false, "controller's clock");
    if (st.controlFree) clockOff(kVideoCc + kCcMvs0cFreerun, kHalt, false, "controller's free clock");
    if (st.source && !sourceTo(kRcgCfgXo, "clock source: the crystal", nullptr)) warn("clock source not on the crystal");
    if (st.pll) pllOff();
    if (st.memory) clockOff(kGcc + kGccVideoAxi1, kSkip, true, "controller's way to memory");
    if (st.controller) {
      switchOff(kCcMvs0cGdsc, "controller power");
      pulse(kGcc + kGccVideoAxi1, "reset: controller's way to memory");
      pulse(kGcc + kGccVideoAxi0, "reset: core's way to memory");
      pulse(kVideoCc + kCcMvs0cFreerun, "reset: controller");
      pulse(kVideoCc + kCcMvs0Freerun, "reset: core");
    }
    st.control = st.controlFree = st.source = st.pll = st.memory = st.controller = false;
  }
};

}  // namespace sm8750video
