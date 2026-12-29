// SPDX-License-Identifier: BSD-2-Clause-Patent
// System sleep (boot argument platform-sleep=1). macOS puts its programs and drivers to sleep, the kernel turns five cores off and the CPU driver
// lets the last one wait (ArmCpu's platform sleep, patches/xnu/surface-platform-sleep.patch). This file says what ends the wait, and puts the
// panel's light out for its length: so a dark screen means that the machine really sleeps.
// - The wait looks fifty times a second (a tap on the key can be shorter than a tenth of a second) at the cover's magnet switch (pin 2, low when closed), the touchscreen's interrupt pin (43, low when it
//   has something to say) and the power key (PMK8850, real-time status). No interrupt has to be set up for that. platform-sleep-wake-after=N
//   ends it after N seconds in any case.
// - Asleep is asked for from the Apple menu, by a short press of the power key, or by closing the cover.
// The USB controllers, memory and the GPU stay powered, so nothing has to be started again; the disk driver's clock leaves the sleep out.
// - Since round 79 the drivers with something to do about a sleep are told when it is announced and when the system is fully awake
//   again (or the sleep is called off): the sound device stops playing (SurfaceAudio.cpp), Wi-Fi's radio goes off and comes back
//   (SurfaceWifiStack.cpp, the reference project's own way), the 5G modem rests (SurfaceModem.cpp). Each does nothing where its driver
//   does not run. The battery's reading before and after is logged, for what a sleep costs.
// - Round 82 (the owner, boot 61 of 2026-12-23: the screen took six or seven seconds to go dark after "Sleep", the keyboard cover's
//   keys did not end a sleep, and its light stayed on).
//   The panel's light now goes out when the sleep is announced: macOS takes those seconds before the cores stop (five of them
//   between the display's state going down and the sleep proper, with or without this port's drivers, boots 58 and 61), and until
//   then it only dimmed the light. A sleep called off puts it on again. surface-sleep-light=1: at the cores' stop, as before; 0: never.
//   The cover: the Surface controller is told that the display is off while the sleep lasts (SurfaceInput.cpp; Linux documents the
//   notice: events are then held back and the controller's wake line, pin 71, is high while one waits; on machines with a fixed
//   keyboard the keys' light goes out). The wait looks at that line too: high with the cover open ends the sleep "in the dark",
//   the cover's driver lets the events come, and only a report from the keys or the pad makes it a wake by a person
//   (surface_sleep_person); a battery event does not, and macOS goes back to sleep by itself. surface-cover-sleep=0: none of it.
// - Round 83, after boots 63 and 64 (2026-12-24, build 77363ed): the controller took "display off" (answer 0) and the panel went dark
//   at once, but the keys and the pad did not end a sleep and the wake line was never high (some 700 looks in 16 s). The first thing
//   after a wake by touch was a report from the cover, read before "display on" was told: this controller goes on sending the cover's
//   reports with the display off, and they wait in the serial port while the cores are off. So the wait also looks at that port:
//   more received words waiting than when it began end the sleep in the dark, the same way as the line (surface_cover_received until round 87,
//   SurfaceInput.cpp).
// - Round 84: the display's own sleep. When the display sleeps with the system awake (idle), macOS asks the backlight to go dark;
//   SurfaceBacklight.cpp answered with its least brightness, a hundredth, and the panel stayed lit. It now says so here, and the
//   panel's light goes out by the same pin as for a sleep; the next brightness above nothing puts it on again
//   (surface_sleep_light). Should that brightness not come, a report from the keys, the pad or the touchscreen while the system is awake puts it on
//   as well (SurfaceInput.cpp), and so does every wake from a sleep. sudo sysctl kern.surface_display_off=0 (surface_backlight_ctl.c):
//   as before, from then on. Only where this driver runs (platform-sleep=1).
//   Boots 65 and 67 (2026-12-24, build 93c9457): the light went out when asked (after idling, and by pmset displaysleepnow) and was on again within a moment, at
//   its least brightness: the look that follows a wake (afterWake) lights the panel whenever no sleep of the system is under way.
//   Round 85: it leaves the panel alone while the display itself sleeps.
//   Boot of build bd6694d (2026-12-24): out, and on again 69 ms later "by a key, the pad or a touch": the release of the Enter key that
//   had given the command. Round 86: a report counts from a second and a half after the light went out, and only the first after a pause.
// - Round 87 (boot of build e08db67, 2026-12-24): the machine slept, and was woken again after less than a second every time, by one word in the cover's serial
//   port; the same single word had ended every sleep with the cover open since round 83, and lay there through 78 s with it closed. A line error leaves
//   such a word and ends the receiver's command, so nothing after it was seen either. The wait now receives as the driver does and
//   looks at what comes: only a report of the keys or the pad (sam_listen) ends the sleep. The controller sends it again when it is not
//   acknowledged, so the driver gets it after the wake. And nobody tells the controller "display on" in the dark any more unless
//   its line asks for it: that was the keys' light coming on every few seconds. While only the display sleeps the keys' light is out too.
// - Round 86, the same boot: with Wi-Fi joined none of three sleeps came about before the owner touched the machine, 17 to 25 seconds after
//   each was announced. The kernel had told its clients and waited for the power daemon, which itself waits up to 28 seconds for a
//   client of its own that does not answer (boot 64: "PM response took 28012 ms (110, powerd)", after which the machine slept). The kernel has a
//   setting for how long it waits, kern.pmtimeout, 30 seconds when 0; everybody else had answered within 1.2 seconds. It is set to 6
//   here unless a boot argument did. sudo sysctl kern.pmtimeout=30: as before. Who did not answer is then in the log ("PM notification timeout").
// - 2026-12-29, kern.surface_sleep_save (SurfaceSave.cpp; not run on the machine yet): what else is switched off for the length of the wait, and
//   the wait itself in the firmware's rest state with interrupts for the pins and the key (SurfaceWakes.h). With 0 everything here is as before.
// Pins, switch and key: Linux glymur.dtsi, pmk8850.dtsi, pinctrl-glymur.c, spmi-pmic-arb.c (version 8), pm8941-pwrkey.c, and the Omarchy device
// tree for this model. The order of the sleep and wake calls: UniXNU-sheng's ShengSleep.cpp.
#include "SurfaceButtons.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#ifndef SURFACE_SLEEP_TEST
// The words of the log lines stay out of the kernel's constant text, which is short of room (SurfaceAudio.cpp tells why).
#pragma clang diagnostic ignored "-Wformat-security"
#define IOLog(words, ...) do { if (0) (IOLog)(words, ##__VA_ARGS__); static char surface_words_[] __attribute__((section("__DATA,__data"))) = words; (IOLog)(surface_words_, ##__VA_ARGS__); } while (0)
#endif

