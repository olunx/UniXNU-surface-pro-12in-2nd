// SPDX-License-Identifier: BSD-2-Clause-Patent
// SurfaceSave.cpp: what is switched off at which level and in which order, a part that says no, a firmware that refuses the wait, the chip's
// record and the lines it gives; and the rest of the empty USB port (SurfaceUsbInput.cpp, its part of it). Run by tests/surface-save.sh.
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
enum { kIOMapAnywhere = 1, kIOMapInhibitCache = 2, kIOMapReadOnly = 4 };
static std::string lines, calls;
static unsigned maps;
static bool masked;                                         // between down and up nothing may map, log or sleep
extern "C" int IOLog(const char *f, ...) { assert(!masked); char t[1024]; va_list a; va_start(a, f); assert(vsnprintf(t, sizeof t, f, a) < 1000); va_end(a); lines += t; return 0; }
static std::map<uint64_t, uint32_t> regs;
static unsigned waited;
static void IODelay(unsigned us) { waited += us; }
struct IOMemoryMap { uint64_t at; uint64_t getVirtualAddress() { return at; } void release() { delete this; } };
struct IODeviceMemory { uint64_t at; static IODeviceMemory *withRange(uint64_t p, uint64_t) { return new IODeviceMemory{p}; } IOMemoryMap *map(int) { assert(!masked); ++maps; return new IOMemoryMap{at}; } void release() { delete this; } };
static bool dead;
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *p, uint32_t *out, uint64_t *) { const uint64_t at = reinterpret_cast<uint64_t>(p); if (dead && at >> 16 == 0x0c30) return false; *out = regs[at]; return true; }
static int answers[4], refuses;                              // gpu, port, disk, screen; the firmware's refusals still to come
#define PART(name, n, letter) extern "C" int name(int rest) { assert(masked); if (rest && answers[n]) { calls += '!'; return answers[n]; } calls += rest ? letter : char(letter + 32); return 0; }
PART(surface_gpu_rest, 0, 'G') PART(surface_disk_rest, 2, 'D') PART(surface_screen_rest, 3, 'S')
static int portRest(int rest);
extern "C" int surface_usb_port_rest(int rest) { return portRest(rest); }
static int portReady; extern "C" int surface_usb_port_rest_ready(void) { return portReady; } extern "C" int surface_screen_rest_ready(void) { return 0; }
extern "C" { void surface_screen_rest_report(void) { calls += "(s)"; } void surface_gpu_rest_report(void) { calls += "(g)"; } void surface_usb_port_rest_report(void) { calls += "(p)"; } void surface_disk_rest_report(void) { calls += "(d)"; } }
static uint32_t state; extern "C" int surface_idle_wait(uint32_t s) { state = s; if (refuses) { --refuses; return -3; } return 0; }
#include "QcomSmem.h"
extern "C" int qcom_smem_partition(const QcomSmem *m, uint16_t a, uint16_t b, QcomSmemPartition *p) { assert(uint64_t(m->base) == 0xffe00000 && (a == 0) == (b != QCOM_SMEM_HOST_GLOBAL)); p->host1 = b; return b == 5 ? -2 : 0; }
extern "C" int qcom_smem_find(const QcomSmem *, const QcomSmemPartition *p, uint16_t item, uint32_t *at, uint32_t *bytes)
{   // the modem's in its own part, the sound's in everybody's, the cores' in everybody's; the rest is not there
    if ((item == 605 && p->host1 == 1) || (item == 606 && p->host1 == QCOM_SMEM_HOST_GLOBAL) || (item == 631 && p->host1 == QCOM_SMEM_HOST_GLOBAL)) { *at = item * 0x40u; *bytes = 32; return 0; }
    return -7;
}
#include "save.h"

