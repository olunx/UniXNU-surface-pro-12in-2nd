// SPDX-License-Identifier: MIT
// SuperSpeed on the USB-C ports of the Surface Pro 12-inch 2nd Edition. At hand-off both controllers run on USB 2 only: the root hub's
// SuperSpeed port waits for a receiver it never sees. This sets up the QMP combo PHY that drives the fast lanes.
//
// Addresses, clocks, resets and power domains: Linux glymur.dtsi (usb_0_qmpphy, usb_1_qmpphy), gcc-glymur.c, tcsrcc-glymur.c. The order
// of the steps: qmp_combo_com_init and qmp_combo_usb_power_on of phy-qcom-qmp-combo.c in its USB3-only mode, and
// dwc3_qcom_select_utmi_clk of dwc3-qcom.c. Register values: SurfaceUsb3Tables.h, generated from the same driver. The supplies are those
// the machine's own power table (ACPI PEP0, URS0.USB0 and URS1.USB1 in D0) asks for, at its voltages.
#include "SurfaceUsb3.h"
#include "SurfaceRails.h"
#include "SurfaceUsb3Tables.h"
#include "SurfaceDpTables.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>

extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern "C" uint64_t xhci_now_us(void);

namespace {
struct Port {
    uint64_t controller, phy;
    uint32_t domain, reset, resetCommon, aux, comAux, pipe, pipeSource, pipeRouter, reference;    // GCC offsets; reference: TCSR, 0 none
};
constexpr Port kPorts[] = {
    {0x0a600000, 0x00fd5000, 0xdb024, 0xdb000, 0xdb004, 0x3f080, 0x3f084, 0x3f088, 0x3f08c, 0x2b0b8, 0},
    {0x0a800000, 0x00fde000, 0x2c024, 0x2c000, 0x2c004, 0xe2070, 0xe2074, 0xe2078, 0xe207c, 0x2d0c4, 0x44},
};
constexpr unsigned kPortCount = sizeof(kPorts) / sizeof(kPorts[0]);
constexpr uint64_t kGcc = 0x00100000, kGccBytes = 0x1f9000, kTcsr = 0x01fd5000;

// The PHY's common block, and its PCS block.
constexpr uint32_t kMode = 0x00, kSoftReset = 0x04, kPowerDown = 0x08, kSwi = 0x0c, kTypeC = 0x10, kResetOverride = 0x1c;
constexpr uint32_t kUsb3Mode = 1u << 0, kPortSelect = 1u << 0, kPortSelectMux = 1u << 1;
constexpr uint32_t kDpReset = 3u << 0, kUsb3Reset = 3u << 2, kUsb4Reset = 3u << 4;
constexpr uint32_t kUsb3AonToggle = 0x08, kDpAonToggle = 0x10;
constexpr uint32_t kPcsReset = 0x00, kPcsStatus = 0x14, kPcsPower = 0x40, kPcsStart = 0x44, kPhyStatus = 1u << 6;
// The controller: DWC3 globals and Qualcomm's wrapper behind them.
constexpr uint32_t kGlobals = 0xc000, kPipeControl = 0xc2c0, kLinkDebug = 0xc164, kGlobalControl = 0xc110, kGlobalStatus = 0xc118;
constexpr uint32_t kWrapper = 0xf8000, kGeneral = 0xf8808;
constexpr uint32_t kPipeSuspend = 1u << 17, kPipeUxExit = 1u << 27;
constexpr uint32_t kUtmiSelect = 1u << 0, kStatusBySoftware = 1u << 3, kPipeClockOff = 1u << 8;

struct Window {
    IOMemoryMap *map = nullptr;
    uintptr_t base = 0;
    bool open(uint64_t physical, uint64_t bytes) {
        if (map) return true;
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        base = map ? map->getVirtualAddress() : 0;
        return map != nullptr;
    }
    uint32_t read(uint32_t at) const { return *reinterpret_cast<volatile uint32_t *>(base + at); }
    void write(uint32_t at, uint32_t value) const { *reinterpret_cast<volatile uint32_t *>(base + at) = value; }
    // Read back, as Linux does, so that a write has arrived before the next step.
    void change(uint32_t at, uint32_t clear, uint32_t set) const { write(at, (read(at) & ~clear) | set); read(at); }
    bool probe(uint32_t at, uint32_t *value) const {
        uint64_t esr = 0;
        return yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(base + at), value, &esr);
    }
};
Window gGcc, gTcsr, gPhy[kPortCount], gGlobals[kPortCount], gWrapper[kPortCount];
// A port's PHY is DisplayPort's alone while a display takes all four lanes (surface_usb3_dp_take to surface_usb3_dp_off): USB 3 on it
// is refused meanwhile, so that the USB side's next try does not reset the PHY under a picture. The two sides run on threads of their
// own; every sequence on a PHY is done under this lock.
bool gDpHolds[kPortCount];
IOLock *gPhyLock;
struct Held {
    Held() {
        if (!gPhyLock) {
            IOLock *made = IOLockAlloc(), *none = nullptr;      // two threads may come here at once: one lock stays
            if (made && !__atomic_compare_exchange_n(&gPhyLock, &none, made, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) IOLockFree(made);
        }
        if (gPhyLock) IOLockLock(gPhyLock);
    }
    ~Held() { if (gPhyLock) IOLockUnlock(gPhyLock); }
};

bool openPort(unsigned index)
{
    return index < kPortCount && gGcc.open(kGcc, kGccBytes) && gTcsr.open(kTcsr, 0x1000) && gPhy[index].open(kPorts[index].phy, 0x8000) &&
           gGlobals[index].open(kPorts[index].controller + kGlobals, 0x1000) && gWrapper[index].open(kPorts[index].controller + kWrapper, 0x1000);
}

bool powered(unsigned index)
{
    // Domain on (bit 31), and both clocks of the PHY's registers and state machines running (bit 31 clear).
    const Port &p = kPorts[index];
    return (gGcc.read(p.domain) >> 31) && !(gGcc.read(p.aux) >> 31) && !(gGcc.read(p.comAux) >> 31);
}

bool waitFor(const Window &window, uint32_t at, uint32_t mask, uint32_t want, unsigned microseconds)
{
    const uint64_t deadline = xhci_now_us() + microseconds;
    for (;;) {
        if ((window.read(at) & mask) == want) return true;
        if (xhci_now_us() >= deadline) return false;
        IODelay(10);
    }
}

void configure(const Window &phy, uint32_t block, const SurfaceUsb3Reg *list, unsigned count)
{
    for (unsigned n = 0; n < count; ++n) phy.write(block + list[n].offset, list[n].value);
}

// The controller needs a clock on its SuperSpeed side at all times. While the PHY's is not there, it takes the USB 2 one.
void clockFromUtmi(unsigned index, bool utmi)
{
    const Window &w = gWrapper[index];
    const uint32_t at = kGeneral - kWrapper;
    w.change(at, 0, kPipeClockOff);
    IODelay(200);
    if (utmi) w.change(at, 0, kUtmiSelect | kStatusBySoftware);
    else w.change(at, kUtmiSelect | kStatusBySoftware, 0);
    IODelay(200);
    w.change(at, kPipeClockOff, 0);
}
}