// ArmCpuSleep.h of the CPU driver, whose headers are not in reach here; sizes as its own test has them.
struct armcpu_sleep_board {
    void (*prepare)(void);
    int (*should_wake)(uint32_t intid);
    void (*restore)(void);
    const uint32_t *wake_spis;
    uint32_t wake_spi_count;
    void (*tick)(void);
    uint32_t tick_s;
};
extern uint32_t gSleepAckTimeout;                          // IOServicePM.cpp, kern.pmtimeout, seconds
struct armcpu_sleep_stats {
    uint32_t phase, entries, spurious, last_intid, last_reason, cpu_off_failures;
    uint64_t asleep_ticks;
    uint32_t masked, ticks, unarmed;
};
static_assert(sizeof(armcpu_sleep_board) == 56 && sizeof(armcpu_sleep_stats) == 48, "not the CPU driver's layout");

extern "C" {
// SurfaceUsbInput.cpp: an input device that is not on USB, and one report of it (the volume buttons, SurfaceButtons.h).
void *surface_hid_publish(const char *name, uint32_t vendor, uint32_t product, uint32_t location, const uint8_t *descriptor, uint32_t length, uint32_t longest,
                          bool (*output)(void *context, void *client, const uint8_t *bytes, uint32_t length), void *context);
extern int surface_volume_swap;                             // surface_optim_ctl.c: kern.surface_volume_swap
bool surface_hid_report(void *client, const uint8_t *bytes, uint32_t length);
uint32_t surface_cover_listen(int begin, uint32_t heard[4]);   // SurfaceInput.cpp: reports of the cover's keys and pad heard on its serial port since `begin`; register access only
extern int armcpu_sleep_register(const struct armcpu_sleep_board *board);
extern volatile struct armcpu_sleep_stats armcpu_sleep_stats;
extern volatile int32_t armcpu_sleep_last_cpu_off_rc;
extern volatile uint32_t armcpu_quiesce_calls, armcpu_halt_calls;   // ArmCpu.cpp: cores the kernel asked to stop, cores that got as far as stopping
extern boolean_t ml_is_quiescing(void);
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern volatile uint64_t surface_slept_ticks;               // YogaUsbTransport.cpp: left out of the disk driver's time
void surface_sleep_probe(void);
void surface_sleep_report(void);
void surface_sleep_actions_report(void);                   // SurfaceBusy.cpp
unsigned surface_usb_disk_ports(uint32_t out[3]);          // YogaUsbTransport.cpp
unsigned surface_idle_row(unsigned index, char *row, unsigned size);   // SurfaceIdle.cpp
int surface_temperature(int gpu);                          // YogaAdrenoRuntime.cpp: tenths of a degree, or below zero
unsigned surface_switch_get(const char *name, unsigned otherwise);     // SurfaceWifiStack.cpp: surface-on / surface-<name>
void surface_trackpad_woke(void);                          // SurfaceTrackpad.cpp
void surface_audio_sleep(int sleeping);                    // SurfaceAudio.cpp: 1 the sleep is announced, 0 awake again or called off
void surface_wifi_sleep(int sleeping);                     // SurfaceWifiStack.cpp
void surface_modem_sleep(int sleeping);                    // SurfaceModem.cpp
uint32_t surface_battery_reading(uint32_t out[4]);         // SurfaceBattery.cpp: readings so far; what is left, when full, on external power, unit (0 mWh, 1 mAh)
uint32_t surface_sleep_waking(void);
extern int cpu_number(void);
extern int armcpu_spi_share(uint32_t intid, void (*handler)(void *), void *context);      // ArmCpu.cpp: a level interrupt with a handler, and its mask at the distributor
extern int armcpu_spi_mask(uint32_t intid, bool masked);
int surface_save_set(int level);                           // SurfaceSave.cpp
int surface_save_level(void);
void surface_save_down(void);
void surface_save_up(void);
int surface_save_wait(void);
void surface_save_report(void);
}

namespace {
constexpr uint64_t kPins = 0x0f100000, kArbiter = 0x0c400000, kArbiterMap = 0x0c403000, kArbiterOwner = 0x0c42a000, kArbiterRead = 0x0c4c0000, kArbiterWrite = 0x0c900000,
                   kWakeup = 0x0b220000;
constexpr uint32_t kCover = 2, kLight = 18, kTouch = 43, kWakeLine = 71;   // 71: the Surface controller's wake line (the device tree's ssam_wakeup-int)
constexpr uint32_t kPowerKey = 0x1310, kPressed = 1u << 7;  // chip 0, block 0x13, real-time status; its power key bit
constexpr IOOptionBits kWakeEvent = 1;                      // kIOPMWakeEventSource (IOPMPrivate.h)
enum Reason : uint32_t { Nothing, Cover, Touch, Key, Keys };
const char *const kNames[] = {"nothing", "cover", "touch", "power key", "keyboard cover"};
const char *name(uint32_t reason) { return kNames[reason <= Keys ? reason : 0]; }

struct Page {
    volatile uint32_t *at = nullptr;
    bool open(uint64_t physical, uint32_t bytes)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        if (!map) return false;
        at = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        uint32_t v = 0;
        uint64_t esr = 0;
        if (yoga_safe_mmio_rd32(at, &v, &esr)) return true;
        IOLog("Surface sleep: %llx does not answer (%llx)\n", physical, esr);
        at = nullptr;
        return false;
    }
    uint32_t read(uint32_t offset) const { return at[offset / 4]; }
    void write(uint32_t offset, uint32_t v) const { at[offset / 4] = v; __asm__ volatile("dsb sy" ::: "memory"); }
};
Page gPins, gReads;
uint32_t gKeyChannel;                                       // where the arbiter reads the power key's block, 0: not found
volatile uint32_t gReason, gLast;                           // what asks for the wake; what ended the last sleep
bool gCoverClosed, gTouchReady, gKeyUp, gLightOff, gLineLow; // as the wait began, or since
volatile uint32_t gHeld, gPerson;                           // the controller was told the display is off (the cover's driver says); a person is at the cover's keys or pad
uint32_t gLightMode = 2, gLineLooks, gLineHigh, gHeard[4];
volatile bool gByReport;                                    // the last sleep was ended by a report of the cover's keys or pad
bool gLineUsable;                                           // pin 71 is what the device tree says, a plain input
uint32_t gLightWas;
uint64_t gBegan;
volatile uint32_t gSleeping, gSleeps, gHaltsBefore, gQuiescesBefore;
volatile uint32_t gDark, gLightDue;                         // the cores are back and macOS has not said it is fully awake; the light is still off
volatile uint64_t gAsked;
uint64_t gWoke;                                             // ms
struct Charge { uint32_t readings, left, full, external, unit; uint64_t at; bool due; } gCharge;      // the battery as the sleep was announced

uint64_t ticks() { uint64_t t = 0; __asm__ volatile("isb\n mrs %0, cntvct_el0" : "=r"(t)); return t; }
uint64_t rate() { uint64_t hz = 0; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz)); return hz; }
uint64_t milliseconds() { uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time(), &ns); return ns / 1000000; }
bool high(uint32_t pin) { return gPins.read(pin * 0x1000 + 4) & 1; }
volatile uint32_t gDisplayDark;                             // out for the display's own sleep, with the system awake (surface_sleep_light)
void lightOn() { gDisplayDark = 0; if (gLightDue) { gPins.write(kLight * 0x1000 + 4, gLightWas | 2u); gLightDue = 0; } }
// Panel light out: only if the pin is what the device tree says, an output that is high. Once for a sleep: the second call finds it out.
void lightOff()
{
    if (gLightDue) return;
    gLightWas = gPins.read(kLight * 0x1000 + 4);
    gLightOff = gLightMode && (gPins.read(kLight * 0x1000) & 0x23c) == 0x200 && (gLightWas & 2);
    if (gLightOff) { gPins.write(kLight * 0x1000 + 4, gLightWas & ~2u); gLightDue = 1; }
}