// ---- the port: the block of SurfaceUsbInput.cpp, against the two clocks and the two PHY words --------------------------------------------------
struct xhci { uintptr_t op; bool running; };
struct { uint32_t running, root_port, lanes; struct xhci controller; } gUsb;
static int gState, gIndexV; static unsigned gAttached; static void *gUsbState = &gUsb; static IOMemoryMap *gRegisters;
static volatile int gAppleWanted, gAppleOn;                 // macOS's own driver has the port (SurfaceUsbApple.cpp)
#define gIndex gIndexV
static bool ticks(uint32_t at) { return !(regs[0x100000 + at] >> 31); }
static bool stuckClock, willNotStop;
static uint32_t portRead(uintptr_t at) { assert(ticks(0xe2024) && ticks(0xe2004)); return regs[at]; }
static void portWrite(uintptr_t at, uint32_t v) { assert(ticks(0xe2024) && ticks(0xe2004)); regs[at] = v; if (at == 0xa8000020) gUsb.controller.running = v & 1; }
static void xhci_stop(xhci *x) { assert(ticks(0xe2024)); if (!willNotStop) { x->running = false; regs[x->op] &= ~1u; } }
static int xhci_running(xhci *x) { return x->running; }
#define xhci_rd32 portRead
#define xhci_wr32 portWrite
struct Clock { uint64_t at; uint32_t operator*() const { return regs[at]; } };
static uint32_t clockRead(volatile uint32_t *p) { return regs[reinterpret_cast<uint64_t>(p)]; }
static void clockWrite(volatile uint32_t *p, uint32_t v) { uint32_t &r = regs[reinterpret_cast<uint64_t>(p)]; assert(((r ^ v) & 0x7ffffffe) == 0); r = (v & 0x7fffffff) | (v & 1 && !stuckClock ? 0 : 1u << 31); }
namespace port {
#include "port.h"
}
static int portRest(int rest) { assert(masked); const int r = port::surface_usb_port_rest(rest); calls += r ? '?' : rest ? 'P' : 'p'; return r; }

static void sleepOnce(unsigned waits, bool used = true)
{
    calls.clear(); lines.clear();
    masked = true;
    surface_save_down();
    calls += '|';
    for (unsigned n = 0; n < waits; ++n) { const int r = surface_save_wait(); if (!used) assert(!r); }
    // Meanwhile the chip slept twice for a second in all, and the modem once, for half of one, and still does.
    regs[0x0c30f048 + 4] += 2; regs[0x0c30f048 + 24] += 19200000;
    regs[0xffe00000 + 605 * 0x40 + 4] += 1; regs[0xffe00000 + 605 * 0x40 + 24] += 9600000; regs[0xffe00000 + 605 * 0x40 + 8] = 900; regs[0xffe00000 + 605 * 0x40 + 16] = 800;
    surface_save_up();
    masked = false;
    surface_save_report();
}
static bool said(const char *t) { return lines.find(t) != std::string::npos; }
static void portAtRest(bool rests) { assert(!(regs[0x1e2024] & 1) == rests && !(regs[0x1e2004] & 1) == rests); }

