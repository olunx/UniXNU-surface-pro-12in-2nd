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

extern "C" void surface_usb3_stop(unsigned index)
{
    if (!openPort(index)) return;
    const Port &p = kPorts[index];
    clockFromUtmi(index, true);
    gGcc.change(p.pipeSource, 3u, 2u);
    if (!powered(index)) return;
    const Window &phy = gPhy[index];
    phy.change(kUsb3BlockUsb3Pcs + kPcsReset, 0, 1u);
    phy.change(kUsb3BlockUsb3Pcs + kPcsStart, 3u, 0);
    phy.change(kUsb3BlockUsb3Pcs + kPcsPower, 1u, 0);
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
        surface_usb3_stop(index);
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
    uint32_t com[4] = {}, own[8] = {}, pll[3] = {}, toggle = 0;
    bool ok = phy.probe(kUsb3BlockCom + kMode, &com[0]) && phy.probe(kUsb3BlockCom + kPowerDown, &com[1]) && phy.probe(kUsb3BlockCom + kTypeC, &com[2]) &&
              phy.probe(kUsb3BlockCom + kResetOverride, &com[3]) && phy.probe(kUsb3BlockUsb3PcsAon + kDpAonToggle, &toggle);
    const uint32_t at[8] = {kDpPhyPdCtl, 0x1c, 0x20, 0x24, 0x28, 0x54, 0xe0, kDpPhyStatus};     // power, mode, the first three side-channel settings, its mask and status, ready
    for (unsigned n = 0; ok && n < 8; ++n) ok = phy.probe(kDpBlockPhy + at[n], &own[n]);
    ok = ok && phy.probe(kDpBlockSerdes + 0xdc, &pll[0]) && phy.probe(kDpBlockSerdes + kDpSerdesCmnStatus, &pll[1]) && phy.probe(kDpBlockSerdes + kDpSerdesCReady, &pll[2]);
    IOLog("Surface DP: port %u %s: phy ok=%u mode=%x power=%x typec=%x override=%x toggle=%x; dp power=%x mode=%x aux=%x,%x,%x mask=%x status=%x ready=%x; "
          "pll bias=%x status=%x ready=%x\n", index, when, unsigned(ok), com[0], com[1], com[2], com[3], toggle, own[0], own[1], own[2], own[3], own[4], own[5],
          own[6], own[7], pll[0], pll[1], pll[2]);
}

extern "C" int surface_usb3_dp_aux(unsigned index, unsigned reversed, unsigned lanes, unsigned *cold)
{
    if (!openPort(index)) return 1;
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
    if (!openPort(index) || !powered(index)) return;
    uint32_t value = 0;
    if (!gPhy[index].probe(kDpBlockPhy + kDpPhyPdCtl, &value)) return;
    gPhy[index].write(kDpBlockPhy + kDpPhyPdCtl, 0x02);     // all of it down but the wake circuit, as Linux's qmp_combo_dp_power_off leaves it
}