// A look for the volume buttons (2026-12-27; nothing reads them yet): the status byte the power key is a bit of has more bits,
// and on this family of power chips one of them is the second key input, which tablets wire to a volume button. Its other bits
// as last read, and how many changes have been logged.
uint32_t gKeyOthers = ~0u, gKeyLooks;
uint8_t gKeyByte;

// The second look (build abe7fc0, boot 35: the owner pressed both volume buttons and no other bit of that byte moved, so neither
// is the block's second key input). The firmware's tables give the two buttons as lines of the power chips (its button device,
// numbers 0x72 and 0x208, whose meaning is not known here); Linux's description of the reference board of this chip family has
// volume up on a line of the second power chip (glymur-crd.dtsi: pmh0101, line 6). So the lines of the first two chips are
// watched: their real-time status, read only, one line every 25 ms, and a change is said (24 at most). A button held for three
// seconds is seen. Nothing is written to any line.
// Build 9acee5b on the device (boot 38): 24 lines watched, and one button held for six seconds moved line 6 of the second chip
// (1 -> 0 -> 1: pressed is low), which is where Linux's reference board has volume up. The other button moved none of the 24, so
// the watch now takes the lines of the chips after those two as well (the same place in each, by Linux's descriptions of them).
struct Line { uint32_t channel; uint8_t chip, line, last, seen; };
Line gLines[96];
uint32_t gLineCount, gLineNext, gLineSaid;

// The third look (2026-12-28, switch keys). Build e534c46 on the device (boot 43): the same button moved the same line again (line 6
// of the second chip, low for 5.8 s) and the other button moved none of the lines watched; they were 96, which is all the list above
// holds, so lines the arbiter's table has after those were never looked at. And the second button need not be a line at all. So
// with the switch every block of every power chip in the arbiter's table is watched, not the lines alone: its real-time status
// byte (0x10, the same place in every kind of block), read only, 24 blocks every 25 ms, which is each block about once a second.
// Many blocks change by themselves (clocks, measurements, the charger). For the first twenty seconds nothing is said and a block
// that changes five times or more is left out for good; after that a change is said, with the block's kind (its registers 4 and
// 5), six times a block at most and 200 in all. A button held for three seconds is two lines of its block. The look ends by itself
// after fifteen minutes: it costs a few per cent of one core. Nothing is written to any chip. With the switch the 96 lines are
// not watched a second time.
// Build aa133c7 on the device (boot 44): the look began 62 s into the start and said nothing for its first twenty seconds, and the
// owner had been asked to wait one minute before holding the buttons: what he did fell into the time nothing is said (two changes
// are fewer than the five that leave a block out, so they were counted and not said). A block that changed a few times in those
// twenty seconds is now named when they are over, with how often and what it reads then, 24 blocks at most.
struct Block { uint32_t channel; uint8_t chip, block, last, seen, changes, said; };   // seen: 1 read, 2 gave no answer, 3 changes by itself
Block *gBlocks;
uint32_t gBlockCount, gBlockNext, gBlockSaid, gBlockAlone, gBlockMute;
uint64_t gBlocksFrom;
bool gBlocksOver, gBlocksLearnt;
constexpr uint32_t kBlocksATurn = 24, kBlocksLearnMs = 20000, kBlocksLookMs = 15 * 60000, kBlockOwn = 6, kBlocksAll = 200;

// The volume buttons for macOS (2026-12-28, switch vol; SurfaceButtons.h says where the one was found, that the other is not
// found yet, and what is decided from the status byte). Its channel comes from the arbiter's table with the power key's; read every 25 ms, read only.
// macOS gets them as an input device of their own with two usages, Volume Increment and Volume Decrement.
uint32_t gButtonChannel, gButtonTries, gButtonSaid;
surfaceButtons::State gButtons;
void *gButtonsClient;
uint64_t gButtonNext;
bool gButtonsOn;
// The other button (2026-12-29, SurfaceButtons.h): the lines of the chips on the arbiter's other buses. How each is set up is read once, a line
// a turn, and told; those that are inputs, switched on and high are then looked at, eight a turn, until one has been pressed twice.
struct Far { uint32_t channel; uint8_t bus, chip, line; };
Far gFar[160];
surfaceButtons::Quiet gFarQuiet[160];
uint32_t gFarCount, gFarAsked, gFarNext, gFarChannel, gFarLeft;

// One byte of a power chip's block through the arbiter's channel for reading. -1: no answer within a millisecond, or a refusal.
int readByte(uint32_t at, uint32_t address)
{
    if (!at) return -1;
    gReads.write(at, 1u << 27 | (address & 0xff) << 4);     // read a byte, long address
    const uint64_t end = ticks() + rate() / 1000;
    for (;;) {
        const uint32_t status = gReads.read(at + 8);
        if (status & 0x7e) return -1;
        if (status & 1) return static_cast<int>(gReads.read(at + 0x18) & 0xff);
        if (ticks() > end) return -1;
    }
}

int powerKey()
{
    const int byte = readByte(gKeyChannel, kPowerKey & 0xff);
    if (byte < 0) return -1;
    gKeyByte = static_cast<uint8_t>(byte);
    return (gKeyByte & kPressed) ? 1 : 0;
}

void farButton(uint64_t now)
{
    static char line[200];
    static uint32_t used;
    if (gFarChannel || !gFarCount) return;
    if (gFarAsked < gFarCount) {
        const Far l = gFar[gFarAsked++];
        const int kind = readByte(l.channel, 0x05), mode = readByte(l.channel, 0x40), on = readByte(l.channel, 0x46), status = readByte(l.channel, 0x10);
        if (kind >= 0 && mode >= 0 && on >= 0 && status >= 0) {
            used += static_cast<uint32_t>(snprintf(line + used, sizeof(line) - used, " %u.%u.%u:%x/%x/%x/%x=%x", l.bus, l.chip, l.line, kind, mode, readByte(l.channel, 0x42) & 0xff, on, status));
            if (!(mode & 3) && on & 0x80 && status & 1) gFar[gFarLeft++] = l;                      // the list closes up over the ones left out
        }
        if (used && (used > sizeof(line) - 44 || gFarAsked == gFarCount)) {
            IOLog("Surface sleep: lines on the other buses (bus.chip.line:kind/direction/pull/on=status):%s\n", line);
            used = 0;
        }
        if (gFarAsked == gFarCount) {
            gFarCount = gFarAsked = gFarLeft;
            IOLog("Surface sleep: volume buttons: the other one is one of %u lines, perhaps: press it twice, half a second each\n", gFarCount);
        }
        return;
    }
    for (uint32_t n = 0; n < 8 && n < gFarCount; ++n) {
        const uint32_t at = gFarNext++ % gFarCount;
        if (!surfaceButtons::learn(gFarQuiet, gFarCount, at, readByte(gFar[at].channel, 0x10), now)) continue;
        gFarChannel = gFar[at].channel;
        IOLog("Surface sleep: volume buttons: THE OTHER ONE: bus %u, chip %u, line %u, pressed twice: volume down from now on\n", gFar[at].bus, gFar[at].chip, gFar[at].line);
        return;
    }
}

