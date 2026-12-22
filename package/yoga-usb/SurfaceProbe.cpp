// SPDX-License-Identifier: BSD-2-Clause-Patent
// surface-probe=1: one look at how the firmware leaves the parts that have no driver yet: the PCIe ports of the wireless card (4) and
// the modem (7, 3b in Linux) and of a drive (5, not fitted), the internal storage's controller, and a few pins. Nothing is written, not one register: a block is read
// only when its clock and power say it is running, since an access to a block without a clock can stop the core for good. Clock and
// power registers from Linux's gcc-glymur.c, addresses from glymur.dtsi and this machine's ACPI tables (UFS0 0x01d84000, PCI4 0x01bf0000).
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "SurfaceSwitch.h"

extern "C" {
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
void surface_probe_probe(void);
}

namespace {
class Look {
    IOMemoryMap *map = nullptr;
public:
    unsigned faults = 0;
    explicit Look(uint64_t physical, uint32_t bytes)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache | kIOMapReadOnly) : nullptr;
        if (memory) memory->release();
    }
    ~Look() { if (map) map->release(); }
    uint32_t operator()(uint32_t at)
    {
        uint32_t v = 0xdeadbeef;
        uint64_t esr = 0;
        if (!map || faults > 3) return v;
        if (!yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(map->getVirtualAddress() + at), &v, &esr)) {
            ++faults;
            v = 0xdeadbeef;
        }
        return v;
    }
};

bool powered(uint32_t gdsc) { return gdsc >> 31; }
bool running(uint32_t branch) { return !(branch >> 31); }

struct Port { unsigned number; uint32_t gdsc, phyGdsc, aux, config, master, slave, q2a, pipe; uint64_t parf, dbi; const char *what; };
constexpr Port kPorts[] = {
    {4, 0x88004, 0xd3004, 0x88040, 0xba4fc, 0x88030, 0x88020, 0x8801c, 0x88050, 0x01bf0000, 0x78000000, "Wi-Fi"},
    {5, 0xc3004, 0xd2004, 0xc304c, 0xba4f8, 0xc3038, 0xc3024, 0xc301c, 0xc305c, 0x01b40000, 0x7a000000, "drive"},
    {7, 0x94004, 0x75004, 0x94050, 0xba4f4, 0x94038, 0x94024, 0x9401c, 0x94060, 0x01b80000, 0x74000000, "modem"}};

void port(Look &gcc, const Port &p)
{
    const uint32_t gdsc = gcc(p.gdsc), phy = gcc(p.phyGdsc), aux = gcc(p.aux), config = gcc(p.config), master = gcc(p.master), slave = gcc(p.slave),
                   q2a = gcc(p.q2a), pipe = gcc(p.pipe);
    IOLog("Surface probe: PCIe %u (%s): power=%x/%x aux=%x cfg=%x axi=%x/%x q2a=%x pipe=%x\n", p.number, p.what, gdsc, phy, aux, config, master, slave, q2a, pipe);
    if (!powered(gdsc) || !running(config) || !running(slave) || !running(aux)) {
        IOLog("Surface probe: PCIe %u is off: not read\n", p.number);
        return;
    }
    IOSleep(2200);                                          // the lines above reach the disk's log first
    Look parf(p.parf, 0x3000);
    const uint32_t state = parf(0x1b0), type = parf(0x1000), control = parf(0x40);
    IOLog("Surface probe: PCIe %u: ltssm=%x type=%x phy=%x pm=%x sid=%x faults=%u\n", p.number, state, type, control, parf(0x20), parf(0x234), parf.faults);
    Look dbi(p.dbi, 0xf20);
    uint32_t at = dbi(0x34) & 0xfcu, link = 0;
    const uint32_t id = dbi(0), command = dbi(4), bus = dbi(0x18);
    for (unsigned n = 0; n < 16 && at >= 0x40 && !dbi.faults; ++n) {
        const uint32_t capability = dbi(at);
        if ((capability & 0xffu) == 0x10u) { link = dbi(at + 0x10); break; }
        at = capability >> 8 & 0xfcu;
    }
    IOLog("Surface probe: PCIe %u: root port id=%x command=%x bus=%x link=%x debug=%x/%x faults=%u\n", p.number, id, command, bus, link, dbi(0x728), dbi(0x72c), dbi.faults);
}

