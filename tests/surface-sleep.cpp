// SPDX-License-Identifier: BSD-2-Clause-Patent
// SurfaceSleep.cpp and SurfaceRails.cpp on simulated registers: what ends a sleep and what does not, the panel's light, the power key's channel;
// the order and values of a supply request, and the mailbox. Run by tests/surface-sleep.sh, which replaces the instructions a host does not have.
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>
typedef unsigned natural_t; typedef int wait_result_t; typedef size_t vm_size_t; typedef int IOReturn; typedef unsigned IOOptionBits; typedef void *thread_t;
enum { kIOMapAnywhere = 1, kIOMapInhibitCache = 2, KERN_SUCCESS = 0, kIOReturnSuccess = 0, kIOMessageSystemWillSleep = 1, kIOMessageSystemWillPowerOn, kIOMessageSystemWillNotSleep, kIOMessageSystemHasPoweredOn };
struct IOMemoryMap { uint64_t at; uint64_t getVirtualAddress() { return at; } void release() {} };
struct IODeviceMemory { uint64_t p; static IODeviceMemory *withRange(uint64_t p, uint64_t) { return new IODeviceMemory{p}; } IOMemoryMap *map(unsigned) { return new IOMemoryMap{p}; } void release() {} };
std::vector<std::string> claims; unsigned active, asleepCalls;
struct IOPMrootDomain { void claimSystemWakeEvent(IOPMrootDomain *, unsigned, const char *r) { claims.push_back(r); } void requestUserActive(IOPMrootDomain *, const char *) { ++active; } int sleepSystem() { ++asleepCalls; return 0; } };
struct IONotifier {}; struct IOService { static IOPMrootDomain *getPMRootDomain() { static IOPMrootDomain r; return &r; } };
IONotifier *registerSleepWakeInterest(IOReturn (*)(void *, void *, natural_t, IOService *, void *, vm_size_t), void *, void *) { return new IONotifier; }
char lines[65536]; void IOLog(const char *f, ...) { va_list a; va_start(a, f); const size_t n = strlen(lines); vsnprintf(lines + n, sizeof(lines) - n, f, a); va_end(a); }
uint64_t now = 1000; std::function<void()> world = [] {};
void pass(uint64_t t) { now += t; world(); }
void IOSleep(unsigned ms) { pass(ms * 19200ull); } void IODelay(unsigned us) { pass(us * 19ull); }
bool PE_parse_boot_argn(const char *, void *, unsigned) { return false; }
uint64_t mach_absolute_time() { return now; } void absolutetime_to_nanoseconds(uint64_t t, uint64_t *n) { *n = t * 625 / 12; }
int kernel_thread_start(void (*)(void *, wait_result_t), void *, thread_t *) { return 1; } void thread_deallocate(thread_t) {} [[noreturn]] void thread_terminate(thread_t) { abort(); } thread_t current_thread() { return nullptr; }
void *IOMallocData(size_t n) { return calloc(1, n); } void IOFreeData(void *p, size_t) { free(p); }
std::map<uint64_t, uint32_t> regs; std::vector<std::pair<uint64_t, uint32_t>> written; bool nack; uint32_t keyAsked;
extern std::map<uint32_t, uint8_t> keyRegs;       // the power key's block beside its status byte: kind, edges, latched, enabled
constexpr uint64_t key = 0x0c4c0000 + 0x20 * 77, sets = 0x18920d00, box = 0x0c300000;
std::map<uint32_t, std::map<uint32_t, uint8_t>> blocks;      // a channel's block: register -> byte
uint32_t rd(uint64_t at) { if (at == key + 0x18 && keyAsked >= 0x11 && keyAsked <= 0x16) return keyRegs[keyAsked]; return regs.count(at) ? regs[at] : 0; }
// 2026-12-29, the wait's interrupts (SurfaceWakes.h): the pins' edges, the power key's block and this side's channel to it, and the two
// lines' masks at the distributor. An edge is seen when the model's time passes with the level changed since the last look at it.
constexpr uint64_t channel = 0x0c900000 + 0x200 * 77, wakeCfg = 0x0b220000 + 0x110 + 4;
std::map<uint32_t, bool> lineOn; std::map<uint32_t, uint32_t> pinSeen; std::map<uint32_t, uint8_t> keyRegs; uint8_t keyLatched; bool keyWasDown, keyGate = true, shareFails, stormy;
struct { void (*call)(void *); void *with; } lineCall[2];
extern "C" int armcpu_spi_share(uint32_t id, void (*f)(void *), void *c) { assert(id == 240 || id == 778); if (shareFails) return 1; lineCall[id == 778] = {f, c}; lineOn[id] = true; return 0; }
extern "C" int armcpu_spi_mask(uint32_t id, bool masked) { assert(lineOn.count(id)); lineOn[id] = !masked; return 0; }
void edges()
{
    for (uint32_t p : {2u, 43u, 71u}) {
        const uint64_t at = 0x0f100000 + p * 0x1000;
        const uint32_t cfg = rd(at + 8), level = rd(at + 4) & 1, how = cfg >> 2 & 3;
        if (pinSeen.count(p) && level != pinSeen[p] && cfg & 1 && (cfg >> 5 & 7) == 3 && how & (level ? 1 : 2)) regs[at + 0xc] = 1;
        pinSeen[p] = level;
    }
    const bool down = regs[key + 0x18] & 0x80;
    if (down && !keyWasDown && keyRegs[0x15] & 0x80 && keyRegs[0x12] & 0x80 && keyRegs[0x11] & 0x80) { keyLatched = 0x80; if (rd(channel + 0x100) & 1 && keyGate) regs[channel + 0x104] |= 0x80; }
    keyWasDown = down;
}
uint32_t modelLine()
{
    edges();
    bool pinCalls = stormy;
    for (uint32_t p : {2u, 43u, 71u}) pinCalls = pinCalls || (rd(0x0f100000 + p * 0x1000 + 0xc) & 1 && rd(0x0f100000 + p * 0x1000 + 8) & 1);
    if (lineOn.count(240) && lineOn[240] && pinCalls) return 240;
    if (lineOn.count(778) && lineOn[778] && rd(channel + 0x104)) return 778;
    return 1023;
}
unsigned modelRests;
void modelRest(uint64_t until) { ++modelRests; do pass(1920); while (now < until && modelLine() == 1023); }
std::string saved;                                          // the order of what is switched off and on (SurfaceSave.cpp has its own test)
int saveLevel;
extern "C" { int surface_save_set(int l) { saveLevel = l; return 0; } int surface_save_level(void) { return saveLevel; } void surface_save_down(void) { assert(!(rd(0x0f100000 + 18 * 0x1000 + 4) & 2)); saved += 'd'; } void surface_save_up(void) { assert(!(rd(0x0f100000 + 18 * 0x1000 + 4) & 2)); saved += 'u'; }
int surface_save_wait(void) { return 0; } void surface_save_report(void) { saved += 'r'; } }
void wr(uint64_t at, uint32_t v)
{
    if (at >= channel && at < channel + 0x200) {            // this side's own channel to the key's block: the key's bit alone, one byte at a time
        const uint32_t r = uint32_t(at - channel);
        assert(r == 0 || r == 0x10 || r == 0x100 || r == 0x108);
        if (r == 0x108) { assert(v == 0x80); regs[channel + 0x104] &= ~v; return; }
        regs[at] = v;
        if (r) return;
        const uint32_t to = v >> 4 & 0xff, b = regs[channel + 0x10];
        assert(!(v & ~0xff0u) && to >= 0x11 && to <= 0x16);
        if (to == 0x14) { assert(b == 0x80); keyLatched = 0; }
        else if (to == 0x15) { assert(b == 0x80); keyRegs[0x15] |= b; }
        else if (to == 0x16) { assert(b == 0x80); keyRegs[0x15] &= uint8_t(~b); }
        else { assert(((b ^ keyRegs[to]) & 0x7f) == 0); keyRegs[to] = uint8_t(b); }                    // the other seven inputs' bits stay
        regs[channel + 8] = 1;
        return;
    }
    for (uint32_t p : {2u, 43u, 71u}) if (at == 0x0f100000 + p * 0x1000 + 0xc) { assert(v == 0); regs[at] = 0; return; }
    written.push_back({at, v});
    regs[at] = v;
    if (at == key) { assert(v >> 27 == 1 && !(v & 0xfu)); regs[key + 8] = nack ? 3 : 1; keyAsked = v >> 4 & 0xff; }
    // Other blocks of the power chips, for the wide look: a channel answers when the test gave it bytes, and only ever a read.
    if (at != key && at >= 0x0c4c0000 && at < 0x0c4c0000 + 0x40000 && (at - 0x0c4c0000) % 0x20 == 0) {
        assert(v >> 27 == 1 && !(v & 0xfu));
        const uint32_t channel = uint32_t(at - 0x0c4c0000) / 0x20;
        regs[at + 8] = blocks.count(channel) ? 1 : 0;
        if (blocks.count(channel)) regs[at + 0x18] = blocks[channel][(v >> 4) & 0xff];
    }
    if (at == sets + 672 + 0x24 && v >> 24 & 1) regs[sets + 4] |= 2;                                   // the request is done
    if (at == sets + 8) regs[sets + 4] &= ~v;
    if (at == 0x03e0400c) {                                                                             // the other side of the mailbox
        assert(v == 0);
        if (regs[box + 36] == 0xffff) { regs[box + 40] = 0xffff; regs[box + 20] = 0xffff; }
        if (regs[box + 44] == 0xffff) regs[box + 48] = 0xffff;
        if (regs[box + 0x200]) { char t[104] = {}; for (unsigned i = 0; i < 25; ++i) { const uint32_t w = regs[box + 0x204 + 4 * i]; memcpy(t + 4 * i, &w, 4); } assert(!strcmp(t, "{class: gpu, res: acd, val: 1}")); regs[box + 0x200] = 0; claims.push_back("told"); }
    }
}
extern "C" { volatile uint64_t surface_slept_ticks; volatile int32_t armcpu_sleep_last_cpu_off_rc; bool yoga_safe_mmio_rd32(const volatile uint32_t *, uint32_t *v, uint64_t *) { *v = 0; return true; } }
typedef int boolean_t;
#include "sleep.h"
volatile struct armcpu_sleep_stats armcpu_sleep_stats;
static unsigned padWoke;
static std::string told;                                    // the drivers' calls, in order: a sound, w Wi-Fi, m modem; capital: of the sleep
static uint32_t readings, reading[4];
extern "C" { void surface_audio_sleep(int s) { told += s ? 'A' : 'a'; } void surface_wifi_sleep(int s) { told += s ? 'W' : 'w'; } void surface_modem_sleep(int s) { told += s ? 'M' : 'm'; }
uint32_t surface_battery_reading(uint32_t out[4]) { if (out) memcpy(out, reading, sizeof reading); return readings; } }
// The sleep's record (switch nap): on in this test, with one core that has idled; the disk's ports and temperatures are made up.
static unsigned recordRows;
static unsigned keysOn;                                     // the switch keys: the wide look for the volume buttons
static unsigned volOn;                                      // the switch vol: the volume buttons for macOS
static std::vector<uint8_t> volumeReports;                  // what macOS was given of them
static bool volumeDevice = true, volumeTaken = true;
extern "C" { void *surface_hid_publish(const char *name, uint32_t vendor, uint32_t product, uint32_t, const uint8_t *descriptor, uint32_t length, uint32_t longest, bool (*)(void *, void *, const uint8_t *, uint32_t), void *) {
    assert(!strcmp(name, "Surface Buttons") && vendor == 0x045e && product == 0x7002 && length == 25 && descriptor[1] == 0x0c && longest == 1); return volumeDevice ? &volumeReports : nullptr; }
bool surface_hid_report(void *client, const uint8_t *bytes, uint32_t length) { assert(client == &volumeReports && length == 1); if (volumeTaken) volumeReports.push_back(bytes[0]); return volumeTaken; } }
extern "C" { unsigned surface_switch_get(const char *name, unsigned otherwise) { return strcmp(name, "nap") == 0 ? 1u : strcmp(name, "keys") == 0 ? keysOn : strcmp(name, "vol") == 0 ? volOn : otherwise; }
unsigned surface_usb_disk_ports(uint32_t out[3]) { out[0] = 5; out[1] = 0x1203; out[2] = 0x2a0; return 1; }
unsigned surface_idle_row(unsigned index, char *row, unsigned size) { if (index) return 0; snprintf(row, size, "core 0: made up"); ++recordRows; return 1; }
int surface_temperature(int gpu) { return gpu ? 412 : 455; } }
extern "C" { void surface_trackpad_woke(void) { ++padWoke; } void surface_sleep_actions_report(void) {} int cpu_number(void) { return 0; } volatile uint32_t armcpu_quiesce_calls, armcpu_halt_calls; boolean_t ml_is_quiescing(void) { return armcpu_halt_calls != 0; } }
extern "C" int armcpu_sleep_register(const struct armcpu_sleep_board *) { return 0; }
static uint32_t coverWords;                                 // reports of the cover's keys and pad heard
extern "C" uint32_t surface_cover_listen(int begin, uint32_t *heard) { if (begin) coverWords = 0; if (heard) { heard[0] = 47 * coverWords; heard[1] = coverWords; heard[2] = heard[3] = 0; } return coverWords; }
extern "C" { int surface_display_off = 1, surface_volume_swap = 0; }
uint32_t gSleepAckTimeout = 0;