// One turn for the volume buttons; `now` in ms.
void buttons(uint64_t now)
{
    if (!gButtonChannel) return;
    if (!gButtonsClient) {
        if (gButtonTries >= 6 || now < gButtonNext) return;
        gButtonNext = now + 5000;
        ++gButtonTries;
        gButtonsClient = surface_hid_publish("Surface Buttons", 0x045e, 0x7002, 0x20000060u, surfaceButtons::kDescriptor, sizeof(surfaceButtons::kDescriptor), 1, nullptr, nullptr);
        IOLog("Surface sleep: volume buttons: the input device for macOS: %s (try %u)\n", gButtonsClient ? "there" : "not made", gButtonTries);
        if (!gButtonsClient) return;
    }
    farButton(now);
    const int line = readByte(gButtonChannel, 0x10), other = gFarChannel ? readByte(gFarChannel, 0x10) : -1;
    const uint8_t byte = surfaceButtons::now(gButtons, line, other, surface_volume_swap != 1, now);
    if (byte == gButtons.sent) return;
    const bool taken = surface_hid_report(gButtonsClient, &byte, 1);
    if (gButtonSaid < 60) {
        ++gButtonSaid;
        IOLog("Surface sleep: volume buttons: up %u down %u (status %x): macOS %s\n", unsigned(byte & surfaceButtons::kUp),
              unsigned(byte >> 1 & 1u), line, taken ? "took it" : "did not take it");
    }
    if (taken) gButtons.sent = byte;
}
// Before a sleep and after a wake: nothing stays held.
void buttonsRest()
{
    surfaceButtons::rest(gButtons);
    if (!gButtonsClient || !gButtons.sent) return;
    const uint8_t none = 0;
    if (surface_hid_report(gButtonsClient, &none, 1)) gButtons.sent = 0;
}

// How the lines are set up, once, a line a turn (2026-12-28: the volume button further from the power key moves none of them, builds
// aa133c7 to bbe8316). A line whose input is not switched on reads the same whether its button is pressed or not, and this shows
// which are: each line's kind, direction (0x40), pull (0x42) and master switch (0x46), by Linux's pinctrl-spmi-gpio.c; read only.
// And the power key's own block, which has a second input (Linux's "resin", volume down on two boards of this family): its status and the bytes
// that switch its inputs' pulls (0x70 in the older kind).
void tellLines()
{
    static uint32_t next, used;
    static char line[200];
    if (next > gLineCount || !gLineCount) return;
    if (next < gLineCount) {
        const Line &l = gLines[next];
        const int kind = readByte(l.channel, 0x05);
        if (kind >= 0) used += static_cast<uint32_t>(snprintf(line + used, sizeof(line) - used, " %u.%u:%x/%x/%x/%x=%x", l.chip, l.line, kind, readByte(l.channel, 0x40) & 0xff,
                                                               readByte(l.channel, 0x42) & 0xff, readByte(l.channel, 0x46) & 0xff, readByte(l.channel, 0x10) & 0xff));
    }
    ++next;
    if (used && (used > sizeof(line) - 44 || next >= gLineCount)) {
        IOLog("Surface sleep: lines as set up (chip.line:kind/direction/pull/on=status):%s\n", line);
        used = 0;
        line[0] = 0;
    }
    if (next == gLineCount) {
        ++next;
        IOLog("Surface sleep: the power key's block: kind %x %x, status %x, 40-46: %x %x %x %x %x %x %x, 70: %x\n", readByte(gKeyChannel, 0x04), readByte(gKeyChannel, 0x05),
              readByte(gKeyChannel, 0x10), readByte(gKeyChannel, 0x40), readByte(gKeyChannel, 0x41), readByte(gKeyChannel, 0x42), readByte(gKeyChannel, 0x43),
              readByte(gKeyChannel, 0x44), readByte(gKeyChannel, 0x45), readByte(gKeyChannel, 0x46), readByte(gKeyChannel, 0x70));
    }
}

void watchLine();
void watchLines()
{
    tellLines();
    for (unsigned n = 0; n < 3; ++n) watchLine();           // three a turn: 96 lines are each read within a second
}

void watchLine()
{
    if (!gLineCount) return;
    Line &l = gLines[gLineNext++ % gLineCount];
    if (l.seen == 2) return;                                // gave no answer once: not asked again (an unanswered read waits a millisecond)
    const int now = readByte(l.channel, 0x10);              // the line's real-time status; bit 0 is its level
    if (now < 0) { l.seen = 2; return; }
    if (l.seen == 1 && static_cast<uint8_t>(now) != l.last && gLineSaid < 24) {
        ++gLineSaid;
        IOLog("Surface sleep: power chip %u, line %u: status %x -> %x\n", l.chip, l.line, l.last, now);
    }
    l.last = static_cast<uint8_t>(now);
    l.seen = 1;
}

// One turn of the third look; `now` in ms.
void watchBlocks(uint64_t now)
{
    if (!gBlockCount || gBlocksOver) return;
    if (!gBlocksFrom) {
        gBlocksFrom = now ? now : 1;
        IOLog("Surface sleep: the wide look for the volume buttons begins: %u blocks of the power chips, read only; what changes by itself in the next %u s is left out, a button held after that is seen\n",
              gBlockCount, kBlocksLearnMs / 1000);
    }
    const bool learning = now - gBlocksFrom < kBlocksLearnMs;
    if (!learning && !gBlocksLearnt) {
        gBlocksLearnt = true;
        uint32_t few = 0;
        for (uint32_t n = 0; n < gBlockCount; ++n) {
            const Block &b = gBlocks[n];
            if (b.seen != 1 || !b.changes) continue;
            if (++few > 24) continue;
            const int kind = readByte(b.channel, 0x04), sort = readByte(b.channel, 0x05);
            IOLog("Surface sleep: power chip %u, block %x (kind %x, %x): changed %u times in the first %u s, status %x at their end\n", b.chip, b.block, kind, sort, b.changes,
                  kBlocksLearnMs / 1000, b.last);
        }
        IOLog("Surface sleep: the wide look for the volume buttons: the first %u s are over: %u blocks change by themselves and are left out, %u changed a few times; from now every change is said\n",
              kBlocksLearnMs / 1000, gBlockAlone, few);
    }
    for (uint32_t n = 0; n < kBlocksATurn && n < gBlockCount; ++n) {
        Block &b = gBlocks[gBlockNext++ % gBlockCount];
        if (b.seen >= 2) continue;
        const int status = readByte(b.channel, 0x10);
        if (status < 0) { b.seen = 2; ++gBlockMute; continue; }   // an unanswered read waits a millisecond: not asked again
        if (b.seen == 1 && static_cast<uint8_t>(status) != b.last) {
            if (learning) {
                if (++b.changes >= 5) { b.seen = 3; ++gBlockAlone; continue; }
            } else if (b.said < kBlockOwn && gBlockSaid < kBlocksAll) {
                ++b.said;
                ++gBlockSaid;
                const int kind = readByte(b.channel, 0x04), sort = readByte(b.channel, 0x05);
                IOLog("Surface sleep: power chip %u, block %x (kind %x, %x): status %x -> %x%s\n", b.chip, b.block, kind, sort, b.last, status,
                      b.said == kBlockOwn ? "; not said again" : "");
            }
        }
        b.last = static_cast<uint8_t>(status);
        b.seen = 1;
    }
    if (now - gBlocksFrom > kBlocksLookMs || gBlockSaid >= kBlocksAll) {
        gBlocksOver = true;
        IOLog("Surface sleep: the wide look for the volume buttons is over: %u changes said; of %u blocks %u gave no answer and %u change by themselves\n",
              gBlockSaid, gBlockCount, gBlockMute, gBlockAlone);
    }
}