extern "C" unsigned surface_usb3_wanted(void)
{
    unsigned value = 0;
    return PE_parse_boot_argn("surface-usb3", &value, sizeof(value)) ? value & 3u : 0;
}

extern "C" unsigned surface_usb3_plug_seconds(void)
{
    unsigned value = 0;
    if (!PE_parse_boot_argn("surface-usb3plug", &value, sizeof(value))) return 0;
    return value > 120 ? 120 : value;
}

extern "C" void surface_usb3_describe(unsigned index, const char *when)
{
    if (!openPort(index)) {
        IOLog("Surface USB3: port %u: registers cannot be mapped\n", index);
        return;
    }
    const Port &p = kPorts[index];
    IOLog("Surface USB3: port %u %s: domain=%x reset=%x/%x aux=%x com=%x pipe=%x source=%x router=%x ref=%x\n", index, when,
          gGcc.read(p.domain), gGcc.read(p.reset), gGcc.read(p.resetCommon), gGcc.read(p.aux), gGcc.read(p.comAux), gGcc.read(p.pipe),
          gGcc.read(p.pipeSource), gGcc.read(p.pipeRouter), p.reference ? gTcsr.read(p.reference) : 0);
    uint32_t pipe = 0, link = 0, control = 0, status = 0, general = 0;
    gGlobals[index].probe(kPipeControl - kGlobals, &pipe);
    gGlobals[index].probe(kLinkDebug - kGlobals, &link);
    gGlobals[index].probe(kGlobalControl - kGlobals, &control);
    gGlobals[index].probe(kGlobalStatus - kGlobals, &status);
    gWrapper[index].probe(kGeneral - kWrapper, &general);
    IOLog("Surface USB3: port %u %s: pipectl=%x ltssm=%x gctl=%x gsts=%x general=%x\n", index, when, pipe, link, control, status, general);
    if (!powered(index)) {
        IOLog("Surface USB3: port %u %s: the lane PHY is not powered or not clocked, not read\n", index, when);
        return;
    }
    uint32_t com[8] = {}, pcs[4] = {}, aon[5] = {};
    const Window &phy = gPhy[index];
    bool ok = true;
    for (unsigned n = 0; n < 8; ++n) ok = ok && phy.probe(kUsb3BlockCom + 4 * n, &com[n]);
    for (unsigned n = 0; n < 5; ++n) ok = ok && phy.probe(kUsb3BlockUsb3PcsAon + 4 * n, &aon[n]);
    const uint32_t at[4] = {kPcsReset, kPcsStatus, kPcsPower, kPcsStart};
    for (unsigned n = 0; n < 4; ++n) ok = ok && phy.probe(kUsb3BlockUsb3Pcs + at[n], &pcs[n]);
    IOLog("Surface USB3: port %u %s: phy ok=%u mode=%x swreset=%x power=%x swi=%x typec=%x/%x override=%x aon=%x,%x,%x,%x,%x "
          "pcs reset=%x status=%x power=%x start=%x\n", index, when, unsigned(ok), com[0], com[1], com[2], com[3], com[4], com[5], com[7],
          aon[0], aon[1], aon[2], aon[3], aon[4], pcs[0], pcs[1], pcs[2], pcs[3]);
}

