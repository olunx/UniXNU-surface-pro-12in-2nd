// SPDX-License-Identifier: MIT
// SurfaceUsb3.cpp and xhci.c's SuperSpeed wait on a register model: the PHY must not be touched before its domain, resets and clocks are
// up, ends with every value of the tables in both lanes, and a PHY that never gets ready leaves the controller on its USB 2 clock.
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include "xhci.h"
constexpr unsigned kIOMapAnywhere = 1, kIOMapInhibitCache = 2;
struct IOMemoryMap { uintptr_t at; uintptr_t getVirtualAddress() { return at; } };
struct IODeviceMemory {
    uint64_t physical;
    static IODeviceMemory *withRange(uint64_t p, uint64_t) { auto m = new IODeviceMemory; m->physical = p; return m; }
    IOMemoryMap *map(unsigned) { return new IOMemoryMap{uintptr_t(physical)}; }
    void release() { delete this; }
};
uint64_t now; bool ready = true, dpReady = true, otherSet; unsigned wanted; char lines[65536];
// The lock around every sequence on a PHY: taken twice on one thread it would never come back.
struct IOLock { int held; };
unsigned locked;
IOLock *IOLockAlloc() { return new IOLock{0}; }
void IOLockFree(IOLock *l) { delete l; }
void IOLockLock(IOLock *l) { assert(!l->held); l->held = 1; ++locked; }
void IOLockUnlock(IOLock *l) { assert(l->held); l->held = 0; }
void hardware();
void IODelay(unsigned us) { now += us; hardware(); }
void IOLog(const char *f, ...) { va_list a; va_start(a, f); size_t n = strlen(lines); vsnprintf(lines + n, sizeof(lines) - n, f, a); va_end(a); }
bool PE_parse_boot_argn(const char *, void *v, unsigned) { *static_cast<unsigned *>(v) = wanted; return true; }
extern "C" uint64_t xhci_now_us(void) { return ++now; }
void cable();
extern "C" void xhci_delay_us(uint64_t us) { now += us; cable(); }
std::map<uint64_t, uint32_t> regs;
unsigned index_;
constexpr uint64_t gcc = 0x100000;
const uint32_t domain[2] = {0xdb024, 0x2c024}, reset[2] = {0xdb000, 0x2c000}, aux[2] = {0x3f080, 0xe2070}, source[2] = {0x3f08c, 0xe207c};
const uint64_t phy[2] = {0xfd5000, 0xfde000}, wrap[2] = {0xa6f8808, 0xa8f8808};
void hardware() {
    regs[gcc + domain[index_] + 4] = regs[gcc + domain[index_]] & 1 ? 0 : 1u << 16;
    uint32_t &d = regs[gcc + domain[index_]]; d = (d & 0x7fffffff) | (d & 1 ? 0 : 1u << 31);
    for (unsigned at : {aux[index_], aux[index_] + 4}) { uint32_t &c = regs[gcc + at]; c = (c & 0x7fffffff) | (c & 1 ? 0 : 1u << 31); }
    if (ready && (regs[phy[index_] + 0x1644] & 3) == 3 && !(regs[phy[index_] + 0x1600] & 1)) regs[phy[index_] + 0x1614] &= ~(1u << 6);
    // DisplayPort's PLL: ready and locked once its state machine is started with its power on; the PHY ready after that.
    const bool pll = dpReady && (regs[phy[index_] + 0x2000 + 0x118] & 0x20) && (regs[phy[index_] + 0x2400 + 0x18] & 0x21) == 0x21;
    // Its two status registers: where Linux's layout has them, or, if the PLL has the other register set (otherSet), further up, and
    // the first place holds settings that read back as written.
    if (otherSet) { regs[phy[index_] + 0x2000 + 0x33c] = pll; regs[phy[index_] + 0x2000 + 0x314] = pll ? 3 : 0; }
    else { regs[phy[index_] + 0x2000 + 0x2f0] = pll; regs[phy[index_] + 0x2000 + 0x2c8] = pll ? 3 : 0; }
    regs[phy[index_] + 0x2400 + 0x114] = pll && (regs[phy[index_] + 0x2400 + 0x10] & 1) ? 3 : 0;
}
void allowed(uint64_t at) {
    if (at < phy[index_] || at >= phy[index_] + 0x8000) return;
    assert(regs[gcc + domain[index_]] >> 31 && !(regs[gcc + reset[index_]] & 1) && !(regs[gcc + reset[index_] + 4] & 1));
    assert(!(regs[gcc + aux[index_]] >> 31) && !(regs[gcc + aux[index_] + 4] >> 31));
}
uint32_t rd(uintptr_t at) { allowed(at); return regs[at]; }
void wr(uintptr_t at, uint32_t v) {
    allowed(at);
    for (unsigned n = 0; n < 2; ++n)                                 // a status register does not take what is written to it
        if (at == phy[n] + 0x2000 + (otherSet ? 0x33c : 0x2f0) || at == phy[n] + 0x2000 + (otherSet ? 0x314 : 0x2c8) || at == phy[n] + 0x2400 + 0x114) return;
    if (at == gcc + source[index_] && (v & 3) == 0) assert(!(regs[phy[index_] + 0x1614] & 1u << 6));      // its clock runs first
    regs[at] = v;
}
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *a, uint32_t *v, uint64_t *) { *v = rd(uintptr_t(a)); return true; }
extern "C" uint32_t xhci_rd32(uintptr_t a) { return rd(a); }
extern "C" void xhci_wr32(uintptr_t a, uint32_t v) { wr(a, v); }
extern "C" uint64_t xhci_rd64(uintptr_t) { return 0; }
extern "C" void xhci_wr64(uintptr_t, uint64_t) {}
// The cable: out at `out`, back at `back` (0: left alone); the disk then links on the fast port (`fast`) or comes up on USB 2 again.
uint64_t out, back; bool fast; unsigned lines_shown, last_left = 999;
void cable() {
    if (!out) return;
    if (now >= back) { if (fast) regs[0x40000410] = 0x1203; else if (!(regs[0x40000400] & 1)) regs[0x40000400] = 0x6e1; }
    else if (now >= out) regs[0x40000400] = 0x2a0, regs[0x40000410] = 0x2a0;
}
void shown(uint32_t left) { ++lines_shown; assert(left <= last_left); last_left = left; }
unsigned rails;
static int surface_rail_on(const char *name, unsigned mv) { ++rails; assert(!strcmp(name, "C6A_E0") ? !mv : mv >= 900 && mv <= 1200); return 0; }
#include "lanes.h"