// The arbiter's table says which of its channels goes to which block of which chip; the one that belongs to this side comes first.
bool findKey()
{
    Page core, map, owner;
    if (!core.open(kArbiter, 0x1000) || !map.open(kArbiterMap, 0x8000) || !owner.open(kArbiterOwner, 0x8000) || !gReads.open(kArbiterRead, 0x40000)) return false;
    const uint32_t version = core.read(0), count = core.read(4) & 0x1fff;
    int found = -1;
    bool own = false;                                       // the key's own channel is found: the rest of the table is read for the lines only
    // The third look: room for every channel of the table (not in the kernel's own data: its room is small).
    const bool wide = surface_switch_get("keys", 0u) != 0u && count && count <= 0x2000;
    if (wide && !gBlocks) gBlocks = static_cast<Block *>(IOMallocData(sizeof(Block) * count));
    gButtonsOn = surface_switch_get("vol", 0u) != 0u;
    for (uint32_t n = 0; n < count && n < 0x2000; ++n) {
        const uint32_t entry = map.read(4 * n);
        if (gButtonsOn && entry) {                           // the block of the volume button; a block named twice: this side's channel
            const uint32_t chip = (entry >> 8) & 0x1f, block = entry & 0xff;
            const bool ours = !(owner.read(4 * n) & 7);
            if (chip == surfaceButtons::kChip && block == surfaceButtons::kBlock && (!gButtonChannel || ours)) gButtonChannel = 0x20u * n;
        }
        if (wide && gBlocks && entry) {
            const uint8_t chip = static_cast<uint8_t>((entry >> 8) & 0x1f), block = static_cast<uint8_t>(entry & 0xff);
            Block *had = nullptr;
            for (uint32_t i = 0; i < gBlockCount && !had; ++i) if (gBlocks[i].chip == chip && gBlocks[i].block == block) had = &gBlocks[i];
            // A block the table names twice is read through the channel that belongs to this side.
            if (had) { if (!(owner.read(4 * n) & 7)) had->channel = 0x20u * n; }
            else gBlocks[gBlockCount++] = Block{0x20u * n, chip, block, 0, 0, 0, 0};
        }
        // The lines of the first chip (blocks 0xb8 to 0xbf) and of the second (0x88 to 0x97), by Linux's pmk8850.dtsi and pmh0101.dtsi.
        const uint32_t chip = (entry >> 8) & 0x1f, block = entry & 0xff;
        if (entry && ((chip == 0 && block >= 0xb8 && block <= 0xbf) || (chip >= 1 && chip <= 9 && block >= 0x88 && block <= 0x97))) {
            const uint8_t line = static_cast<uint8_t>(block - (chip ? 0x88 : 0xb8) + 1);
            bool had = false;
            for (uint32_t i = 0; i < gLineCount; ++i) had = had || (gLines[i].chip == chip && gLines[i].line == line);
            if (!had && gLineCount < 96) gLines[gLineCount++] = Line{0x20u * n, static_cast<uint8_t>(chip), line, 0, 0};
        }
        if (own || !entry || (entry & 0x1fff) != kPowerKey >> 8) continue;
        const bool ours = !(owner.read(4 * n) & 7);
        if (found < 0 || ours) found = static_cast<int>(n);
        own = ours;
    }
    // The arbiter's other buses: their channels follow the first one's in the same table (spmi-pmic-arb.c, version 8), counted at 8, 0xc and 0x10.
    gFarCount = gFarAsked = gFarNext = gFarChannel = gFarLeft = 0;
    for (uint32_t bus = 1, first = count; gButtonsOn && version >> 28 == 8 && bus < 4; ++bus) {
        const uint32_t more = core.read(4 + 4 * bus) & 0x1fff;
        for (uint32_t n = first; n < first + more && n < 0x2000; ++n) {
            const uint32_t entry = map.read(4 * n), chip = (entry >> 8) & 0x1f, block = entry & 0xff;
            if (!entry || block < 0x88 || block > 0x97) continue;
            const uint8_t line = static_cast<uint8_t>(block - 0x88 + 1);
            bool had = false;
            for (uint32_t i = 0; i < gFarCount && !had; ++i) had = gFar[i].bus == bus && gFar[i].chip == chip && gFar[i].line == line;
            if (!had && gFarCount < 160) gFar[gFarCount++] = Far{0x20u * n, static_cast<uint8_t>(bus), static_cast<uint8_t>(chip), line};
        }
        first += more;
    }
    if (version >> 28 == 8 && found > 0) gKeyChannel = 0x20u * static_cast<uint32_t>(found);
    const int now = powerKey();
    IOLog("Surface sleep: power chip arbiter %x, %u channels, the key's is %d, key now %d\n", version, count, found, now);
    if (version >> 28 != 8 || now < 0) gLineCount = gBlockCount = 0;
    if (version >> 28 != 8 || now < 0) gButtonChannel = gFarCount = 0;
    if (gButtonsOn) IOLog("Surface sleep: volume buttons: the one by the power key on channel %u (status %x) is volume %s; the other one is looked for on %u lines of the other buses\n",
                          gButtonChannel / 0x20u, readByte(gButtonChannel, 0x10), surface_volume_swap != 1 ? "up" : "down", gFarCount);
    if (gBlockCount) gLineCount = 0;                         // the third look reads the lines' blocks with all the others
    IOLog("Surface sleep: watching %u lines of the power chips for the volume buttons (read only)\n", gLineCount);
    if (now < 0) gKeyChannel = 0;
    return gKeyChannel != 0;
}