extern "C" unsigned surface_usb3_orientation(unsigned index)
{
    uint32_t typec = 0;
    if (!openPort(index) || !powered(index) || !gPhy[index].probe(kUsb3BlockCom + kTypeC, &typec)) return 0;
    return (typec & kPortSelectMux) && (typec & kPortSelect) ? 1 : 0;
}

static void stopHeld(unsigned index)                                // under the lock
{
    const Port &p = kPorts[index];
    clockFromUtmi(index, true);
    gGcc.change(p.pipeSource, 3u, 2u);
    if (!powered(index)) return;
    const Window &phy = gPhy[index];
    phy.change(kUsb3BlockUsb3Pcs + kPcsReset, 0, 1u);
    phy.change(kUsb3BlockUsb3Pcs + kPcsStart, 3u, 0);
    phy.change(kUsb3BlockUsb3Pcs + kPcsPower, 1u, 0);
}

extern "C" void surface_usb3_stop(unsigned index)
{
    if (!openPort(index)) return;
    Held held;
    if (gDpHolds[index]) return;                                    // the controller is on its USB 2 clock already, and the PHY is not USB's now
    stopHeld(index);
}

// Boot 35 left them as the firmware had them, and the lanes started but saw no device. The bias of the lane drivers (L2F) is among them.
static void powerUp(unsigned index)
{
    static bool asked[kPortCount];
    if (asked[index]) return;
    asked[index] = true;
    const int bias = surface_rail_on("L2F_E0", 936), pll = surface_rail_on("L4H_E0", 1200);
    const int lanes = index ? surface_rail_on("L1H_E0", 936) : surface_rail_on("L3F_E0", 912), reference = surface_rail_on("C6A_E0", 0);
    IOLog("Surface USB3: port %u supplies: bias=%d pll=%d lanes=%d reference clock=%d\n", index, bias, pll, lanes, reference);
}