int main()
{
    // Nothing asked for: nothing done, nothing said, and the wait is the caller's own.
    sleepOnce(3, false);
    assert(calls == "|" && lines.empty() && !maps);
    assert(surface_save_set(-1) == 1 && surface_save_set(5) == 1 && !maps);
    // The port as it runs.
    gState = 1; gIndex = 1; gUsb.running = 1; gUsb.controller = {0xa8000020, true}; gRegisters = new IOMemoryMap{0xa8000000};
    regs[0xa8000020] = 5; regs[0xa800c200] = 0x1408; regs[0xa800c2c0] = 0x1000000; regs[0x1e2024] = regs[0x1e2004] = 1;
    assert(!port::surface_usb_port_rest_ready());
    memcpy(&regs[0x0c30f048], "aosd", 4); memcpy(&regs[0x0c30f048 + 32], "cxsd", 4); memcpy(&regs[0x0c30f048 + 64], "ddr", 3); regs[0x0c30f04c] = 40;
    regs[0x13f01c] = 0x80000000; regs[0x1e2010] = 0x80000000;
    // One level after the other: the order down, and the opposite up with the disk first and the picture last.
    assert(!surface_save_set(1) && surface_save_level() == 1 && maps == 4 && said("level 1 from the next sleep on")); sleepOnce(100);
    assert(calls == "S|s(s)" && state == 4 && said("level 1; the last core waited 100 times in state 4, 0 refused (0)"));
    assert(said("over this sleep: aosd 2 times (42 in all), 1000 ms; cxsd 0 times (0 in all), 0 ms; ddr 0 times (0 in all), 0 ms;\n"));
    assert(said("own sleep: modem 1 times, 500 ms and asleep now; sound none; compute none; GPU none; display none; cores none;\n") && said("domains that are on: USB 0, USB 1,\n"));
    assert(!surface_save_set(2)); const uint32_t before[3] = {regs[0xa800c200], regs[0xa800c2c0], regs[0xa8000020]}; sleepOnce(1);
    assert(calls == "GSP|pgs(s)(g)(p)" && regs[0xa800c200] == before[0] && regs[0xa800c2c0] == before[1] && regs[0xa8000020] == before[2] && gUsb.controller.running); portAtRest(false);
    assert(!surface_save_set(3)); sleepOnce(1); assert(calls == "GSPD|dpgs(s)(g)(p)(d)");
    assert(!surface_save_set(4)); sleepOnce(1); assert(state == 0x01000054 && said("in state 1000054"));
    // A part that says no stays on, is not brought back, and the rest goes on.
    answers[0] = -5; answers[3] = -2; sleepOnce(1); assert(calls == "!!PD|dp(s)(g)(p)(d)"); answers[0] = answers[3] = 0;
    // The firmware refuses the deep wait: the lighter one after eight, and after eight more the core's own.
    refuses = 16; sleepOnce(30); assert(state == 4 && said("waited 16 times in state 0, 16 refused (-3)")); refuses = 0;
    // Something in the port, one that will not stop, one that does not run: left alone, its clocks on.
    gAttached = 1; sleepOnce(1); assert(calls == "GS?D|dgs(s)(g)(p)(d)"); portAtRest(false); port::surface_usb_port_rest_report(); assert(said("other USB port: left on (-2)")); gAttached = 0;
    // macOS's own driver has the port, or is about to: nothing of it is touched, and the report says whose it is.
    gAppleOn = 1; sleepOnce(1); assert(calls == "GS?D|dgs(s)(g)(p)(d)"); portAtRest(false); port::surface_usb_port_rest_report(); assert(said("left on, macOS's own driver has it (-5)")); gAppleOn = 0;
    gAppleWanted = 1; sleepOnce(1); assert(calls == "GS?D|dgs(s)(g)(p)(d)"); portAtRest(false); gAppleWanted = 0;
    willNotStop = true; sleepOnce(1); assert(calls.substr(0, 3) == "GS?"); portAtRest(false); assert(regs[0xa800c200] == before[0]); willNotStop = false;
    gUsb.running = 0; sleepOnce(1); assert(calls.substr(0, 3) == "GS?"); gUsb.running = 1;
    // Its clock does not come back: nothing touches its registers any more, and its thread is told.
    masked = true; surface_save_down(); stuckClock = true; surface_save_up(); masked = false; assert(gState == -9); surface_save_report(); port::surface_usb_port_rest_report(); assert(said("ITS CLOCKS DID NOT COME BACK (-4)"));
    // The chip's record does not answer: said, not asked again.
    assert(!surface_save_set(1)); dead = true; sleepOnce(1); assert(said("its record does not answer"));
    assert(!surface_save_set(0) && surface_save_level() == 0); sleepOnce(2, false); assert(calls == "|" && said("level 0; the last core waited 0 times"));
    puts("PASS: what a sleep switches off, level by level, and what the chip did meanwhile");
}