int main() {
    for (index_ = 0; index_ < 2; ++index_)
        for (unsigned way = 0; way < 2; ++way)
            for (unsigned cold = 0; cold < 2; ++cold) {
                regs.clear(); lines[0] = 0;
                regs[gcc + domain[index_]] = cold; regs[gcc + aux[index_]] = regs[gcc + aux[index_] + 4] = !cold;
                regs[phy[index_] + 0x1614] = 1u << 6;
                hardware();
                surface_usb3_describe(index_, "before");
                assert(cold == (strstr(lines, "not read") != nullptr));
                ready = true;
                assert(surface_usb3_start(index_, way) == 0);
                assert(regs[phy[index_] + 0x10] == (2u | way) && regs[phy[index_]] == 1 && regs[phy[index_] + 0x1c] == 0x33);
                auto check = [&](uint32_t block, const SurfaceUsb3Reg *l, unsigned n) {
                    std::map<uint32_t, uint32_t> last; for (unsigned k = 0; k < n; ++k) last[l[k].offset] = l[k].value;
                    for (auto &r : last) assert(regs[phy[index_] + block + r.first] == r.second);
                };
                check(0x1000, kUsb3Serdes, 61); check(0x4000, kUsb3Lane, sizeof(kUsb3Lane) / sizeof(kUsb3Lane[0]));
                check(0x5000, kUsb3Lane, sizeof(kUsb3Lane) / sizeof(kUsb3Lane[0])); check(0x1600, kUsb3Pcs, 16);
                check(0x1400, kUsb3PcsMisc, 1); check(0x1900, kUsb3PcsUsb, 2);
                assert(!(regs[gcc + source[index_]] & 3) && !(regs[wrap[index_]] & 0x109));
                assert(surface_usb3_orientation(index_) == way);
                if (index_) assert(regs[0x1fd5044] & 1);
                surface_usb3_stop(index_);
                assert((regs[gcc + source[index_]] & 3) == 2 && (regs[wrap[index_]] & 0x109) == 9 && !(regs[phy[index_] + 0x1640] & 1));
                ready = false; regs[phy[index_] + 0x1614] = 1u << 6;
                assert(surface_usb3_start(index_, way) == 5 && (regs[wrap[index_]] & 0x109) == 9);
            }
    // The DisplayPort side, for the side channel only (surface_usb3_dp_aux). A PHY that is off is brought up from reset for DisplayPort,
    // with USB 3 left in reset; one that runs USB 3 keeps every register outside the DisplayPort blocks but the mode and DisplayPort's
    // reset; one that is powered but was never set up is treated as off. The controller and its clocks are not touched in any case.
    for (index_ = 0; index_ < 2; ++index_)
        for (unsigned way = 0; way < 2; ++way)
            for (unsigned state = 0; state < 3; ++state)                    // 0 off, 1 powered and clocked but never set up, 2 running USB 3
                for (unsigned lanes = 2; lanes <= 4; lanes += 2) {
                    regs.clear(); lines[0] = 0; ready = true;
                    regs[gcc + domain[index_]] = state == 0; regs[gcc + aux[index_]] = regs[gcc + aux[index_] + 4] = state != 0;
                    regs[phy[index_] + 0x1614] = 1u << 6;
                    hardware();
                    if (state == 2) assert(surface_usb3_start(index_, way) == 0);
                    surface_usb3_dp_describe(index_, "before");
                    assert((state == 0) == (strstr(lines, "not read") != nullptr));
                    const std::map<uint64_t, uint32_t> before = regs;
                    unsigned cold = 9;
                    assert(surface_usb3_dp_aux(index_, way, lanes, &cold) == 0 && cold == (state != 2));
                    const uint64_t base = phy[index_];
                    for (const SurfaceDpStep &step : kDpAuxInit) assert(regs[base + (step.block ? 0x2000 : 0x2400) + step.offset] == step.value);
                    assert(regs[base + 0x2400 + 0x18] == 0x67 && regs[base + 0x2000 + 0xdc] == 0x1c && regs[base + 0x2400 + 0x54] == 0x1f);
                    assert(!(regs[base + 0x1c] & 3) && !(regs[base + 0x110] & 1));           // DisplayPort out of reset, its own toggle off
                    if (state == 2) {
                        assert(regs[base] == 3 && regs[base + 0x10] == (2u | way) && regs[base + 0x1c] == 0x30);
                        for (auto &r : regs) {                               // nothing else moved
                            const uint64_t at = r.first;
                            const bool ours = (at >= base + 0x2000 && at < base + 0x3000) || at == base || at == base + 0x1c || at == base + 0x110;
                            if (!ours) assert(before.count(at) && before.at(at) == r.second);
                        }
                    } else {
                        assert(regs[base] == (lanes == 2 ? 3u : 2u) && regs[base + 0x10] == (2u | way) && regs[base + 0x1c] == 0x3c && (regs[base + 0x08] & 1));
                        assert(!(regs[base + 0x1644] & 3) && !(regs[base + 0x1640] & 1));    // USB 3 is not started
                        assert(!(regs[gcc + reset[index_]] & 1) && !(regs[gcc + reset[index_] + 4] & 1));
                        if (index_) assert(regs[0x1fd5044] & 1);
                    }
                    assert(regs[wrap[index_]] == (before.count(wrap[index_]) ? before.at(wrap[index_]) : 0));                       // the controller's clock choice
                    assert(regs[gcc + source[index_]] == (before.count(gcc + source[index_]) ? before.at(gcc + source[index_]) : 0));
                    lines[0] = 0;
                    surface_usb3_dp_describe(index_, "after");
                    assert(strstr(lines, "phy ok=1") && strstr(lines, "dp power=67"));
                    surface_usb3_dp_off(index_);
                    assert(regs[base + 0x2400 + 0x18] == 0x02 && regs[base] == (state == 2 ? 3u : lanes == 2 ? 3u : 2u));
                }
    // The lanes themselves (stage 3 of the external display). A display takes all four: USB 3 that ran is stopped and refused from
    // then on, the PHY is set up from reset for DisplayPort alone, the PLL comes up for each of the four rates with the rate's own
    // values and both lane pairs driven, the drive levels are the tables', and the lanes go back to USB 3 when the display is gone.
    for (index_ = 0; index_ < 2; ++index_)
        for (unsigned way = 0; way < 4; ++way) {
            const uint64_t base = phy[index_];
            otherSet = way >> 1; way &= 1;
            regs.clear(); lines[0] = 0; ready = dpReady = true;
            regs[gcc + domain[index_]] = 0; regs[gcc + aux[index_]] = regs[gcc + aux[index_] + 4] = 1; regs[base + 0x1614] = 1u << 6;
            hardware();
            assert(surface_usb3_start(index_, !way) == 0 && !(regs[gcc + source[index_]] & 3));     // USB 3 runs, the other way round
            surface_usb3_dp_take(index_);
            assert((regs[gcc + source[index_]] & 3) == 2 && (regs[wrap[index_]] & 0x109) == 9 && !(regs[base + 0x08] & 1));
            const std::map<uint64_t, uint32_t> held = regs;
            assert(surface_usb3_start(index_, way) == 9);                                           // refused, and nothing written
            surface_usb3_stop(index_);
            assert(regs == held);
            unsigned cold = 9;
            assert(surface_usb3_dp_aux(index_, way, 4, &cold) == 0 && cold == 1 && regs[base] == 2 && regs[base + 0x10] == (2u | way) && regs[base + 0x1c] == 0x3c);
            const struct { unsigned rate; const SurfaceDpReg *table; unsigned count; uint8_t divider; } rates[4] = {
                {162, kDpSerdesRbr, sizeof(kDpSerdesRbr) / sizeof(kDpSerdesRbr[0]), 0x4}, {270, kDpSerdesHbr, sizeof(kDpSerdesHbr) / sizeof(kDpSerdesHbr[0]), 0x2},
                {540, kDpSerdesHbr2, sizeof(kDpSerdesHbr2) / sizeof(kDpSerdesHbr2[0]), 0x4}, {810, kDpSerdesHbr3, sizeof(kDpSerdesHbr3) / sizeof(kDpSerdesHbr3[0]), 0x3}};
            for (const auto &r : rates) {
                uint32_t seen[5] = {9, 9, 9, 9, 9};
                assert(surface_usb3_dp_lanes(index_, way, 4, r.rate, seen) == 0 && seen[0] == 1 && seen[2] == 3);
                if (otherSet) assert(seen[1] == 0 && seen[3] == 1 && seen[4] == 3);
                else assert(seen[1] == 3 && seen[3] == 0 && seen[4] == 0);
                for (unsigned k = 0; k < r.count; ++k) assert(regs[base + 0x2000 + r.table[k].offset] == r.table[k].value);
                // Power with both lane pairs, the plug's way, the rate's divider, all four lanes driven, the driver's last words on the levels.
                assert(regs[base + 0x2400 + 0x18] == 0x7d && regs[base + 0x2400 + 0x1c] == (way ? 0x4c : 0x5c) && regs[base + 0x2400 + 0x70] == r.divider);
                assert(regs[base + 0x4000 + 0xb4] == 0x34 && regs[base + 0x4000 + 0xb0] == 0x3f && regs[base + 0x5000 + 0xb4] == 0x34 && regs[base + 0x5000 + 0xb0] == 0x3f);
                assert(regs[base + 0x2400 + 0x10] == 0x09 && regs[base + 0x4000 + 0x60] == 0x2b && regs[base + 0x5000 + 0x60] == 0x2b && regs[base + 0x2000 + 0x118] == 0x20);
                assert(surface_usb3_dp_pixel_source(r.rate) == (r.rate == 162 ? 810000u : 1350000u));
                // The drive level and emphasis of a pair the PHY has, and of one it has not.
                assert(surface_usb3_dp_levels(index_, r.rate, 1, 1) == 0);
                const uint8_t level = (r.rate <= 270 ? kDpSwingLow : kDpSwingHigh)[1][1] | 0x20, post = (r.rate <= 270 ? kDpPreLow : kDpPreHigh)[1][1] | 0x20;
                assert(regs[base + 0x4000 + 0x70] == level && regs[base + 0x5000 + 0x70] == level && regs[base + 0x4000 + 0x60] == post && regs[base + 0x5000 + 0x60] == post);
                assert(surface_usb3_dp_levels(index_, r.rate, 3, 3) == 2 && surface_usb3_dp_levels(index_, r.rate, 4, 0) == 2 && regs[base + 0x4000 + 0x70] == level);
                surface_usb3_dp_lanes_off(index_);                                                  // between two tries: the lanes stay DisplayPort's
                assert(regs[base + 0x2400 + 0x18] == 0x02 && surface_usb3_start(index_, way) == 9);
                // Asked to give the DisplayPort block the other word for the way round than Linux gives it for this plug: that word alone changes.
                assert(surface_usb3_dp_lanes(index_, way | 2, 4, r.rate, seen) == 0 && regs[base + 0x2400 + 0x1c] == (way ? 0x5c : 0x4c) && regs[base + 0x2400 + 0x18] == 0x7d);
                surface_usb3_dp_lanes_off(index_);
                regs[base + 0x2000 + 0x118] = 0;
                hardware();
            }
            assert(!surface_usb3_dp_pixel_source(300));
            uint32_t seen[5];
            assert(surface_usb3_dp_lanes(index_, way, 3, 540, seen) == 3 && surface_usb3_dp_lanes(index_, way, 4, 300, seen) == 3);
            // A PLL that does not lock: the first wait that ran out is named (with the other register set the "ready" wait is met by
            // the setting written there, so it is the next one), what was read is given, and the sequence was still run to its end.
            dpReady = false;
            hardware();
            assert(surface_usb3_dp_lanes(index_, way, 4, 540, seen) == (otherSet ? 214 : 213) && seen[0] == otherSet && !seen[1] && !seen[2] && !seen[3] && !seen[4]);
            assert(regs[base + 0x2400 + 0x10] == 0x09 && regs[base + 0x4000 + 0xb4] == 0x34 && regs[base + 0x4000 + 0x60] == 0x2b);
            dpReady = true;
            surface_usb3_dp_off(index_);                                                            // the display is gone
            assert(regs[base + 0x2400 + 0x18] == 0x02);
            regs[base + 0x1614] = 1u << 6;
            assert(surface_usb3_start(index_, way) == 0 && regs[base] == 1 && regs[base + 0x10] == (2u | way) && !(regs[gcc + source[index_]] & 3));
            way |= otherSet << 1;
        }
    otherSet = false;
    assert(locked > 100);
    index_ = 0;
    // xhci_wait_superspeed: a disk on USB 2 that comes up on the fast port after its reset; and one that never does.
    static uint8_t arena[8192]; xhci x = {}; x.op = 0x40000000; x.ir0 = 0x41000000; x.max_ports = 2; x.dma = arena; x.event = arena;
    x.event_cycle = 1;
    regs[0x40000400] = 0x20206e1 & ~0x200u; regs[0x40000410] = 0x20002a0;
    const uint64_t t = now; assert(xhci_wait_superspeed(&x, 900) == 0 && now - t >= 900000 && (regs[0x40000400] & 0x210) == 0x210);
    assert((xhci_link_seen[1] & 0x20) && !(xhci_link_seen[1] & 0x81));                              // RxDetect only: no receiver
    regs[0x40000410] = 0x1203; assert(xhci_wait_superspeed(&x, 900) == 2 && (xhci_link_seen[1] & 1));
    // The long wait: the cable out after 3 s and back after 6 s. The fast port links: found at once, with the changes on record.
    regs[0x40000400] = 0x6e1; regs[0x40000410] = 0x2a0; xhci_wait_second = shown;
    out = now + 3000000; back = now + 6000000; fast = true;
    uint64_t t2 = now; assert(xhci_wait_superspeed(&x, 40000) == 2 && now - t2 < 8000000 && lines_shown >= 5);
    assert(xhci_link_event_count >= 2 && xhci_link_events[0].port == 1 && !(xhci_link_events[0].status & 1));      // USB 2 gone first
    bool linked = false;
    for (unsigned n = 0; n < xhci_link_event_count; ++n) linked = linked || (xhci_link_events[n].port == 2 && (xhci_link_events[n].status & 0x3c03) == 0x1003);
    assert(linked);
    // The same with a disk that comes back on USB 2 only: it gets one USB 2 reset a second and a half after it is back, the wait
    // runs its whole length, and the record says the fast port never left RxDetect.
    regs[0x40000400] = 0x6e1; regs[0x40000410] = 0x2a0; out = now + 3000000; back = now + 6000000; fast = false; last_left = 999;
    t2 = now; assert(xhci_wait_superspeed(&x, 20000) == 0 && now - t2 >= 20000000);
    assert((regs[0x40000400] & 0x10) && (xhci_link_seen[1] & 0x20) && !(xhci_link_seen[1] & 0x81));
    for (unsigned n = 0; n < xhci_link_event_count && n < XHCI_LINK_EVENTS; ++n) assert(xhci_link_events[n].port == 1);
    out = 0; xhci_wait_second = nullptr;
    puts("PASS: lane PHY sequence on both ports, both ways round, warm and cold; SuperSpeed wait; the cable taken out and put back; the DisplayPort side channel's part beside USB 3 and from off; a display on all four lanes: taken from USB 3, the PLL at four rates, drive levels, given back");
}