// ---- called by the CPU driver on the one core that is left, with interrupts masked ----------------------------------------------------------
void look()
{
    if (gReason) return;
    const bool closed = !high(kCover), quiet = high(kTouch);
    if (closed) gCoverClosed = true;
    else if (gCoverClosed) gReason = Cover;
    if (quiet) gTouchReady = true;
    else if (gTouchReady && !closed) gReason = Touch;       // not through a closed cover
    const int key = powerKey();
    if (!key) gKeyUp = true;
    else if (key > 0 && gKeyUp) gReason = Key;
    if (gHeld) {                                            // the cover: its controller's line, or bytes of it in the serial port. Not through a closed cover
        ++gLineLooks;
        const bool waits = gLineUsable && high(kWakeLine);
        if (!waits) gLineLow = true;
        else { ++gLineHigh; if (gLineLow && !closed && !gReason) gReason = Keys; }
        if (surface_cover_listen(0, gHeard) && !closed && !gReason) gReason = Keys;      // a report of the keys or the pad
    }
}
#include "SurfaceWakes.h"
Wakes gWakes;
// Awake nothing here is wanted: whoever calls is masked again and counted.
void Wakes::stray(void *self)
{
    Wakes &w = *static_cast<Wakes *>(self);
    w.awake = w.awake + 1;
    if (w.pinLine) (void)armcpu_spi_mask(kPinLine, true);
    if (w.keyLine) (void)armcpu_spi_mask(kKeyLine, true);
}
// The highest interrupt pending at this core, 1023 for none; and the wait for the next, or for the timer set for `until`.
uint32_t pendingLine() { uint64_t id = 0; __asm__ volatile("mrs %0, icc_hppir1_el1" : "=r"(id)); return static_cast<uint32_t>(id & 0xffffff); }
void rest(uint64_t) { if (!surface_save_wait()) __asm__ volatile("dsb sy\n wfi\n isb" ::: "memory"); }
void prepare()
{
    gReason = Nothing;
    gCoverClosed = !high(kCover);
    gTouchReady = high(kTouch);
    gKeyUp = powerKey() == 0;
    gBegan = ticks();
    gLineLow = gHeld && !(gLineUsable && high(kWakeLine));
    if (gHeld) (void)surface_cover_listen(1, gHeard);
    lightOff();
    surface_save_down();
    if (surface_save_level()) gWakes.arm(gHeld && gLineUsable);
}
// Asked with the number of what is pending (one of the wait's own lines, SurfaceWakes.h), or with 1023 after each round of looks.
int shouldWake(uint32_t line) { (void)gWakes.serve(line); return gReason != Nothing; }
void restore()
{
    gWakes.disarm();
    surface_save_up();                                      // the picture runs again before the light comes on
    // The light comes back at once only when a person ended the sleep. macOS also wakes by itself for a moment now and then ("Maintenance
    // Sleep" in the log) and draws nothing then: the lit panel showed the old picture (boot 32). For those the light waits for afterWake().
    // The same for the controller's line: whether a person is there is known only when its event has come (surface_sleep_person).
    // A report of the keys or the pad that was heard (round 87) is a person, not only a line.
    gByReport = gReason == Keys && gHeard[1];
    if (gReason != Nothing && (gReason != Keys || gByReport)) lightOn();
    gLast = gReason;
    gPerson = 0;
    gDark = 1;
    surface_slept_ticks = surface_slept_ticks + (ticks() - gBegan);
    gSleeps = gSleeps + 1;
}
// Once a second for 0.9 seconds: a look, then the core waits 20 ms for its own timer, 45 times (or 100 ms, nine times, with the interrupts there).
// The CPU driver sets that timer again afterwards.
void tick()
{
    const bool rare = gWakes.rare();
    const uint64_t step = rate() / (rare ? 10 : 50);
    for (unsigned n = 0; n < (rare ? 9u : 45u); ++n) {
        look();
        ++gWakes.looks;
        if (gReason) { if (!gWakes.first) gWakes.first = 2; return; }
        const uint64_t until = ticks() + step, on = 1;
        __asm__ volatile("msr cntv_cval_el0, %0\n msr cntv_ctl_el0, %1\n isb" :: "r"(until), "r"(on) : "memory");
        while (ticks() < until) {
            rest(until);
            if (gWakes.serve(pendingLine()) && gReason) return;
        }
    }
}
constexpr uint32_t kWakeLines[] = {Wakes::kPinLine, Wakes::kKeyLine};
const armcpu_sleep_board kBoard = {prepare, shouldWake, restore, kWakeLines, 2, tick, 1};