void pin(unsigned n, bool level) { uint32_t &v = regs[0x0f100000 + n * 0x1000 + 4]; v = (v & ~1u) | level; edges(); }
void press(bool down) { regs[key + 0x18] = down ? 0x80 : 0; edges(); }
bool lit() { return regs[0x0f100000 + 18 * 0x1000 + 4] & 2; }
// The CPU driver's wait: how many seconds until something ends it, at most `most`.
unsigned sleepFor(unsigned most)
{
    const uint64_t began = now;
    kBoard.prepare();
    assert(!lit());
    unsigned s = 0;
    for (; s < most; ++s) { const uint64_t t = now; kBoard.tick(); assert(now - t < 19200000); if (kBoard.should_wake(1023)) break; now = t + 19200000; }
    const uint64_t slept = surface_slept_ticks;
    kBoard.restore();
    assert(lit() == (gLast != Nothing && (gLast != Keys || gByReport)) && gDark && now - began - (surface_slept_ticks - slept) < 2000);   // lit at once only for a person
    return s;
}
int main()
{
    regs[0x0c400000] = 0x80000000; regs[0x0c400004] = 200;
    regs[0x0c403000 + 4 * 30] = 0x13; regs[0x0c42a000 + 4 * 30] = 3;                                    // the same block, another owner's channel
    regs[0x0c403000 + 4 * 77] = 0x80000013; regs[0x0c403000 + 4 * 90] = 0x113;                         // ours; the same block of another chip
    regs[0x0f100000 + 18 * 0x1000] = 0x200; regs[0x0f100000 + 18 * 0x1000 + 4] = 3;
    pin(2, true); pin(43, true); press(false);
    surface_sleep_probe();                                                                              // no boot argument: nothing
    assert(!gPins.at && gPins.open(kPins, 0x2c000) && findKey() && gKeyChannel == 0x20 * 77);
    nack = true; assert(powerKey() == -1); nack = false; assert(powerKey() == 0); press(true); assert(powerKey() == 1); press(false);

    const uint64_t second = 19200000;
    uint64_t at = 0;
    auto after = [&](std::vector<std::pair<unsigned, std::function<void()>>> what) { at = now; world = [what, &at] { for (auto &w : what) if (now - at >= w.first * second / 10) w.second(); }; };
    assert(!surface_sleep_waking());
    readings = 7; reading[0] = 30000; reading[1] = 38000;
    assert(lit() && surface_sleep_phase() == 0);
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    assert(!lit() && surface_sleep_phase() == 1);                                                       // round 82: dark as soon as the sleep is announced
    assert(told == "AWM" && strstr(lines, "drivers told of the sleep: sound 0 ms, Wi-Fi 0 ms, 5G 0 ms") && !surface_sleep_waking());   // sound first, the modem last
    surface_sleep_report(); assert(!strstr(lines, "not asleep"));                                       // just announced: nothing to say
    now += 12 * second; armcpu_halt_calls = armcpu_halt_calls + 2; armcpu_quiesce_calls = armcpu_quiesce_calls + 1;
    surface_sleep_report(); assert(strstr(lines, "announced 12 s ago and not asleep: kernel stopping cores 1, cores asked 2, got there 1,"));
    after({}); assert(sleepFor(60) == 60 && gLast == Nothing);                                          // nothing happens
    // Back with nobody there: dark, nothing told. Then the key (it has to be seen up first), and macOS is told until it says it is awake.
    world = [] {}; uint64_t ms = 100000; claims.clear(); active = 0; padWoke = 0;
    auto steps = [&](unsigned n) { for (unsigned i = 0; i < n; ++i) { ms += 25; afterWake(ms); } };
    steps(80); assert(!lit() && !active && claims.empty() && !strstr(lines, "telling macOS"));
    assert(surface_sleep_waking() && told == "AWM");                                                    // back, dark: the display is told so; the drivers not yet
    { const size_t had = strlen(lines); surface_sleep_report(); assert(strlen(lines) == had); }       // back from sleep: no "not asleep" line
    press(true); steps(1); assert(lit() && active == 1 && claims.size() == 1 && claims[0] == "power key" && padWoke == 1); press(false);
    steps(60); assert(active == 4 && claims.size() == 1 && padWoke == 1);                               // twice a second
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0); const unsigned told = active; steps(40); assert(active == told && !gDark && lit());
    assert(::told == "AWMawm" && strstr(lines, "drivers told to go on") && surface_sleep_waking() && gCharge.due);     // fully awake: now, and for three seconds the display still
    // What the sleep cost: nothing is said on the old reading; the first new one gives the line (a minute and more asleep, on the battery).
    charge(false); assert(!strstr(lines, "battery 30000"));
    readings = 8; reading[0] = 29985; charge(false);
    assert(strstr(lines, "Surface sleep: battery 30000 -> 29985 of 38000 mWh in ") && strstr(lines, " mW an hour\n") && !gCharge.due);
    now += 4 * second; assert(!surface_sleep_waking());
    // Back by the cover: told at once. macOS never answering ends the telling after ten seconds, with a line.
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0); steps(4); assert(active == told);                        // announced, not asleep
    pin(2, false); after({{42, [] { pin(2, true); }}}); assert(sleepFor(60) == 4 && gLast == Cover && lit()); world = [] {};
    claims.clear(); active = 0; steps(1); assert(active == 1 && claims.size() == 1 && claims[0] == "cover" && padWoke == 3);   // the pad: at the key, at macOS's own notice, now
    steps(500); assert(active == 20 && strstr(lines, "has not said it is fully awake ten seconds after the cover (20 times told)"));
    // Dark again by itself, cover closed meanwhile: opening it tells.
    pin(2, false); after({}); assert(sleepFor(3) == 3 && gLast == Nothing && !lit()); active = 0; steps(10); assert(!active); pin(2, true); steps(1); assert(active == 1 && lit());
    ::told.clear(); reading[2] = 1;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillNotSleep, nullptr, nullptr, 0); claims.clear(); active = 0;
    assert(::told == "awm");
    readings = 9; charge(false); assert(strstr(lines, "(external power 0 then 1)"));                    // charging at the end: no rate
    lines[0] = 0;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    after({{35, [] { press(true); }}, {37, [] { press(false); }}}); assert(sleepFor(60) == 3 && gLast == Key);
    press(true); after({{20, [] { press(false); }}, {50, [] { press(true); }}}); assert(sleepFor(60) == 5 && gLast == Key); press(false);   // still down from before
    after({{24, [] { press(true); }}, {25, [] { press(false); }}}); assert(sleepFor(60) == 2 && gLast == Key);                             // a tap of a tenth of a second
    pin(2, false); after({{42, [] { pin(2, true); }}}); assert(sleepFor(60) == 4 && gLast == Cover);    // slept by closing it
    after({{20, [] { pin(2, false); }}, {80, [] { pin(2, true); }}}); assert(sleepFor(60) == 8 && gLast == Cover);                          // closing alone does not wake
    after({{11, [] { pin(43, false); }}}); assert(sleepFor(60) == 1 && gLast == Touch);
    after({}); assert(sleepFor(20) == 20);                                                              // the pin was busy all along: not a touch
    pin(43, true); pin(2, false); after({{11, [] { pin(43, false); }}}); assert(sleepFor(20) == 20);    // the closed cover presses on the screen
    pin(43, true); pin(2, true); world = [] {};
    // Round 82: the Surface controller's wake line (pin 71). It counts only while the cover's driver says the events are held back.
    assert(surface_sleep_phase() == 2 && surface_sleep_count() == gSleeps);
    after({{15, [] { pin(71, true); }}}); assert(sleepFor(5) == 5 && gLast == Nothing); pin(71, false); // not held back: the line means nothing
    regs[0x0f100000 + 71 * 0x1000] = 0x200; surface_sleep_held(1);                                     // the pin is an output here: not what was expected, left alone
    after({{15, [] { pin(71, true); }}}); assert(sleepFor(4) == 4 && gLast == Nothing); pin(71, false);
    regs[0x0f100000 + 71 * 0x1000] = 0x3; surface_sleep_held(1);                                       // an input with a pull: taken
    { const uint32_t before = surface_sleep_count();
      after({{15, [] { pin(71, true); }}}); assert(sleepFor(60) == 1 && gLast == Keys && !lit() && surface_sleep_count() == before + 1); }   // it ends the sleep, in the dark
    world = [] {}; claims.clear(); active = 0;
    steps(40); assert(!active && !lit() && claims.empty());                                             // the battery's event: nobody is told, the panel stays dark
    surface_sleep_person(); steps(1);                                                                   // a key: a person, told like the power key
    assert(active == 1 && lit() && claims.size() == 1 && claims[0] == "keyboard cover");
    after({}); assert(sleepFor(4) == 4 && gLast == Nothing && !lit());                                  // high since before the wait: that event is not new
    pin(71, false); after({{5, [] { pin(71, true); }}, {8, [] { pin(71, false); }}, {25, [] { pin(71, true); }}}); assert(sleepFor(9) == 0 && gLast == Keys);
    steps(20); assert(active == 1);                                                                     // the person of the sleep before does not count for this one
    pin(71, false); pin(2, false); after({{15, [] { pin(71, true); }}}); assert(sleepFor(4) == 4 && gLast == Nothing);   // not through a closed cover
    pin(2, true); pin(71, false); world = [] {}; claims.clear(); active = 0;
    // Round 87: the cover's reports come to the serial port with the display off. One that is heard ends the sleep, and is a person.
    after({{15, [] { coverWords = 1; }}}); assert(sleepFor(60) == 1 && gLast == Keys && lit());
    steps(1); assert(active == 1 && lit() && claims.size() == 1 && claims[0] == "keyboard cover");
    after({}); assert(sleepFor(4) == 4 && gLast == Nothing);                                            // noise and other messages: it goes on
    after({{15, [] { coverWords = 2; }}}); assert(sleepFor(60) == 1 && gLast == Keys);
    coverWords = 0; pin(2, false); after({{15, [] { coverWords = 5; }}}); assert(sleepFor(4) == 4 && gLast == Nothing);   // not through a closed cover
    pin(2, true); coverWords = 0; regs[0x0f100000 + 71 * 0x1000] = 0x200; surface_sleep_held(1);       // the line unusable: the serial port alone
    after({{15, [] { pin(71, true); }}}); assert(sleepFor(4) == 4 && gLast == Nothing); pin(71, false);
    after({{15, [] { coverWords = 3; }}}); assert(sleepFor(60) == 1 && gLast == Keys);
    coverWords = 0; regs[0x0f100000 + 71 * 0x1000] = 0x3; surface_sleep_held(0); world = [] {}; claims.clear(); active = 0;
    after({{15, [] { coverWords = 7; }}}); assert(sleepFor(4) == 4 && gLast == Nothing); coverWords = 0;  // nothing told to the controller: not looked at
    gLast = Keys; sleepWake(nullptr, nullptr, kIOMessageSystemWillPowerOn, nullptr, nullptr, 0); assert(claims.empty());   // claimed only when a person's report has come
    gLast = Nothing;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillPowerOn, nullptr, nullptr, 0); assert(claims.empty());
    gLast = Key; sleepWake(nullptr, nullptr, kIOMessageSystemWillPowerOn, nullptr, nullptr, 0); assert(claims.size() == 1 && claims[0] == "power key");
    sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0); assert(active == 1 && strstr(lines, "woken by power key"));
    {
        CoverWatch c;
        for (uint64_t t = 0; t < 9000; t += 100) { c.look(true, t); assert(!c.due(t)); }                 // never seen open: nothing
        c.look(false, 9000); assert(!c.due(9000));
        for (uint64_t t = 9100; t < 60000; t += 100) c.look(true, t);                                    // closed while the desktop comes up, and kept closed
        c.look(true, 60025); assert(c.due(60025) && !c.due(60050));                                      // acted on as the minute ends, once
        c.look(false, 61000); c.look(true, 61025); assert(!c.due(63025)); c.look(false, 63030); assert(!c.due(63030));       // closed for less than two seconds
        c.look(true, 63050); assert(!c.due(65050) && c.due(65051));
        c.look(false, 66000); c.reset(); c.look(true, 70000); assert(!c.due(99000));                     // closed through a sleep: no second one
    }
    sleepNow("cover"); assert(!asleepCalls); now += 6 * second; sleepNow("cover"); assert(asleepCalls == 1);                                // not right after waking
    // Round 84: the display's own sleep. The backlight's service says macOS asked for no light, and for some again.
    assert(lit()); surface_sleep_light(0); assert(!lit()); surface_sleep_light(0); assert(!lit());
    steps(200); assert(!lit());                                                                         // and stays out through the look after a wake (boots 65 and 67: it did not)
    surface_sleep_light(1); assert(lit()); surface_sleep_light(1); assert(lit()); steps(4); assert(lit());
    surface_sleep_light(0); sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0); assert(!lit());     // dark already when the system's sleep comes
    sleepWake(nullptr, nullptr, kIOMessageSystemWillNotSleep, nullptr, nullptr, 0); assert(lit());
    assert(strstr(lines, "panel light out for the display's own sleep (1 times)") && strstr(lines, "panel light on again for the display's own sleep (1 times)"));
    surface_sleep_light(2); assert(lit());                                                              // a key while it is lit: nothing
    surface_sleep_light(0); assert(!lit());
    now += second / 15; surface_sleep_light(2); assert(!lit());                                         // the key that gave the command goes up (boot of build bd6694d)
    for (unsigned n = 0; n < 18; ++n) { now += second / 10; surface_sleep_light(2); assert(!lit()); }   // a finger still leaving the pad
    now += second; surface_sleep_light(2); assert(lit() && strstr(lines, "on again, by a key, the pad or a touch,"));    // the brightness did not come: a key does it
    surface_sleep_light(0); for (unsigned n = 0; n < 45; ++n) { now += second / 10; surface_sleep_light(2); } assert(lit());     // somebody who does not stop is there
    surface_sleep_light(0); sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0); surface_sleep_light(2); assert(!lit());     // not while the system goes to sleep
    sleepWake(nullptr, nullptr, kIOMessageSystemWillNotSleep, nullptr, nullptr, 0); assert(lit());
    surface_display_off = 0; surface_sleep_light(0); assert(lit()); surface_display_off = 1;           // switched off: the light stays
    // A sleep called off: the light that went out at the announcement is on again.
    assert(lit()); sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0); assert(!lit());
    sleepWake(nullptr, nullptr, kIOMessageSystemWillNotSleep, nullptr, nullptr, 0); assert(lit() && surface_sleep_phase() == 0 && strstr(lines, "the controller's line: display told off 0"));

    // 2026-12-29, the wait with interrupts (SurfaceWakes.h) and the rest of the machine off (SurfaceSave.cpp). Level 0 until here: nothing was
    // set up, and what is switched off was asked at every sleep (its own level said nothing to do).
    assert(!gWakes.tried && lineOn.empty() && !saved.empty() && saved.find("dd") == std::string::npos);
    { // the level comes with nothing of it: no line at the distributor to be had
        press(false); shareFails = true; saveLevel = 1; saved.clear(); lines[0] = 0;
        sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
        assert(gWakes.tried && !gWakes.pinLine && !gWakes.keyLine && saved.empty());
        world = [] {}; press(false); after({{35, [] { press(true); }}, {37, [] { press(false); }}}); assert(sleepFor(60) == 3 && gLast == Key && saved == "du" && gWakes.looks > 100);
        sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0); assert(saved == "dur");
        shareFails = false; gWakes = Wakes{};
    }
    regs[0x0c42a000 + 4 * 77] = 0; regs[wakeCfg] = 0xc; keyRegs = {{0x11, 0x3f}, {0x12, 0x05}, {0x13, 0x85}, {0x15, 0x01}};
    regs[0x0f100000 + 2 * 0x1000 + 8] = 0x2c0; regs[0x0f100000 + 43 * 0x1000 + 8] = 0xe2; regs[0x0f100000 + 71 * 0x1000 + 8] = 0;
    const auto keyAtRest = keyRegs; lines[0] = 0;
    sleepWake(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    assert(gWakes.pinLine && gWakes.keyLine && !lineOn[240] && !lineOn[778]);                           // masked while awake
    assert(strstr(lines, "interrupts for the wait: pins 1, power key 1 (its channel 77 is this side's), the wake-up controller's setting for it c"));
    auto asBefore = [&] { return keyRegs == keyAtRest && !lineOn[240] && !lineOn[778] && regs[0x0f100000 + 2 * 0x1000 + 8] == 0x2c0 && regs[0x0f100000 + 43 * 0x1000 + 8] == 0xe2 && !regs[0x0f100000 + 71 * 0x1000 + 8] && !regs[channel + 0x100]; };
    // Nothing happens for a minute: ten looks a second, no more. Then each of the reasons, seen by its interrupt within a millisecond or so.
    world = [] {}; press(false); after({}); assert(sleepFor(60) == 60 && gWakes.looks == 540 && gLast == Nothing && !gWakes.calls[0] && !gWakes.calls[1] && asBefore());
    auto by = [&](uint32_t reason, unsigned line) { return gLast == reason && gWakes.first == 1 && gWakes.calls[line] && asBefore(); };
    world = [] {}; press(false); after({{35, [] { press(true); }}, {36, [] { press(false); }}}); assert(sleepFor(60) == 3 && by(Key, 1));
    pin(2, false); world = [] {}; press(false); after({{42, [] { pin(2, true); }}}); assert(sleepFor(60) == 4 && by(Cover, 0));
    world = [] {}; press(false); after({{20, [] { pin(2, false); }}, {80, [] { pin(2, true); }}}); assert(sleepFor(60) == 8 && by(Cover, 0) && gWakes.calls[0] == 2 && gWakes.idle[0] == 1);   // closing alone does not wake
    world = [] {}; press(false); after({{11, [] { pin(43, false); }}}); assert(sleepFor(60) == 1 && by(Touch, 0)); pin(43, true);
    pin(2, false); world = [] {}; press(false); after({{11, [&] { pin(43, now - at >= 15 * second / 10); }}}); assert(sleepFor(20) == 20 && gLast == Nothing && gWakes.calls[0] == 1 && asBefore());   // the closed cover presses on the screen
    pin(2, true); surface_sleep_held(1);                                                               // with the cover's port to be emptied: fifty looks again
    world = [] {}; press(false); after({{15, [] { pin(71, true); }}}); assert(sleepFor(60) == 1 && by(Keys, 0) && gWakes.looks > 60); pin(71, false); surface_sleep_held(0);
    // The wake-up controller keeps the key's interrupt back: the look sees the key, and the log says so.
    keyGate = false; world = [] {}; press(false); after({{35, [] { press(true); }}, {38, [] { press(false); }}}); assert(sleepFor(60) == 3 && gLast == Key && gWakes.first == 2 && !gWakes.calls[1] && asBefore()); keyGate = true;
    lines[0] = 0; saved.clear(); gWakes.report(); assert(strstr(lines, "power key 0 times (0 without; set up 0)") && strstr(lines, "seen by a look"));
    // A line that calls without end is switched off after two hundred times, and the looks go on, fifty a second.
    stormy = true; world = [] {}; press(false); after({{35, [] { press(true); }}, {37, [] { press(false); }}}); assert(sleepFor(60) == 3 && gLast == Key && gWakes.calls[0] == Wakes::kMost && !gWakes.pinsLive && asBefore()); stormy = false;
    // The power chip does not answer: the key by the look, everything as it was.
    nack = true; world = [] {}; press(false); after({{25, [] { nack = false; }}, {35, [] { press(true); }}, {37, [] { press(false); }}}); assert(sleepFor(60) >= 3 && gLast == Key && gWakes.keyWhy == -1 && !gWakes.keyLive && asBefore());
    // A line that calls while the system runs is masked and counted.
    lineOn[240] = true; lineCall[0].call(lineCall[0].with); assert(!lineOn[240] && gWakes.awake == 1);
    world = [] {}; saveLevel = 0; sleepWake(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0); assert(saved == "dudur");
    // The key's channel is another owner's: only the pins.
    gWakes = Wakes{}; regs[0x0c42a000 + 4 * 77] = 3; gWakes.prepare(gKeyChannel); assert(gWakes.pinLine && !gWakes.keyLine); regs[0x0c42a000 + 4 * 77] = 0;

    // A supply: on, voltage, full strength, in that order, in the second set, and the set given back.
    auto put16 = [](uint32_t o, uint16_t v) { uint32_t &w = regs[0x81c60000 + (o & ~3u)]; w = o & 2 ? (w & 0xffff) | uint32_t(v) << 16 : (w & 0xffff0000) | v; };
    regs[0x81c60004] = 0x0c0330db; put16(8, 4); put16(10, 0); put16(12, 0x200); put16(14, 1);
    memcpy(&regs[0x81c60000 + 144], "L2F_", 4); memcpy(&regs[0x81c60000 + 148], "E0\0\0", 4); regs[0x81c60000 + 144 + 16] = 0x40300;
    regs[0x18920000] = 3u << 16;
    assert(surface_rail_on("L2F_E0", 936) == -3); regs[sets + 672 + 0x28] = 1;                          // busy; free
    written.clear(); assert(surface_rail_on("L2F_E0", 936) == 0 && surface_rail_on("L9Z_E0", 936) == -2 && surface_rail_on("L2F_E0", 5000) == -1);
    std::vector<uint32_t> sent; for (auto &w : written) for (unsigned c = 0; c < 3; ++c) if (w.first == sets + 672 + 24 * c + 0x38 || w.first == sets + 672 + 24 * c + 0x3c) sent.push_back(w.second);
    assert((sent == std::vector<uint32_t>{0x40304, 1, 0x40300, 936, 0x40308, 7}) && !(regs[sets + 4] & 2));

    // A shared supply's level, asked for and taken back: one request for all drivers, so it stays when a second one has asked.
    put16(14, 2); put16(12, 0x200); memcpy(&regs[0x81c60000 + 168], "mxc.", 4); memcpy(&regs[0x81c60000 + 172], "lvl\0", 4); regs[0x81c60000 + 168 + 16] = 0x30050; regs[0x81c60000 + 168 + 20] = 8;
    regs[0x81c60000 + 144 + 0x200] = 64u << 16; regs[0x81c60000 + 148 + 0x200] = 256u << 16 | 128;       // levels 0 (off), 64, 128, 256
    auto word = [&] { uint32_t v = 99; for (auto &w : written) if (w.first == sets + 672 + 0x3c) v = w.second; written.clear(); return v; };
    written.clear(); assert(surface_level_off("mxc.lvl") == 1 && written.empty() && surface_level_off("none.lvl") == -2);        // never asked for
    assert(surface_level_on("mxc.lvl", 256) == 0 && word() == 3 && surface_level_off("mxc.lvl") == 0 && word() == 0 && surface_level_off("mxc.lvl") == 1 && word() == 99);
    assert(surface_level_on("mxc.lvl", 256) == 0 && surface_level_on("mxc.lvl", 256) == 0 && word() == 3 && surface_level_off("mxc.lvl") == 1 && word() == 99);

    regs[box] = 0x4d41494c; regs[box + 4] = 1; regs[box + 52] = 0x100; regs[box + 56] = 0x200; claims.clear();
    assert(surface_aoss_send("{class: gpu, res: acd, val: 1}") == 0 && surface_aoss_send("{class: gpu, res: acd, val: 1}") == 0 && claims.size() == 2);

    // 2026-12-28, the wide look for the volume buttons (switch keys): every block of the arbiter's table, its status byte, read only.
    // Without the switch nothing of it: the table was read above with the switch off.
    assert(!gBlocks && !gBlockCount);
    keysOn = 1;
    regs[0x0c403000 + 4 * 100] = 0x18d; regs[0x0c403000 + 4 * 101] = 0x28f; regs[0x0c403000 + 4 * 102] = 0x061; regs[0x0c403000 + 4 * 103] = 0x3a0;
    regs[0x0c403000 + 4 * 104] = 0x28f; regs[0x0c42a000 + 4 * 104] = 2;                                 // the same block again, another owner's channel
    blocks[100] = {{0x10, 1}, {4, 0x10}, {5, 0x23}}; blocks[101] = {{0x10, 1}, {4, 0x10}, {5, 0x23}}; blocks[102] = {{0x10, 0}, {4, 0x30}, {5, 1}};
    lines[0] = 0;
    assert(findKey() && gKeyChannel == 0x20 * 77 && gLineCount == 0);
    // Blocks: 0/13 (twice in the table: one), 1/13, 1/8d, 2/8f (twice: one, read through this side's channel), 0/61, 3/a0.
    assert(gBlockCount == 6 && strstr(lines, "watching 0 lines"));
    for (uint32_t i = 0; i < gBlockCount; ++i) if (gBlocks[i].chip == 2) assert(gBlocks[i].channel == 0x20 * 101);
    const size_t before = written.size();
    uint64_t t = 500000;
    auto turns = [&](unsigned n, std::function<void(unsigned)> each = [](unsigned) {}) { for (unsigned i = 0; i < n; ++i) { each(i); t += 25; watchBlocks(t); } };
    // Twenty seconds of learning: block 0/61 changes at every turn and is left out; what gives no answer is asked once.
    turns(800, [](unsigned i) { blocks[102][0x10] = uint8_t(i & 1); if (i == 300) blocks[100][0x10] = 0; if (i == 420) blocks[100][0x10] = 1; });
    assert(strstr(lines, "the wide look for the volume buttons begins: 6 blocks") && !strstr(lines, ", block ") && gBlockAlone == 1 && gBlockMute == 2);   // 1/13 and 3/a0; 0/13 is the power key's own block and answers
    // After it a button held for three seconds is two lines of its block, with the block's kind; the block left out says nothing.
    turns(40); blocks[101][0x10] = 0; turns(120); blocks[101][0x10] = 1; turns(40, [](unsigned i) { blocks[102][0x10] = uint8_t(i & 1); });
    assert(strstr(lines, "Surface sleep: power chip 2, block 8f (kind 10, 23): status 1 -> 0\n") && strstr(lines, "Surface sleep: power chip 2, block 8f (kind 10, 23): status 0 -> 1\n"));
    assert(gBlockSaid == 2 && !strstr(lines, "block 61") && !strstr(lines, "block 8d (kind 10, 23): status"));
    // What was held while nothing is said (build aa133c7: the owner held the buttons then) is named when that time is over.
    assert(strstr(lines, "Surface sleep: power chip 1, block 8d (kind 10, 23): changed 2 times in the first 20 s, status 1 at their end\n"));
    assert(strstr(lines, "the first 20 s are over: 1 blocks change by themselves and are left out, 1 changed a few times; from now every change is said\n"));
    // Six lines a block, then no more of it; over after fifteen minutes, and then nothing is read.
    turns(400, [](unsigned i) { if (i % 40 == 0) blocks[100][0x10] ^= 1; });
    assert(gBlockSaid == 8 && strstr(lines, "block 8d (kind 10, 23): status 0 -> 1; not said again") && !gBlocksOver);
    t += 15 * 60000; turns(1);
    assert(gBlocksOver && strstr(lines, "the wide look for the volume buttons is over: 8 changes said; of 6 blocks 2 gave no answer and 1 change by themselves"));
    const size_t reads = written.size(); turns(50); assert(written.size() == reads);
    // Nothing but reads went to the chips: every word written was a read command to a channel of the arbiter's read side.
    for (size_t i = before; i < written.size(); ++i) assert(written[i].first >= 0x0c4c0000 && written[i].first < 0x0c500000 && written[i].second >> 27 == 1);

    // 2026-12-28, the volume button for macOS (switch vol). Without the switch nothing was looked for above.
    assert(!gButtonChannel && !gButtonsClient && volumeReports.empty());
    keysOn = 0; volOn = 3; gBlockCount = 0;
    // Chip 1, block 0x8d, twice in the table: channel 100 of the table above, and 110, another owner's. At rest it reads 1.
    regs[0x0c403000 + 4 * 110] = 0x18d; regs[0x0c42a000 + 4 * 110] = 2; regs[0x0c403000 + 4 * 111] = 0x048;
    blocks[111] = {{0x10, 0}, {4, 7}, {5, 9}}; blocks[100] = {{0x10, 1}, {4, 0x10}, {5, 0x13}, {0x40, 0}, {0x42, 0}, {0x46, 0x80}};
    lines[0] = 0;
    assert(findKey() && gButtonChannel == 0x20 * 100);
    assert(strstr(lines, "volume buttons: the one by the power key on channel 100 (status 1) is volume up; the other one on channel 0 (status ffffffff)"));
    const size_t volumeFrom = written.size();
    auto presses = [&](unsigned n) { for (unsigned i = 0; i < n; ++i) { t += 25; buttons(t); } };
    // The device for macOS is not there at first (its class is not ready): asked for again five seconds on, six times at most.
    volumeDevice = false; presses(10); assert(!gButtonsClient && gButtonTries == 1 && strstr(lines, "the input device for macOS: not made (try 1)"));
    volumeDevice = true; presses(220); assert(gButtonsClient && gButtonTries == 2 && volumeReports.empty());
    // A press of 0.9 s and one held for 6.2 s. Chip 0's block 0x48, which pulses by itself (boot 46), is nobody's button.
    blocks[100][0x10] = 0; presses(35); blocks[100][0x10] = 1; presses(200); blocks[111][0x10] = 0x40; presses(8); blocks[111][0x10] = 0; presses(8);
    assert((volumeReports == std::vector<uint8_t>{1, 0}));
    blocks[100][0x10] = 0; presses(248); blocks[100][0x10] = 1; presses(40);
    assert((volumeReports == std::vector<uint8_t>{1, 0, 1, 0}) && strstr(lines, "volume buttons: up 1 down 0 (status 0 ffffffff): macOS took it"));
    // A report macOS does not take is given again at the next look; a button down when a sleep comes is let go for macOS.
    volumeTaken = false; blocks[100][0x10] = 0; presses(4); assert(volumeReports.size() == 4 && gButtons.sent == 0);
    volumeTaken = true; presses(1); assert(volumeReports.size() == 5 && volumeReports.back() == 1);
    buttonsRest(); assert(volumeReports.size() == 6 && volumeReports.back() == 0 && gButtons.sent == 0);
    presses(80); assert(volumeReports.size() == 6);                              // still held after the wake: not a press until it was let go
    blocks[100][0x10] = 1; presses(4); blocks[100][0x10] = 0; presses(4); assert(volumeReports.size() == 7 && volumeReports.back() == 1);
    blocks[100][0x10] = 1; presses(4);
    surface_volume_swap = 1; blocks[100][0x10] = 0; presses(4); assert(volumeReports.back() == 2); blocks[100][0x10] = 1; presses(4); surface_volume_swap = 0;     // turned round while the system runs
    // How the lines are set up is told once, a line a turn, and the power key's own block after them.
    assert(gLineCount >= 2);
    for (unsigned i = 0; i < 100; ++i) watchLines();
    assert(strstr(lines, "lines as set up (chip.line:kind/direction/pull/on=status):") && strstr(lines, " 1.6:13/0/0/80=1") && strstr(lines, "Surface sleep: the power key's block: kind "));
    { unsigned told = 0; for (const char *at = lines; (at = strstr(at, "the power key's block: kind ")); ++at) ++told; assert(told == 1); }
    // 2026-12-29, the other button: chip 11, line 5 on the arbiter's second bus, whose channels follow the first one's 200. The same place on
    // the first and the third bus is not it, and neither is the line on the second that moves by itself (chip 3, line 12).
    gButtonsClient = nullptr; gButtonTries = 0; surfaceButtons::rest(gButtons); gButtons.sent = 0; volumeReports.clear(); lines[0] = 0;
    regs[0x0c400008] = 100; regs[0x0c40000c] = 50;
    const struct { uint32_t channel, entry; } far[] = {{112, 0xb8c}, {210, 0xb8c}, {211, 0xb8c}, {212, 0x393}, {310, 0xb8c}};
    for (auto &f : far) { regs[0x0c403000 + 4 * f.channel] = f.entry; blocks[f.channel] = {{0x10, 1}, {5, 0x12}, {0x40, 0}, {0x42, 0}, {0x46, 0x80}}; }
    regs[0x0c42a000 + 4 * 210] = 2;                                              // named twice: this side's channel is the second
    assert(findKey() && !gFarChannel && strstr(lines, "the other one on channel 0 (status ffffffff)"));     // every day's switch: volume up alone
    volOn = 1; lines[0] = 0;
    assert(findKey() && gFarChannel == 0x20 * 211 && strstr(lines, "the other one on channel 211 (status 1)"));
    blocks[100][0x10] = 1; presses(40);
    auto far2 = [&](unsigned channel) { blocks[channel][0x10] = 0; presses(20); blocks[channel][0x10] = 1; presses(20); };
    for (int i = 0; i < 6; ++i) { far2(212); far2(210); far2(310); far2(112); }
    assert(volumeReports.empty());
    far2(211); assert((volumeReports == std::vector<uint8_t>{2, 0}));
    far2(100); assert((volumeReports == std::vector<uint8_t>{2, 0, 1, 0}));
    regs[0x0c400008] = regs[0x0c40000c] = 0;
    // Nothing but reads went to the chips for all of it.
    for (size_t i = volumeFrom; i < written.size(); ++i) assert(written[i].first >= 0x0c4c0000 && written[i].first < 0x0c500000 && written[i].second >> 27 == 1);
    puts("PASS: sleep: cover, touch, power key, the controller's line and a person at the keys, light (out when announced), time; the drivers told, the battery before and after; supplies and mailbox; the wide look for the volume buttons; the volume buttons for macOS, and the other one on another bus");
}