extern "C" int surface_usb3_start(unsigned index, unsigned reversed)
{
    if (!openPort(index)) return 1;
    Held held;
    if (gDpHolds[index]) return 9;                                  // a display has all four lanes
    powerUp(index);
    const Port &p = kPorts[index];
    const Window &phy = gPhy[index];
    clockFromUtmi(index, true);
    gGcc.change(p.pipeSource, 3u, 2u);                              // the pipe clock from the crystal until the PHY makes its own

    if (!(gGcc.read(p.domain) >> 31)) {
        gGcc.change(p.domain, 1u, 0);
        if (!waitFor(gGcc, p.domain + 4, 1u << 16, 1u << 16, 2000)) return 2;
        IODelay(1);
        gGcc.change(p.domain, 0, 1u << 11);                         // keep the registers when the domain sleeps
    }
    if (p.reference) gTcsr.change(p.reference, 0, 1u);

    gGcc.change(p.reset, 0, 1u);
    gGcc.change(p.resetCommon, 0, 1u);
    IODelay(20);
    gGcc.change(p.reset, 1u, 0);
    gGcc.change(p.resetCommon, 1u, 0);
    IODelay(20);

    gGcc.change(p.aux, 0, 1u);
    gGcc.change(p.comAux, 0, 1u);
    if (!waitFor(gGcc, p.aux, 1u << 31, 0, 1000) || !waitFor(gGcc, p.comAux, 1u << 31, 0, 1000)) return 3;
    gGcc.change(p.pipe, 0, 1u);
    uint32_t value = 0;
    if (!phy.probe(kUsb3BlockCom + kPowerDown, &value)) return 4;   // the first access, guarded

    phy.change(kUsb3BlockCom + kPowerDown, 0, 1u);                  // active low: powered up
    phy.change(kUsb3BlockCom + kResetOverride, 0, kDpReset | kUsb3Reset | kUsb4Reset);
    phy.change(kUsb3BlockUsb3PcsAon + kUsb3AonToggle, 1u, 0);
    phy.change(kUsb3BlockUsb3PcsAon + kDpAonToggle, 1u, 0);
    phy.write(kUsb3BlockCom + kTypeC, kPortSelectMux | (reversed ? kPortSelect : 0));
    phy.write(kUsb3BlockCom + kMode, kUsb3Mode);
    phy.change(kUsb3BlockCom + kResetOverride, kUsb3Reset, 0);
    phy.change(kUsb3BlockCom + kSwi, 3u, 0);
    phy.change(kUsb3BlockCom + kSoftReset, 1u, 0);
    phy.change(kUsb3BlockUsb3Pcs + kPcsPower, 0, 1u);

    configure(phy, kUsb3BlockUsb3Serdes, kUsb3Serdes, sizeof(kUsb3Serdes) / sizeof(kUsb3Serdes[0]));
    configure(phy, kUsb3BlockTxa, kUsb3Lane, sizeof(kUsb3Lane) / sizeof(kUsb3Lane[0]));
    configure(phy, kUsb3BlockTxb, kUsb3Lane, sizeof(kUsb3Lane) / sizeof(kUsb3Lane[0]));
    configure(phy, kUsb3BlockUsb3Pcs, kUsb3Pcs, sizeof(kUsb3Pcs) / sizeof(kUsb3Pcs[0]));
    configure(phy, kUsb3BlockUsb3PcsMisc, kUsb3PcsMisc, sizeof(kUsb3PcsMisc) / sizeof(kUsb3PcsMisc[0]));
    configure(phy, kUsb3BlockUsb3PcsUsb, kUsb3PcsUsb, sizeof(kUsb3PcsUsb) / sizeof(kUsb3PcsUsb[0]));
    phy.change(kUsb3BlockUsb3Pcs + kPcsReset, 1u, 0);
    phy.change(kUsb3BlockUsb3Pcs + kPcsStart, 0, 3u);
    if (!waitFor(phy, kUsb3BlockUsb3Pcs + kPcsStatus, kPhyStatus, 0, 20000)) {
        surface_usb3_describe(index, "not ready");
        stopHeld(index);
        return 5;
    }
    gGcc.change(p.pipeRouter, 3u, 0);                               // USB 3, not the USB 4 router
    gGcc.change(p.pipeSource, 3u, 0);                               // the PHY's own pipe clock
    clockFromUtmi(index, false);
    // dwc3_ss_phy_setup: no suspend of the PHY while the link comes up.
    gGlobals[index].change(kPipeControl - kGlobals, kPipeSuspend | kPipeUxExit, 0);
    return 0;
}