// ---- macOS's side ---------------------------------------------------------------------------------------------------------------------------
// The drivers that have something to do about a sleep, on the power management's thread: each returns within about a second and a half.
void tell(int sleeping)
{
    const uint64_t began = milliseconds();
    surface_audio_sleep(sleeping);
    const uint64_t sound = milliseconds();
    surface_wifi_sleep(sleeping);
    const uint64_t wifi = milliseconds();
    surface_modem_sleep(sleeping);
    IOLog("Surface sleep: drivers told %s: sound %llu ms, Wi-Fi %llu ms, 5G %llu ms\n", sleeping ? "of the sleep" : "to go on", sound - began, wifi - sound, milliseconds() - wifi);
}
// 2026-12-27, switch nap (not run on the machine yet), reading only: what is still running as the machine goes to sleep and as it comes
// back, for the four watts a sleep on battery costs. Before and after, so that the difference is what happened asleep: every core's
// rests in the firmware's retention state, the system disk's USB link (in use or suspended), and the chip's and the GPU's temperature.
// What this port keeps powered through a sleep by its own choice is not asked, it is known: the USB controllers and the disk on them,
// memory, the GPU's power, and the two radios at rest (the file's head).
void stays(bool before)
{
    if (surface_switch_get("nap", 0u) == 0u) return;
    uint32_t usb[3] = {};
    const unsigned disk = surface_usb_disk_ports(usb);
    IOLog("Surface sleep: record %s: system disk on USB %u (speed code %u, ports %x %x, link states %u %u); chip %d, GPU %d tenths of a degree\n",
          before ? "before" : "after", disk, usb[0], usb[1], usb[2], usb[1] >> 5 & 0xfu, usb[2] >> 5 & 0xfu, surface_temperature(0), surface_temperature(1));
    char row[256];
    for (unsigned index = 0; (index = surface_idle_row(index, row, sizeof(row))) != 0;) IOLog("Surface sleep: record %s: %s\n", before ? "before" : "after", row);
}
// What the sleep cost: the battery's reading as it was announced against the first one taken after the wake (the reading in between is
// as old as the sleep). Counter ticks, which run on through the sleep, say how long that was.
void charge(bool before)
{
    uint32_t now[4] = {};
    const uint32_t readings = surface_battery_reading(now);
    Charge &c = gCharge;
    if (before) { c = Charge{readings, now[0], now[1], now[2], now[3], ticks(), false}; return; }
    if (!c.due || readings == c.readings) return;
    c.due = false;
    const uint64_t seconds = (ticks() - c.at) / rate();
    const uint32_t used = c.left > now[0] ? c.left - now[0] : 0;
    IOLog("Surface sleep: battery %u -> %u of %u %s in %llu s", c.left, now[0], now[1], c.unit ? "mAh" : "mWh", seconds);
    if (!c.external && !now[2] && seconds >= 60) IOLog(": %llu %s an hour", uint64_t(used) * 3600 / seconds, c.unit ? "mA" : "mW");
    else IOLog(" (external power %u then %u)", c.external, now[2]);
    IOLog("\n");
}
IOReturn sleepWake(void *, void *, natural_t message, IOService *, void *, vm_size_t)
{
    IOPMrootDomain *root = IOService::getPMRootDomain();
    static uint32_t before;
    switch (message) {
    case kIOMessageSystemWillSleep:
        gSleeping = 1;
        gDark = 0;
        gAsked = milliseconds();
        gHaltsBefore = armcpu_halt_calls;
        gQuiescesBefore = armcpu_quiesce_calls;
        before = gSleeps;
        gLast = Nothing;
        IOLog("Surface sleep: going to sleep, cover %s, touch pin %s\n", high(kCover) ? "open" : "closed", high(kTouch) ? "quiet" : "busy");
        surface_sleep_actions_report();
        stays(true);
        charge(true);
        if (surface_save_level()) gWakes.prepare(gKeyChannel);
        if (gLightMode >= 2) lightOff();                   // dark from now on, not only when the cores stop (round 82)
        tell(1);
        break;
    case kIOMessageSystemWillPowerOn:
        if (root && gLast && (gLast != Keys || gByReport)) root->claimSystemWakeEvent(root, kWakeEvent, name(gLast));
        break;
    case kIOMessageSystemWillNotSleep:
    case kIOMessageSystemHasPoweredOn: {
        const volatile struct armcpu_sleep_stats &s = ::armcpu_sleep_stats;
        gSleeping = 0;
        gDark = 0;
        lightOn();
        gWoke = milliseconds();
        const uint64_t hz = rate();
        IOLog("Surface sleep: %s by %s%s after %llu s; phase %u, reason %u, looks %u, cores that would not go off %u (%d), light %u\n",
              gSleeps == before ? "did not get to sleep, stopped" : "woken", name(gLast), s.last_reason == 2 ? " (time limit)" : "", s.asleep_ticks / hz, s.phase,
              s.last_reason, s.ticks, s.cpu_off_failures, armcpu_sleep_last_cpu_off_rc, unsigned(gLightOff));
        IOLog("Surface sleep: the controller's line: display told off %u, looked at %u times, high %u, low as the wait began %u; heard on the cover's serial port in the last wait: %u bytes, %u reports of keys or pad, %u other messages (last of category %x)\n",
              unsigned(gHeld), gLineLooks, gLineHigh, unsigned(gLineLow), gHeard[0], gHeard[1], gHeard[2], gHeard[3]);
        gLineLooks = gLineHigh = 0;
        if (gSleeps != before) { gWakes.report(); surface_save_report(); }
        if (root && message == kIOMessageSystemHasPoweredOn) root->requestUserActive(root, "surface wake");
        if (message == kIOMessageSystemHasPoweredOn) surface_trackpad_woke();
        tell(0);
        gCharge.due = gSleeps != before;                    // only after a sleep that happened
        gCharge.readings = surface_battery_reading(nullptr);
        break;
    }
    default:
        break;
    }
    return kIOReturnSuccess;
}

// macOS comes back from sleep "dark": drivers run, nothing is drawn, and the kernel's own clients (this file's sleepWake) hear of the
// wake only when it becomes a full one (IOPMrootDomain::willEnterFullWake: kernel clients on the first transition to full wake). It
// becomes one when the power daemon is told a person is there. Nothing told it here, so after the power key or the cover the old
// picture stood on the lit panel and the pointer did not move until the pad's button, an ordinary input event, did the telling (the
// owner, 2026-12-22, boot 32 and again with build 81d2cbc; the log's 'full wake request (reason 1) 10696 ms' is his press, ten seconds after the cover).
// Left alone the system also went back to sleep by itself after half a minute. So this driver does the telling, from its own thread as
// soon as the cores are back, twice a second until macOS says it is awake or ten seconds have passed. In a wake nobody asked for, a
// press of the power key or the cover opening does the same.
struct After { uint32_t seen, why, asks; uint64_t until, next; bool keyUp, shut, gaveUp; } gAfter;

void wakeFully(uint32_t why, unsigned n)
{
    IOPMrootDomain *root = IOService::getPMRootDomain();
    if (!root) return;
    lightOn();
    if (n == 1) {
        root->claimSystemWakeEvent(root, kWakeEvent, name(why));
        surface_trackpad_woke();
        IOLog("Surface sleep: back, by the %s; telling macOS a person is here\n", name(why));
        stays(false);
    }
    root->requestUserActive(root, "surface wake");
}

void afterWake(uint64_t now)
{
    After &d = gAfter;
    if (gSleeps != d.seen) {                                // the cores have been off since the last look
        d = After{gSleeps, gLast == Keys && !gByReport ? uint32_t(Nothing) : uint32_t(gLast), 0, 0, 0, false, !high(kCover), false};
        if (d.why != Nothing) { d.until = now + 10000; d.next = now; }
    }
    if (!gSleeping) { if (!gDisplayDark) lightOn(); return; }      // round 85: not while the display itself sleeps (boots 65 and 67: this put it on again at once)
    if (!gDark) return;                                     // announced, not yet asleep
    if (!d.until) {
        const int key = powerKey();
        if (!key) d.keyUp = true;
        else if (key > 0 && d.keyUp) d.why = Key;
        const bool shut = !high(kCover);
        if (shut) d.shut = true;
        else if (d.shut) d.why = Cover;
        if (gPerson && !shut) d.why = Keys;                 // a report from the cover's keys or pad came after its line ended the sleep
        if (d.why != Nothing) { d.until = now + 10000; d.next = now; }
    }
    if (d.until && now >= d.next) {
        if (now < d.until) {
            wakeFully(d.why, ++d.asks);
            d.next = now + 500;
        } else if (!d.gaveUp) {
            d.gaveUp = true;
            IOLog("Surface sleep: macOS has not said it is fully awake ten seconds after the %s (%u times told)\n", name(d.why), d.asks);
        }
    }
}

void sleepNow(const char *why)
{
    IOPMrootDomain *root = IOService::getPMRootDomain();
    if (!root || gSleeping || milliseconds() - gWoke < 5000) return;
    IOLog("Surface sleep: asked for by the %s\n", why);
    const IOReturn r = root->sleepSystem();
    if (r) IOLog("Surface sleep: refused (%x)\n", r);
}