void storage(Look &gcc)
{
    const uint32_t gdsc = gcc(0x77008), ahb = gcc(0xba504), axi = gcc(0x7701c), unipro = gcc(0x77070), ice = gcc(0x77080), aggregate = gcc(0x77000), aux = gcc(0x770c0);
    IOLog("Surface probe: UFS: power=%x ahb=%x axi=%x unipro=%x ice=%x aggre=%x phy_aux=%x tx=%x rx=%x\n", gdsc, ahb, axi, unipro, ice, aggregate, aux, gcc(0x77030), gcc(0x77034));
    if (!powered(gdsc) || !running(ahb) || !running(axi)) {
        IOLog("Surface probe: UFS is off: not read\n");
        return;
    }
    IOSleep(2200);
    Look host(0x01d84000, 0x1000);
    IOLog("Surface probe: UFS: cap=%x version=%x pid=%x mid=%x is=%x hcs=%x hce=%x faults=%u\n", host(0), host(8), host(0x10), host(0x14), host(0x20), host(0x30), host(0x34), host.faults);
    IOLog("Surface probe: UFS: transfers base=%x%08x door=%x run=%x management base=%x%08x run=%x\n", host(0x54), host(0x50), host(0x58), host(0x60), host(0x74), host(0x70), host(0x80));
}

void pins()
{
    // TLMM: 0x1000 a pin, configuration at 0, level at 4. Numbers: the device tree this machine ran Linux with.
    static const struct { uint16_t pin; const char *what; } list[] = {{116, "BT_EN"}, {117, "WLAN_EN"}, {146, "PCIe4 reset"}, {147, "PCIe4 clkreq"}, {148, "PCIe4 wake"}, {155, "modem reset"}, {156, "modem clkreq"}, {120, "modem 120"}, {150, "modem 150"}, {246, "modem 246"}, {140, "modem 140"}, {142, "modem 142"}, {71, "SAM wake"}, {49, "touch supply 1"}, {38, "touch supply 2"}, {48, "touch reset"}, {32, "touch SDA"}, {33, "touch SCL"}, {90, "SAM TX"}, {91, "SAM RX"}, {56, "BT 0"}, {57, "BT 1"}, {58, "BT 2"}, {59, "BT 3"}};
    Look tlmm(0x0f100000, 0xf7000);
    for (const auto &l : list) IOLog("Surface probe: pin %u (%s): config=%x level=%x\n", l.pin, l.what, tlmm(l.pin * 0x1000u), tlmm(l.pin * 0x1000u + 4u));
}

// What the wireless card's DMA and interrupts will go through: the PCIe SMMU (Arm SMMUv3, as Linux and the IORT table have it) and the
// interrupt controller's translation unit.
void translation()
{
    Look smmu(0x15480000, 0x1000);
    IOLog("Surface probe: PCIe SMMU: idr=%x/%x/%x cr0=%x/%x gbpa=%x gerror=%x streams=%x%08x config=%x faults=%u\n", smmu(0), smmu(4), smmu(0x14), smmu(0x20), smmu(0x24),
          smmu(0x44), smmu(0x60), smmu(0x84), smmu(0x80), smmu(0x88), smmu.faults);
    IOSleep(2200);
    Look its(0x17040000, 0x1000);
    IOLog("Surface probe: ITS: ctlr=%x iidr=%x typer=%x%08x queue=%x%08x table=%x%08x faults=%u\n", its(0), its(4), its(0xc), its(8), its(0x84), its(0x80), its(0x104),
          its(0x100), its.faults);
}

void body(void *, wait_result_t)
{
    IOSleep(4000);
    Look gcc(0x00100000, 0x1f0000);
    pins();
    for (const Port &p : kPorts) port(gcc, p);
    storage(gcc);
    IOSleep(2200);
    translation();
    IOLog("Surface probe: done, gcc faults=%u\n", gcc.faults);
    thread_terminate(current_thread());
}
}  // namespace

extern "C" void surface_probe_probe(void)
{
    if (surfaceSwitch("probe") != 1) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