// ---- The DisplayPort side (branch optim, 2026-12-24; SurfaceDp.cpp is the caller) ---------------------------------------------------
namespace {
constexpr uint32_t kDpMode = 1u << 1;
}

extern "C" void surface_usb3_dp_describe(unsigned index, const char *when)
{
    if (!openPort(index) || !powered(index)) {
        IOLog("Surface DP: port %u %s: the PHY is not powered or not clocked, not read (domain=%x aux=%x com=%x)\n", index, when,
              index < kPortCount && gGcc.map ? gGcc.read(kPorts[index].domain) : 0, index < kPortCount && gGcc.map ? gGcc.read(kPorts[index].aux) : 0,
              index < kPortCount && gGcc.map ? gGcc.read(kPorts[index].comAux) : 0);
        return;
    }
    const Window &phy = gPhy[index];
    uint32_t com[4] = {}, own[8] = {}, pll[5] = {}, toggle = 0;
    bool ok = phy.probe(kUsb3BlockCom + kMode, &com[0]) && phy.probe(kUsb3BlockCom + kPowerDown, &com[1]) && phy.probe(kUsb3BlockCom + kTypeC, &com[2]) &&
              phy.probe(kUsb3BlockCom + kResetOverride, &com[3]) && phy.probe(kUsb3BlockUsb3PcsAon + kDpAonToggle, &toggle);
    const uint32_t at[8] = {kDpPhyPdCtl, 0x1c, 0x20, 0x24, 0x28, 0x54, 0xe0, kDpPhyStatus};     // power, mode, the first three side-channel settings, its mask and status, ready
    for (unsigned n = 0; ok && n < 8; ++n) ok = phy.probe(kDpBlockPhy + at[n], &own[n]);
    ok = ok && phy.probe(kDpBlockSerdes + 0xdc, &pll[0]) && phy.probe(kDpBlockSerdes + kDpSerdesCmnStatus, &pll[1]) && phy.probe(kDpBlockSerdes + kDpSerdesCReady, &pll[2]) &&
         phy.probe(kDpBlockSerdes + kDpSerdesCmnStatusOther, &pll[3]) && phy.probe(kDpBlockSerdes + kDpSerdesCReadyOther, &pll[4]);
    IOLog("Surface DP: port %u %s: phy ok=%u mode=%x power=%x typec=%x override=%x toggle=%x; dp power=%x mode=%x aux=%x,%x,%x mask=%x status=%x ready=%x; "
          "pll bias=%x status=%x ready=%x, at the other place status=%x ready=%x\n", index, when, unsigned(ok), com[0], com[1], com[2], com[3], toggle, own[0], own[1], own[2], own[3],
          own[4], own[5], own[6], own[7], pll[0], pll[1], pll[2], pll[3], pll[4]);
}