void body(void *, wait_result_t)
{
    int r = -1;
    for (unsigned n = 0; n < 240 && r; ++n) {               // the CPU driver may not have started yet
        r = armcpu_sleep_register(&kBoard);
        if (r) IOSleep(250);
    }
    IONotifier *notifier = nullptr;
    for (unsigned n = 0; n < 240 && !r && !notifier; ++n) {
        if (IOService::getPMRootDomain()) notifier = registerSleepWakeInterest(sleepWake, nullptr, nullptr);
        if (!notifier) IOSleep(250);
    }
    if (!gSleepAckTimeout) gSleepAckTimeout = 6;
    IOLog("Surface sleep: CPU driver %d, notifications %u, cover %s, touch pin %s\n", r, unsigned(notifier != nullptr), high(kCover) ? "open" : "closed", high(kTouch) ? "quiet" : "busy");
    if (r || !notifier) thread_terminate(current_thread());
    if (const unsigned nap = surface_switch_get("nap", 0u); nap > 0) (void)surface_save_set(static_cast<int>(nap) - 1);
    IOSleep(60000);                                         // not while the desktop is still coming up
    bool wasDown = true, wasClosed = true, armed = false;
    uint64_t down = 0, closed = 0;
    for (;;) {
        IOSleep(25);
        const uint64_t now = milliseconds();
        afterWake(now);
        if (gCharge.due && !gSleeping) charge(false);
        if (gSleeping || now - gWoke < 3000) { wasDown = wasClosed = true; armed = false; buttonsRest(); continue; }
        const int key = powerKey();
        watchLines();
        watchBlocks(now);
        buttons(now);
        if (key >= 0 && (gKeyByte & 0x7fu) != gKeyOthers) {       // the look: twelve changes are said, pressing a volume button should be one
            if (gKeyOthers != ~0u && gKeyLooks < 12) {
                ++gKeyLooks;
                IOLog("Surface sleep: the power chip's key status beside the power key: %x -> %x\n", gKeyOthers, gKeyByte & 0x7fu);
            }
            gKeyOthers = gKeyByte & 0x7fu;
        }
        if (key > 0 && !wasDown) down = now;
        if (!key && wasDown && down && now - down < 1500) sleepNow("power key");
        if (!key) down = 0;
        if (key >= 0) wasDown = key > 0;
        const bool shut = !high(kCover);                    // closed for two seconds, having been open
        if (!shut) armed = true;
        if (shut && !wasClosed) closed = now;
        wasClosed = shut;
        if (shut && armed && now - closed > 2000) {
            armed = false;
            sleepNow("cover");
        }
    }
}
}  // namespace

// Called with the other status lines, every few seconds (YogaUsbTransport.cpp). Says nothing unless a sleep was announced and has neither
// happened nor been called off after ten seconds: boot 13 of 2026-12-22 stayed in the kernel's IOCPUSleepKernel for half a minute with
// the screen off, until the owner cut the power, and nothing in the log said how far it had got. Stopped cores are counted by the CPU
// driver: "asked" is IOCPUSleepKernel's haltCPU per core (0: it is still in the drivers' sleep actions before the first core),
// "got there" is the core itself reaching quiesceCPU on its way off.
extern "C" void surface_sleep_report(void)
{
    if (!gSleeping || gDark) return;                        // not announced, or already slept and back
    const uint64_t waited = milliseconds() - gAsked;
    if (waited < 10000) return;
    const volatile struct armcpu_sleep_stats &s = ::armcpu_sleep_stats;
    // "this line from core": once the scheduler has been told to use the boot core alone (the kernel's first step, before the drivers'
    // steps), a thread like this one runs there every time; before that it is on any of the six.
    IOLog("Surface sleep: announced %llu s ago and not asleep: kernel stopping cores %u, cores asked %u, got there %u, would not go off %u (%d), phase %u, this line from core %d\n",
          static_cast<unsigned long long>(waited / 1000), unsigned(ml_is_quiescing()), armcpu_halt_calls - gHaltsBefore, armcpu_quiesce_calls - gQuiescesBefore,
          s.cpu_off_failures, armcpu_sleep_last_cpu_off_rc, s.phase, cpu_number());
}

// For the display (scripts/build-yoga-display.py): the cores are back from a sleep and macOS has not yet said it is fully awake, or
// said so less than three seconds ago. A size named then is the display family's own (SurfaceScale.h namedInTheDark).
extern "C" uint32_t surface_sleep_waking(void) { return (gSleeping && gDark) || (gWoke && milliseconds() - gWoke < 3000); }

// For the keyboard cover's driver (SurfaceInput.cpp, round 82). Phase: 0 awake, 1 a sleep is announced and the cores have not stopped
// yet, 2 the cores are back and macOS has not said it is fully awake ("in the dark"), 3 only the display sleeps; the count of sleeps so far tells one dark
// stretch from the next. The driver says whether the controller holds its events back (only then does the wait look at its line),
// and when a report from the keys or the pad has come in the dark: a person is there.
// From the backlight's service: macOS asked for no light (0) or for some again (1). From the cover's input: a person is at the keys
// or the pad or touches the screen (2), which counts only while no sleep of the system is under way (that has its own way back).
extern "C" int surface_display_off;                         // surface_backlight_ctl.c: 1 unless switched off while the system runs
extern "C" void surface_sleep_light(int on)
{
    if (!gPins.at || (!on && !surface_display_off) || (on == 2 && (gSleeping || !gLightDue))) return;
    static uint32_t told[3];
    static uint64_t out, report;                            // ms: the light went out; the last report since
    const uint64_t now = milliseconds();
    if (on == 2) {
        const uint64_t pause = now - report;
        report = now;
        // The key that gave the command goes up again, a finger leaves the pad: not a person asking for the screen. Reports that never pause
        // count after four seconds: somebody is there after all.
        if (now - out < 1500 || (pause < 400 && now - out < 4000)) return;
    } else if (!on && !gDisplayDark) out = report = now;
    const unsigned how = on == 2 ? 2 : on ? 1 : 0;
    const bool was = gLightDue != 0;
    if (on) lightOn();
    else { lightOff(); gDisplayDark = gLightDue; }
    if (was != (gLightDue != 0) && ++told[how] <= 4) IOLog("Surface sleep: panel light %s for the display's own sleep (%u times)\n", how == 2 ? "on again, by a key, the pad or a touch," : how ? "on again" : "out", told[how]);
}
extern "C" uint32_t surface_sleep_phase(void) { return !gSleeping ? (gDisplayDark ? 3 : 0) : gDark ? 2 : 1; }
extern "C" uint32_t surface_sleep_count(void) { return gSleeps; }
// The line counts only where it is what the device tree says: a plain input (function 0, not driven).
extern "C" void surface_sleep_held(int held)
{
    gLineUsable = gPins.at && (gPins.read(kWakeLine * 0x1000) & 0x23c) == 0;
    gHeld = held != 0;
}
extern "C" void surface_sleep_person(void) { if (gSleeping && gDark) gPerson = 1; }

extern "C" void surface_sleep_probe(void)
{
    unsigned wanted = 0;
    if (!PE_parse_boot_argn("platform-sleep", &wanted, sizeof(wanted)) || wanted != 1) return;
    if (!gPins.open(kPins, 0x48000)) return;                // to the controller's line, pin 71
    PE_parse_boot_argn("surface-sleep-light", &gLightMode, sizeof(gLightMode));
    (void)findKey();
    IOLog("Surface sleep: the controller's wake line (pin 71): configuration %x, level %u; panel light out %s\n", gPins.read(kWakeLine * 0x1000), unsigned(high(kWakeLine)),
          gLightMode >= 2 ? "when a sleep is announced" : gLightMode ? "when the cores stop" : "never");
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}