extern "C" int surface_usb3_dp_aux(unsigned index, unsigned reversed, unsigned lanes, unsigned *cold)
{
    if (!openPort(index)) return 1;
    Held held;
    powerUp(index);
    const Port &p = kPorts[index];
    const Window &phy = gPhy[index];
    uint32_t value = 0;
    *cold = !powered(index) || !phy.probe(kUsb3BlockCom + kPowerDown, &value) || !(value & 1u);
    if (*cold) {
        if (!(gGcc.read(p.domain) >> 31)) {
            gGcc.change(p.domain, 1u, 0);
            if (!waitFor(gGcc, p.domain + 4, 1u << 16, 1u << 16, 2000)) return 2;
            IODelay(1);
            gGcc.change(p.domain, 0, 1u << 11);
        }
        if (p.reference) gTcsr.change(p.reference, 0, 1u);
        gGcc.change(p.reset, 0, 1u);
        gGcc.change(p.resetCommon, 0, 1u);
        IODelay(20);
        gGcc.change(p.reset, 1u, 0);
        gGcc.change(p.resetCommon, 1u, 0);
        IODelay(20);
        gGcc.change(p.aux, 0, 1u);
        gGcc.change(p.comAux, 0, 1u);
        if (!waitFor(gGcc, p.aux, 1u << 31, 0, 1000) || !waitFor(gGcc, p.comAux, 1u << 31, 0, 1000)) return 3;
        if (!phy.probe(kUsb3BlockCom + kPowerDown, &value)) return 4;
        phy.change(kUsb3BlockCom + kPowerDown, 0, 1u);
        phy.change(kUsb3BlockCom + kResetOverride, 0, kDpReset | kUsb3Reset | kUsb4Reset);
        phy.change(kUsb3BlockUsb3PcsAon + kUsb3AonToggle, 1u, 0);
        phy.change(kUsb3BlockUsb3PcsAon + kDpAonToggle, 1u, 0);
        phy.write(kUsb3BlockCom + kTypeC, kPortSelectMux | (reversed ? kPortSelect : 0));
        phy.write(kUsb3BlockCom + kMode, lanes == 2 ? kUsb3Mode | kDpMode : kDpMode);
        phy.change(kUsb3BlockCom + kResetOverride, kDpReset, 0);
        phy.change(kUsb3BlockCom + kSwi, 3u, 0);
        phy.change(kUsb3BlockCom + kSoftReset, 1u, 0);
    } else {
        phy.change(kUsb3BlockUsb3PcsAon + kDpAonToggle, 1u, 0);
        phy.change(kUsb3BlockCom + kMode, 0, kDpMode);
        phy.change(kUsb3BlockCom + kResetOverride, kDpReset, 0);
    }
    for (const SurfaceDpStep &step : kDpAuxInit) phy.write((step.block ? kDpBlockSerdes : kDpBlockPhy) + step.offset, step.value);
    phy.read(kDpBlockPhy + kDpPhyPdCtl);
    return 0;
}

extern "C" void surface_usb3_dp_off(unsigned index)
{
    if (!openPort(index)) return;
    Held held;
    gDpHolds[index] = false;                                // USB 3 may have the lanes again; its next start sets the PHY up from reset
    if (!powered(index)) return;
    uint32_t value = 0;
    if (!gPhy[index].probe(kDpBlockPhy + kDpPhyPdCtl, &value)) return;
    gPhy[index].write(kDpBlockPhy + kDpPhyPdCtl, 0x02);     // all of it down but the wake circuit, as Linux's qmp_combo_dp_power_off leaves it
}

// ---- The lanes (stage 3 of SurfaceDp.cpp, 2026-12-31) ---------------------------------------------------------------------------------
// The order and the values are Linux's for this SoC (qmp_combo_dp_power_on with qmp_v4_configure_dp_tx, qmp_v8_configure_dp_phy and
// qmp_v8_configure_dp_clocks), as lists of steps in SurfaceDpTables.h; nothing of them is written out here.
extern "C" void surface_usb3_dp_take(unsigned index)
{
    if (!openPort(index)) return;
    Held held;
    if (gDpHolds[index]) return;
    gDpHolds[index] = true;
    const Port &p = kPorts[index];
    // As surface_usb3_stop: the controller's SuperSpeed side on the USB 2 clock, the pipe clock from the crystal. Then the PHY is
    // powered down, so that surface_usb3_dp_aux finds it off and sets it up from reset for DisplayPort alone: a change of what the
    // lanes carry is a new start of the whole PHY in Linux too (qmp_combo_typec_mux_set).
    clockFromUtmi(index, true);
    gGcc.change(p.pipeSource, 3u, 2u);
    uint32_t value = 0;
    if (powered(index) && gPhy[index].probe(kUsb3BlockCom + kPowerDown, &value)) gPhy[index].change(kUsb3BlockCom + kPowerDown, 1u, 0);
}

namespace {
constexpr uint32_t kDpBlocks[4] = {kDpBlockPhy, kDpBlockSerdes, kDpBlockTxa, kDpBlockTxb};
struct DpLanes { unsigned reversed, lanes, rate, width; int *missed; unsigned told; };      // told: the way round the DisplayPort block is given

// The PLL's two status registers lie at one of two places (SurfaceDpTables.h tells why it cannot be said which): a status bit counts
// as there when either place shows it. At the first place sits, in the other register set, a setting the PLL's own table writes 1
// to: so the "ready" bit is no evidence by itself, and the bits that are (frequency found, locked) are logged from both places.
uint32_t dpOther(uint32_t block, uint32_t offset)
{
    if (block != kDpBlockSerdes) return 0;
    return offset == kDpSerdesCReady ? kDpSerdesCReadyOther : offset == kDpSerdesCmnStatus ? kDpSerdesCmnStatusOther : 0;
}

int dpLevels(const Window &phy, unsigned rate, unsigned swing, unsigned emphasis)
{
    if (swing > 3 || emphasis > 3) return -1;
    const uint8_t level = rate <= 270 ? kDpSwingLow[swing][emphasis] : kDpSwingHigh[swing][emphasis];
    const uint8_t post = rate <= 270 ? kDpPreLow[swing][emphasis] : kDpPreHigh[swing][emphasis];
    if (level == 0xff && post == 0xff) return -1;                   // a pair the PHY has no setting for
    const uint32_t pairs[2] = {kDpBlockTxa, kDpBlockTxb};
    for (const uint32_t block : pairs) {
        phy.write(block + kDpTxDrvLvl, level | kDpLevelFromRegister);
        phy.write(block + kDpTxEmpPost1, post | kDpLevelFromRegister);
    }
    return 0;
}

// Runs the list to its end. A wait that ran out is noted in *d.missed, the first one only, as 100 * (which list) + the step's number
// from 1, and the list goes on: whether the PLL's clock really runs is seen by the caller, when the display clock block takes it
// as a source or does not, and a status register looked for at the wrong place must not end the try before that.
template <unsigned N> void dpRun(const Window &phy, const SurfaceDpLaneStep (&list)[N], const DpLanes &d, int which)
{
    for (unsigned n = 0; n < N; ++n) {
        const SurfaceDpLaneStep &step = list[n];
        const uint32_t at = kDpBlocks[step.block & 3u] + step.offset;
        switch (step.kind) {
        case kDpStepWrite: phy.write(at, step.value); break;
        case kDpStepWait: {
            const uint32_t other = dpOther(kDpBlocks[step.block & 3u], step.offset);
            bool there = false;
            for (unsigned waited = 0; !there && waited <= 10000; waited += 10) {
                there = (phy.read(at) & step.value) == step.value || (other && (phy.read(kDpBlockSerdes + other) & step.value) == step.value);
                if (!there) IODelay(10);
            }
            if (!there && !*d.missed) *d.missed = which * 100 + static_cast<int>(n) + 1;
            break;
        }
        case kDpStepPause: IODelay(step.value); break;
        case kDpStepMode:
            phy.write(kDpBlockPhy + kDpPhyPdCtl, kDpPdCtlBase | (d.lanes == 4 || d.reversed ? kDpPdCtlLanes01 : 0) | (d.lanes == 4 || !d.reversed ? kDpPdCtlLanes23 : 0));
            phy.write(kDpBlockPhy + kDpPhyMode, d.told ? kDpModeReversed : kDpModeNormal);
            break;
        case kDpStepClocks: dpRun(phy, kDpClocks, d, 9); break;
        case kDpStepVcoDiv:
            for (const auto &r : kDpRates) if (r.rate == d.rate) phy.write(kDpBlockPhy + kDpPhyVcoDiv, r.vco_div);
            break;
        case kDpStepEnables: {
            const uint8_t *e = kDpLaneEnable[d.width][d.reversed ? 1 : 0];
            phy.write(kDpBlockTxa + kDpTxHighZ, e[0]);
            phy.write(kDpBlockTxa + kDpTxBiasEn, e[1]);
            phy.write(kDpBlockTxb + kDpTxHighZ, e[2]);
            phy.write(kDpBlockTxb + kDpTxBiasEn, e[3]);
            break;
        }
        case kDpStepLevels: (void)dpLevels(phy, d.rate, 0, 0); break;
        default:
            if (!*d.missed) *d.missed = which * 100 + 99;
        }
    }
}

template <unsigned N> void dpTable(const Window &phy, uint32_t block, const SurfaceDpReg (&list)[N])
{
    for (const SurfaceDpReg &r : list) phy.write(block + r.offset, r.value);
}
}

extern "C" int surface_usb3_dp_lanes(unsigned index, unsigned reversed, unsigned lanes, unsigned rate, uint32_t seen[5])
{
    for (unsigned n = 0; n < 5; ++n) seen[n] = 0;
    if (!openPort(index)) return 1;
    Held held;
    if (!powered(index)) return 1;
    const Window &phy = gPhy[index];
    uint32_t value = 0;
    if (!phy.probe(kDpBlockPhy + kDpPhyPdCtl, &value)) return 2;
    if (lanes != 1 && lanes != 2 && lanes != 4) return 3;
    int missed = 0;
    const DpLanes d = {reversed & 1u, lanes, rate, lanes == 4 ? 2u : lanes - 1u, &missed, (reversed ^ reversed >> 1) & 1u};
    dpTable(phy, kDpBlockSerdes, kDpSerdes);
    switch (rate) {
    case 162: dpTable(phy, kDpBlockSerdes, kDpSerdesRbr); break;
    case 270: dpTable(phy, kDpBlockSerdes, kDpSerdesHbr); break;
    case 540: dpTable(phy, kDpBlockSerdes, kDpSerdesHbr2); break;
    case 810: dpTable(phy, kDpBlockSerdes, kDpSerdesHbr3); break;
    default: return 3;
    }
    dpTable(phy, kDpBlockTxa, kDpTx);
    dpTable(phy, kDpBlockTxb, kDpTx);
    dpRun(phy, kDpTxFirst, d, 1);
    dpRun(phy, kDpPhyUp, d, 2);
    dpRun(phy, kDpPhyUpLast, d, 3);
    seen[0] = phy.read(kDpBlockSerdes + kDpSerdesCReady) & 0xff;
    seen[1] = phy.read(kDpBlockSerdes + kDpSerdesCmnStatus) & 0xff;
    seen[2] = phy.read(kDpBlockPhy + kDpPhyStatus) & 0xff;
    seen[3] = phy.read(kDpBlockSerdes + kDpSerdesCReadyOther) & 0xff;
    seen[4] = phy.read(kDpBlockSerdes + kDpSerdesCmnStatusOther) & 0xff;
    return missed;
}

extern "C" void surface_usb3_dp_lanes_off(unsigned index)
{
    if (!openPort(index)) return;
    Held held;
    if (!powered(index)) return;
    uint32_t value = 0;
    if (!gPhy[index].probe(kDpBlockPhy + kDpPhyPdCtl, &value)) return;
    gPhy[index].write(kDpBlockPhy + kDpPhyPdCtl, 0x02);     // as surface_usb3_dp_off, and the lanes stay DisplayPort's
}

extern "C" uint32_t surface_usb3_dp_pixel_source(unsigned rate)
{
    for (const auto &r : kDpRates) if (r.rate == rate) return r.source_khz;
    return 0;
}

extern "C" int surface_usb3_dp_levels(unsigned index, unsigned rate, unsigned swing, unsigned emphasis)
{
    if (!openPort(index)) return 1;
    Held held;
    if (!powered(index)) return 1;
    return dpLevels(gPhy[index], rate, swing, emphasis) ? 2 : 0;
}

