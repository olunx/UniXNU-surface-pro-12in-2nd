// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Surface Pro 12-inch 2nd Edition's own input: the keyboard cover behind the Surface controller (surface_sam.c over the UART of
// surface_geni.c) and the touchscreen (package/snap-i2c over I2C, surface_touch.c). Both are polled, each on its own thread; a fault
// on a register ends that thread, not the system. Where things are: the ACPI tables of this machine (SSH on UR23, ITCH on I2C9) and
// Linux's glymur.dtsi and gcc-glymur.c.
#include "SurfaceInput.h"
#include "SurfaceCoverSleep.h"
#include "SurfaceFirmware.h"
#include "SurfaceSwitch.h"
#include "surface_geni.h"
#include "surface_hci.h"
#include "surface_sam.h"
#include "surface_touch.h"
#include "usb_hid.h"
#include "surface_screen.h"
#include "../qbt/qbt_transport.h"
#include "../snap-i2c/i2c-hid.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" {
uint32_t surface_sleep_phase(void);                         // SurfaceSleep.cpp: 0 awake, 1 a sleep is announced, 2 back in the dark
uint32_t surface_sleep_count(void);
void surface_sleep_held(int held);
void surface_sleep_person(void);
void surface_sleep_light(int on);                           // 2: a person is here; the panel's light on again if the display's own sleep put it out
void surface_perf_person(void);                             // SurfacePerf.cpp: a person is here, for the processor's speed
extern volatile uint32_t surface_display_turned, surface_turn_way;   // surface_backlight_ctl.c: an upright display size in use, and which way up
extern bool yoga_safe_mmio_rd32(const volatile uint32_t *addr, uint32_t *out, uint64_t *fault_esr);
extern bool yoga_safe_mmio_wr32(volatile uint32_t *addr, uint32_t value, uint64_t *fault_esr);
}

namespace {

class Registers {
    IOMemoryMap *map = nullptr;
public:
    volatile bool faulted = false;
    uint32_t faultAt = 0;
    bool open(uint64_t physical, uint32_t bytes)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(physical, bytes);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        return map != nullptr;
    }
    // Where a register is, for a reader that may call nothing (the wait of a sleep): 0 before open().
    const volatile uint32_t *place(uint32_t at) { return map ? reinterpret_cast<const volatile uint32_t *>(map->getVirtualAddress() + at) : nullptr; }
    uint32_t read(uint32_t at)
    {
        uint32_t value = 0;
        uint64_t esr = 0;
        if (faulted) return 0;
        if (!yoga_safe_mmio_rd32(reinterpret_cast<const volatile uint32_t *>(map->getVirtualAddress() + at), &value, &esr)) {
            faulted = true;
            faultAt = at;
            return 0;
        }
        return value;
    }
    void write(uint32_t at, uint32_t value)
    {
        uint64_t esr = 0;
        if (faulted) return;
        if (!yoga_safe_mmio_wr32(reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress() + at), value, &esr)) {
            faulted = true;
            faultAt = at;
        }
    }
};

uint64_t microseconds()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}
void pause(uint32_t us) { IOSleep(us < 1000 ? 1 : us / 1000); }

// The clocks of one serial engine. Branches are switched on by votes (0x62018, 0x62020) shared with other engines of the wrapper, so
// bits are only added. The rate is set only when it is not already right.
struct Engine {
    const char *name;
    uint64_t registers, wrapper;
    uint32_t vote18, vote20, branch, rate;                  // bits, the engine's branch, its rate generator
    uint32_t cfg, m, n;                                     // the generator's setting: source and divider, and the fraction m/n
};
constexpr uint64_t kGcc = 0x00100000;
constexpr uint32_t kGccBytes = 0xc6000;
constexpr Engine kCoverEngine = {"cover", 0x00898000, 0x008c0000, 1u << 26 | 1u << 27 | 1u << 28 | 1u << 29, 1u << 4, 0xb451c, 0xb466c,
                                 6u << 8 | 2u << 12 | 1u, 16, 75};                        // 300 MHz * 16 / 75 = 64 MHz = 16 * 4 Mbaud
constexpr Engine kTouchEngine = {"touch", 0x00a80000, 0x00ac0000, 1u << 11 | 1u << 12 | 1u << 13 | 1u << 14 | 1u << 15, 0, 0xb3004, 0xb3014,
                                 1u, 0, 0};                                              // the 19.2 MHz crystal

// The cameras' power chip (ACPI PML0 on I2C6, "QUP_0_SE_5"; Linux: i2c5, gcc-glymur.c for its votes). surface_camera_bus() below.
constexpr Engine kCameraEngine = {"camera supply", 0x00b94000, 0x00bc0000, 0, 1u << 9 | 1u << 10 | 1u << 11 | 1u << 12 | 1u << 18, 0x283e0, 0x283f0,
                                  1u, 0, 0};                                             // the 19.2 MHz crystal

constexpr Engine kBluetoothEngine = {"Bluetooth", 0x00a98000, 0x00ac0000, 1u << 11 | 1u << 12 | 1u << 13 | 1u << 14 | 1u << 21, 0, 0xb351c, 0xb366c,
                                     6u << 8 | 2u << 12 | 1u, 384, 15625};                 // 300 MHz * 384 / 15625 = 7.3728 MHz = 16 * 4 * 115200

bool clocks(const Engine &e, Registers &gcc)
{
    if (!gcc.open(kGcc, kGccBytes)) return false;
    const uint32_t before[6] = {gcc.read(0x62018), gcc.read(0x62020), gcc.read(e.branch), gcc.read(e.rate + 4), gcc.read(e.rate + 8), gcc.read(e.rate + 12)};
    IOLog("Surface %s: clocks as found: votes=%x/%x branch=%x cfg=%x m=%x n=%x\n", e.name, before[0], before[1], before[2], before[3], before[4], before[5]);
    IOSleep(2200);                                          // this line reaches the disk's log before anything is changed
    if ((before[0] & e.vote18) != e.vote18) gcc.write(0x62018, before[0] | e.vote18);
    if ((before[1] & e.vote20) != e.vote20) gcc.write(0x62020, gcc.read(0x62020) | e.vote20);
    const bool fraction = e.n != 0;
    if ((before[3] & 0x371fu) != e.cfg || (fraction && (before[4] != e.m || (before[5] & 0xffffu) != (~(e.n - e.m) & 0xffffu)))) {
        gcc.write(e.rate + 8, e.m);
        gcc.write(e.rate + 12, fraction ? ~(e.n - e.m) & 0xffffu : 0);
        gcc.write(e.rate + 16, fraction ? ~e.n & 0xffffu : 0);
        gcc.write(e.rate + 4, e.cfg);
        gcc.write(e.rate, gcc.read(e.rate) | 1u);
        for (unsigned n = 0; n < 100 && (gcc.read(e.rate) & 1u); ++n) IODelay(10);
    }
    unsigned waited = 0;
    while ((gcc.read(e.branch) >> 31) && waited < 100) { IODelay(10); ++waited; }
    IOLog("Surface %s: clocks now: votes=%x/%x branch=%x rate=%x/%x fault=%u\n", e.name, gcc.read(0x62018), gcc.read(0x62020), gcc.read(e.branch),
          gcc.read(e.rate), gcc.read(e.rate + 4), unsigned(gcc.faulted));
    return !gcc.faulted && !(gcc.read(e.branch) >> 31);
}

uint32_t wrapperVersion(const Engine &e)
{
    Registers wrapper;
    return wrapper.open(e.wrapper, 0x1000) ? wrapper.read(4) : 0;
}

// Pins (TLMM, 0x1000 a pin: configuration, then level). Numbers: the device tree this machine ran Linux with, whose authors took them
// from its ACPI tables. Bits: 1:0 pull, 5:2 function, 8:6 strength, 9 output; level: 1 output, 0 input.
constexpr uint64_t kPins = 0x0f100000;
bool pinFunction(const char *name, Registers &pins, unsigned number, uint32_t function, uint32_t pull)
{
    const uint32_t at = number * 0x1000u, was = pins.read(at);
    const bool right = (was >> 2 & 0xfu) == function;
    if (!right) pins.write(at, (was & ~0x3ffu & ~(1u << 12)) | function << 2 | pull);
    IOLog("Surface %s: pin %u: config=%x level=%x%s\n", name, number, was, pins.read(at + 4), right ? "" : ", function set");
    return !pins.faulted;
}
// Returns whether the pin was not already driving that level.
bool pinHigh(const char *name, Registers &pins, unsigned number)
{
    const uint32_t at = number * 0x1000u, was = pins.read(at), level = pins.read(at + 4);
    const bool right = (was & 0x23cu) == 0x200u && (level & 2u);
    if (!right) {
        pins.write(at + 4, 2);
        pins.write(at, (was & ~0x3ffu & ~(1u << 12)) | 1u << 9);
    }
    IOLog("Surface %s: pin %u: config=%x level=%x%s\n", name, number, was, level, right ? ", high already" : ", driven high");
    return !right;
}

volatile int gCoverState, gTouchState, gBluetoothState;                      // 0 not asked for, 1 running, negative: why it ended

// ---- The keyboard cover -----------------------------------------------------------------------------------------------------------

struct Cover {
    Registers gcc, uart, pins;
    surfaceCover::Watch sleep;                              // what the controller was told about the display (SurfaceCoverSleep.h)
    uint32_t told[2], refused;                              // display off, on; notices that were not taken
    geni_uart line;
    sam controller;
    IOLock *lock;
    struct { void *client; uint32_t length; uint8_t bytes[32]; } output;
};
Cover *gCover;

int coverSend(void *, const uint8_t *bytes, uint32_t length) { return gCover->uart.faulted ? -1 : geni_uart_send(&gCover->line, bytes, length); }
uint32_t coverReceive(void *, uint8_t *bytes, uint32_t room) { return gCover->uart.faulted ? 0 : geni_uart_receive(&gCover->line, bytes, room); }
uint64_t coverNow(void *) { return microseconds(); }
void coverSleep(void *, uint32_t us) { pause(us); }
bool coverOutput(void *, void *client, const uint8_t *bytes, uint32_t length)
{
    IOLockLock(gCover->lock);
    const bool free = !gCover->output.client;
    if (free) {
        memcpy(gCover->output.bytes, bytes, length);
        gCover->output.length = length;
        gCover->output.client = client;
    }
    IOLockUnlock(gCover->lock);
    return free;
}
void *coverAttach(void *, uint32_t instance, uint32_t vendor, uint32_t product, const uint8_t *descriptor, uint32_t length)
{
    if (instance == 3) {
        static const surface_trackpad_io io = {
            [](void *, uint8_t id, uint8_t *bytes, uint32_t room, uint32_t *got) {
                const int n = sam_get_feature(&gCover->controller, 3, id, bytes, room);
                *got = n > 0 ? static_cast<uint32_t>(n) : 0;
                return n > 0 ? 0 : 1;
            },
            [](void *, const uint8_t *bytes, uint32_t length) { return sam_set_feature(&gCover->controller, 3, bytes, length); }, nullptr};
        if (void *pad = surface_trackpad_open(&io, descriptor, length)) return pad;
    }
    return surface_hid_publish(instance == 1 ? "Surface Keyboard" : instance == 3 ? "Surface Touchpad" : "Surface Cover", vendor, product,
                                       0x20000000u | instance << 4, descriptor, length, usb_hid_input_length(descriptor, length), coverOutput, gCover);
}
void coverInput(void *, void *client, const uint8_t *bytes, uint32_t length)
{
    static uint32_t told;
    if (surface_sleep_phase() == 2 && !gCover->sleep.person) {     // in the dark after a sleep: a person is at the keys or the pad
        gCover->sleep.person = true;
        surface_sleep_person();
        IOLog("Surface cover: a report in the dark after a sleep: a person is here\n");
    }
    surface_sleep_light(2);
    surface_perf_person();
    const bool pad = surface_trackpad_is(client);
    if (pad) surface_trackpad_input(bytes, length, microseconds());
    else surface_trackpad_key(microseconds());
    const bool taken = pad || surface_hid_report(client, bytes, length);
    if (told < 6) {                                         // by length only: a report's bytes can be keystrokes
        ++told;
        IOLog("Surface cover: report %u, %u bytes, taken=%u\n", told, length, unsigned(taken));
    }
}
void coverDetach(void *, void *client)
{
    IOLockLock(gCover->lock);
    if (gCover->output.client == client) gCover->output.client = nullptr;
    IOLockUnlock(gCover->lock);
    if (surface_trackpad_is(client)) { surface_trackpad_close(); return; }
    surface_hid_withdraw(client);
}
void coverLog(void *, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { IOLog("Surface cover: %s: %x %x %x %x\n", what, a, b, c, d); }

int coverStart()
{
    gCover = static_cast<Cover *>(IOMallocZero(sizeof(Cover)));
    if (!gCover) return -2;
    gCover->lock = IOLockAlloc();
    if (!gCover->lock) return -2;
    Registers &pins = gCover->pins;
    if (!pins.open(kPins, 0x5c000)) return -3;
    for (unsigned n = 88; n < 90; ++n) IOLog("Surface cover: pin %u: config=%x level=%x (flow control, left as found)\n", n, pins.read(n * 0x1000u), pins.read(n * 0x1000u + 4));
    if (!pinFunction("cover", pins, 90, 1, 0) || !pinFunction("cover", pins, 91, 1, 0)) return -3;
    if (!clocks(kCoverEngine, gCover->gcc)) return -3;
    if (!gCover->uart.open(kCoverEngine.registers, 0x4000)) return -4;
    static const geni_uart_io io = {nullptr, [](void *, uint32_t at) { return gCover->uart.read(at); },
                                    [](void *, uint32_t at, uint32_t v) { gCover->uart.write(at, v); }, [](void *, uint32_t us) { IODelay(us); }};
    const int started = geni_uart_start(&gCover->line, &io, wrapperVersion(kCoverEngine), 1);
    const geni_uart &u = gCover->line;
    IOLog("Surface cover: UART %d: protocol=%u version=%x fifo=%u/%u found status=%x clk=%x/%x dma=%x gran=%x pack=%x tx=%x bits=%x fault=%u@%x\n",
          started, u.protocol, u.version, u.tx_words, u.rx_words, u.found[0], u.found[1], u.found[2], u.found[3], u.found[4], u.found[5], u.found[6],
          u.found[7], unsigned(gCover->uart.faulted), gCover->uart.faultAt);
    if (started || gCover->uart.faulted) return -5;
    static const sam_io link = {nullptr, coverSend, coverReceive, coverNow, coverSleep, coverAttach, coverInput, coverDetach, coverLog};
    sam_init(&gCover->controller, &link);
    for (unsigned attempt = 0; attempt < 5; ++attempt) {
        const int opened = sam_open(&gCover->controller);
        IOLog("Surface cover: controller %d, version=%x, sent=%llu received=%llu line errors=%llu frames=%llu broken=%llu irq=%x rx=%x\n", opened,
              gCover->controller.version, u.sent, u.received, u.errors, gCover->controller.count.frames, gCover->controller.count.bad, u.last_irq, u.last_rx);
        if (!opened) return 0;
        if (attempt == 1 && !gCover->uart.faulted) {        // two pins of the flow control are not set up here: go on without it
            gCover->uart.write(0x25c, gCover->uart.read(0x25c) | 2u);
            IOLog("Surface cover: no answer so far, from here on without waiting for its flow control\n");
        }
        if (gCover->uart.faulted) break;
        IOSleep(1000);
    }
    return -6;
}

// Over a sleep (round 82, SurfaceCoverSleep.h): the controller is told that the display is off, which puts the keys' light out where
// the controller does that and makes its wake line say when a key or the pad is touched, and that it is on again.
// surface-cover-sleep=0: it is told nothing, as before.
void coverOverSleep()
{
    static int wanted = -1;
    if (wanted < 0) { unsigned v = 1; PE_parse_boot_argn("surface-cover-sleep", &v, sizeof(v)); wanted = v != 0; }
    if (!wanted) return;
    Cover &c = *gCover;
    const bool line = c.pins.read(71 * 0x1000u + 4) & 1;
    const surfaceCover::Step step = surfaceCover::step(c.sleep, surface_sleep_phase(), surface_sleep_count(), line, microseconds() / 1000);
    if (step == surfaceCover::Leave) return;
    const bool on = step == surfaceCover::On;
    const int r = sam_display(&c.controller, on);
    if (r) { ++c.refused; c.sleep.again = microseconds() / 1000 + 1000; }      // not taken: once more in a second
    else c.sleep.held = !on;
    surface_sleep_held(c.sleep.held);
    if (++c.told[on] <= 6 || r) IOLog("Surface cover: display %s told for a sleep: %d (phase %u, wake line %u, %u times, not taken %u)\n", on ? "on" : "off", r, surface_sleep_phase(),
                                        unsigned(line), c.told[on], c.refused);
}

void coverThread(void *, wait_result_t)
{
    const int failed = coverStart();
    if (failed) {
        gCoverState = failed;
        IOLog("Surface cover: not started (%d)\n", failed);
        thread_terminate(current_thread());
    }
    gCoverState = 1;
    while (!gCover->uart.faulted) {
        const uint64_t asked = gCover->controller.battery_at;
        const uint32_t us = sam_run(&gCover->controller);
        if (gCover->controller.battery_at != asked && gCover->controller.battery.fresh) surface_battery_update(&gCover->controller.battery);
        struct { void *client; uint32_t length; uint8_t bytes[32]; } next = {};
        IOLockLock(gCover->lock);
        if (gCover->output.client) {
            next.client = gCover->output.client;
            next.length = gCover->output.length;
            memcpy(next.bytes, gCover->output.bytes, sizeof(next.bytes));
            gCover->output.client = nullptr;
        }
        IOLockUnlock(gCover->lock);
        const bool busy = surface_trackpad_tick(microseconds());
        coverOverSleep();
        if (next.client) (void)sam_set_report(&gCover->controller, next.client, 2, next.bytes, next.length);
        else pause(busy ? 500 : us);
    }
    gCoverState = -7;
    IOLog("Surface cover: register fault at %x, given up\n", gCover->uart.faultAt);
    thread_terminate(current_thread());
}

// ---- The touchscreen --------------------------------------------------------------------------------------------------------------

struct Touch {
    Registers gcc, i2c;
    geni_i2c bus;
    i2c_hid_dev device;
    surface_touch pointer;
    void *client;
    // Branch optim: the same fingers as a touch screen for macOS (surface_screen.h), beside the pointer; one of the two is fed.
    surface_screen screen;
    void *screenClient;
    bool asScreen;
    uint32_t screenRefused;
};
Touch *gTouch;
extern "C" int surface_touch_fingers;                        // surface_optim_ctl.c: kern.surface_touch_fingers, 1 at the start
// A whole frame of fingers: to the touch screen while macOS's driver is on it and the switch says so; otherwise the pointer has it.
int touchWhole(void *, uint32_t n, const uint32_t *id, const int32_t *x, const int32_t *y)
{
    Touch &t = *gTouch;
    const bool wanted = t.screenClient && surface_touch_fingers && (surface_screen_state() & 1u);
    if (wanted != t.asScreen) {
        if (t.asScreen) {                                   // switched off with fingers down: they are given up
            uint8_t two[2][SURFACE_SCREEN_REPORT];
            for (uint32_t k = 0, count = surface_screen_cancel(&t.screen, two); k < count; ++k) (void)surface_hid_report(t.screenClient, two[k], SURFACE_SCREEN_REPORT);
        }
        t.asScreen = wanted;
        IOLog("Surface touch: fingers go to %s (touch screen: %u reports, %u down, %u up, most %u at once, %u crowded out, %u refused)\n", wanted ? "the touch screen" : "the pointer",
              t.screen.reports, t.screen.downs, t.screen.ups, t.screen.most, t.screen.crowded, t.screenRefused);
    }
    if (!wanted) return 0;
    uint8_t report[SURFACE_SCREEN_REPORT];
    if (surface_screen_frame(&t.screen, n, id, x, y, report) && !surface_hid_report(t.screenClient, report, SURFACE_SCREEN_REPORT)) ++t.screenRefused;
    return 1;
}

// The engine as Linux sets it up from 19.2 MHz (divider and counters of i2c-qcom-geni.c), where the firmware left something else.
constexpr uint32_t kDivide400 = 2, kCounts400 = 5u << 20 | 11u << 10 | 22u, kDivide100 = 7, kCounts100 = 10u << 20 | 12u << 10 | 26u;
void i2cEngine(Registers &r, uint32_t divide, uint32_t counts)
{
    const struct { uint16_t at; uint32_t value; } set[] = {
        {0xe18, 0}, {0x614, 0}, {0x644, 0}, {0x618, 0xffffffffu}, {0x648, 0xffffffffu}, {0xc44, 0xffffffffu}, {0xd44, 0xffffffffu},
        {0x24, 0x7f}, {0x20, 1}, {0x254, 0}, {0x260, GENI_PACKING_CFG0}, {0x264, GENI_PACKING_CFG1}, {0x284, GENI_PACKING_CFG0}, {0x288, GENI_PACKING_CFG1},
        {0x7c, 0}, {0x48, divide << 4 | 1u}, {0x278, counts}};
    if (r.read(0x40) & 1u) {
        r.write(0x604, 1u << 2);
        IODelay(500);
        if (r.read(0x40) & 1u) r.write(0x604, 1u << 1);
        IODelay(500);
    }
    for (uint32_t words = r.read(0x804) & 0x1ffffffu; words && words < 256; --words) (void)r.read(0x780);
    r.write(0x28, r.read(0x28) | 0x7fu);
    r.write(0xe30, r.read(0xe30) | 0xfu);
    r.write(0x258, r.read(0x258) & ~1u);
    for (const auto &s : set) r.write(s.at, s.value);
}

void touchDeliver(void *, const uint8_t *report, uint32_t length)
{
    surface_sleep_light(2);                                 // a finger on the screen: as a key (coverInput)
    surface_perf_person();
    // An upright display size in use (switch turn): the display driver says so and kern.surface_turn says which way up.
    gTouch->pointer.turn = __atomic_load_n(&surface_display_turned, __ATOMIC_RELAXED) ? 1u + (surface_turn_way & 1u) : 0u;
    surface_touch_report(&gTouch->pointer, report, length, microseconds());
}

int touchStart()
{
    gTouch = static_cast<Touch *>(IOMallocZero(sizeof(Touch)));
    if (!gTouch) return -2;
    // The panel's supply and reset, in the order of its ACPI power table (LIXC, D0): 49, 38, 5 ms, 48, 150 ms.
    Registers pins;
    if (!pins.open(kPins, 0x32000)) return -3;
    const bool first = pinHigh("touch", pins, 49), second = pinHigh("touch", pins, 38);
    if (first || second) IOSleep(5);
    if (pinHigh("touch", pins, 48) || first || second) IOSleep(150);
    IOLog("Surface touch: pin 43 (interrupt, not used): config=%x level=%x\n", pins.read(43 * 0x1000u), pins.read(43 * 0x1000u + 4));
    if (!pinFunction("touch", pins, 32, 1, 3) || !pinFunction("touch", pins, 33, 1, 3) || pins.faulted) return -3;
    if (!clocks(kTouchEngine, gTouch->gcc)) return -3;
    if (!gTouch->i2c.open(kTouchEngine.registers, 0x4000)) return -4;
    Registers &r = gTouch->i2c;
    IOLog("Surface touch: engine as found: protocol=%x status=%x clk=%x scl=%x dma=%x gran=%x pack=%x/%x ios=%x hw=%x/%x version=%x fault=%u\n",
          r.read(0x68) >> 8 & 0xff, r.read(0x40), r.read(0x48), r.read(0x278), r.read(0x258), r.read(0x254), r.read(0x260), r.read(0x264), r.read(0x908),
          r.read(0xe24), r.read(0xe28), wrapperVersion(kTouchEngine), unsigned(r.faulted));
    if (r.faulted) return -5;
    static const geni_i2c_io io = {nullptr, [](void *, uint32_t at) { return gTouch->i2c.read(at); },
                                   [](void *, uint32_t at, uint32_t v) { gTouch->i2c.write(at, v); }, [](void *) { return microseconds(); },
                                   [](void *, uint32_t us) { if (us >= 1000) IOSleep(us / 1000); else IODelay(us); }};
    int started = geni_i2c_start(&gTouch->bus, &io, 400000, GENI_I2C_IRQ_MASKED);
    if (started) {
        IOLog("Surface touch: engine set up anew (%s)\n", geni_i2c_result_name(started));
        i2cEngine(gTouch->i2c, kDivide400, kCounts400);
        started = geni_i2c_start(&gTouch->bus, &io, 400000, GENI_I2C_IRQ_MASKED);
    }
    if (started || r.faulted) {
        IOLog("Surface touch: engine not usable (%s)\n", geni_i2c_result_name(started));
        return -6;
    }
    // The table names 0x41 and, for some boards of the family, 0x16.
    static const uint8_t addresses[] = {0x41, 0x16};
    for (unsigned n = 0; n < sizeof(addresses); ++n) {
        i2c_hid_config config;
        i2c_hid_default_config(&config, addresses[n], 1);
        if (i2c_hid_begin(&gTouch->device, &gTouch->bus, &config, touchDeliver, nullptr) != 0) return -7;
        while (gTouch->device.state != I2C_HID_S_READY && gTouch->device.state != I2C_HID_S_FAILED && !r.faulted) {
            const uint32_t us = i2c_hid_step(&gTouch->device);
            if (us != I2C_HID_NO_WAKE) pause(us);
        }
        const i2c_hid_dev &d = gTouch->device;
        IOLog("Surface touch: address %x: %s (%s in %s, bus %s) %04x:%04x descriptor=%u input=%u nacks=%u irq=%x\n", addresses[n], i2c_hid_state_name(d.state),
              i2c_hid_failure_name(d.failure), i2c_hid_state_name(d.failed_in), geni_i2c_result_name(d.last_result), d.desc.vendor_id, d.desc.product_id,
              d.rdesc_len, d.desc.max_input, d.stats.nacks, gTouch->bus.last_status);
        if (d.state == I2C_HID_S_READY) break;
        if (r.faulted) return -8;
    }
    if (gTouch->device.state != I2C_HID_S_READY) return -9;
    for (uint32_t at = 0; at < gTouch->device.rdesc_len && at < 1024; at += 32) {
        char line[80];
        int n = 0;
        for (uint32_t k = at; k < at + 32 && k < gTouch->device.rdesc_len; ++k) n += snprintf(line + n, sizeof(line) - size_t(n), "%02x", gTouch->device.rdesc[k]);
        IOLog("Surface touch: descriptor %03x %s\n", at, line);
    }
    surface_touch &p = gTouch->pointer;
    if (!surface_touch_layout_find(gTouch->device.rdesc, gTouch->device.rdesc_len, &p.layout)) return -10;
    PE_parse_boot_argn("surface-touch-map", &p.map, sizeof(p.map));
    IOLog("Surface touch: report %x, %u contacts, x %d..%d, y %d..%d, map=%u\n", p.layout.report, p.layout.contacts, p.layout.x[0].low, p.layout.x[0].high,
          p.layout.y[0].low, p.layout.y[0].high, p.map);
    p.send = [](void *, const uint8_t report[SURFACE_POINTER_REPORT]) { if (gTouch->client) (void)surface_hid_report(gTouch->client, report, SURFACE_POINTER_REPORT); };
    gTouch->client = surface_hid_publish("Surface Touchscreen", gTouch->device.desc.vendor_id, gTouch->device.desc.product_id, 0x30000010u,
                                         surface_pointer_descriptor, surface_pointer_descriptor_length, SURFACE_POINTER_REPORT, nullptr, gTouch);
    if (!gTouch->client) return -11;
    // The touch screen beside it (surface-touch-fingers=0: not published, the pointer as before). The panel is 12 inches at 3:2:
    // 253.6 by 169.1 mm.
    unsigned fingers = 1;
    PE_parse_boot_argn("surface-touch-fingers", &fingers, sizeof(fingers));
    static uint8_t descriptor[768];
    const uint32_t length = fingers ? surface_screen_descriptor(descriptor, sizeof(descriptor), 2536, 1691) : 0;
    if (length) gTouch->screenClient = surface_screen_publish("Surface Touch Screen", gTouch->device.desc.vendor_id, gTouch->device.desc.product_id, 0x30000011u, descriptor,
                                                              length, SURFACE_SCREEN_REPORT, 20000);
    if (gTouch->screenClient) p.whole = touchWhole;
    IOLog("Surface touch: touch screen for macOS %s (%u-byte descriptor); sudo sysctl kern.surface_touch_fingers=0 goes back to the pointer\n",
          gTouch->screenClient ? "published" : "not published", length);
    return i2c_hid_run(&gTouch->device) ? -12 : 0;
}

void touchThread(void *, wait_result_t)
{
    const int failed = touchStart();
    if (failed) {
        gTouchState = failed;
        IOLog("Surface touch: not started (%d)\n", failed);
        thread_terminate(current_thread());
    }
    gTouchState = 1;
    while (!gTouch->i2c.faulted && gTouch->device.state != I2C_HID_S_FAILED) {
        const uint32_t us = i2c_hid_step(&gTouch->device);
        surface_touch_tick(&gTouch->pointer, microseconds());
        pause(us == I2C_HID_NO_WAKE ? 8000 : us);
    }
    gTouchState = -13;
    IOLog("Surface touch: ended: %s fault=%u\n", i2c_hid_failure_name(gTouch->device.failure), unsigned(gTouch->i2c.faulted));
    thread_terminate(current_thread());
}

// ---- The Bluetooth half of the wireless card ----------------------------------------------------------------------------------------
// surface-bt=1: switched on (pin 116), asked for its version, given its patch and settings from the system disk (SurfaceFirmware.h), reset, and left
// listening for eight seconds to count what advertises nearby (surface_hci.c). No Bluetooth device appears in macOS. Its address is not read, and
// nothing that names another device is logged.
// surface-bt=2: instead of listening it is given an address and handed to macOS as the serial device its own Bluetooth service looks for, /dev/cu.BLTH
// (package/qbt, from UniXNU/QcaBluetooth). Apple's service is left as it is. It expects one of Apple's own chips and may ask for things this one does not
// know; which commands it sends and what the chip answers is counted by number and logged (hci_ledger), nothing of their contents.

struct Bluetooth { Registers gcc, uart, pins; geni_uart line; hci port; };
Bluetooth *gBluetooth;

int bluetoothLoad(const char *name)
{
    uint8_t *file = nullptr;
    size_t size = 0;
    int r = surface_firmware_get(name, &file, &size);
    if (r) {
        IOLog("Surface Bluetooth: no %s on the disk (%d)\n", name, r);
        return r;
    }
    uint64_t begin = 0, end = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &begin);
    r = hci_load(&gBluetooth->port, file, static_cast<uint32_t>(size));
    absolutetime_to_nanoseconds(mach_absolute_time(), &end);
    IOLog("Surface Bluetooth: %s, %lu bytes in %llu ms: %d (events=%u line errors=%llu)\n", name, size, (end - begin) / 1000000, r, gBluetooth->port.events, gBluetooth->line.errors);
    IOFreeData(file, (size + 4095) & ~size_t(4095));
    return r;
}

// ---- handed to macOS (surface-bt=2) ----
struct Serve { hci_stream out, in; hci_ledger ledger; uint8_t address[6], held[256], sending[256]; uint32_t waiting, offset, heard, acks; volatile uint32_t power; };
Serve gServe;

// Of /chosen/unique-chip-id, locally administered, as en0's (YogaEthernet.cpp): the same at every start, so that paired devices know the machine again.
bool bluetoothAddress()
{
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
    bool some = false;
    if (id && id->getLength() >= 8) {
        uint64_t hash = 0xcbf29ce484222325ull;
        for (const char *c = "surface-bluetooth"; *c; ++c) hash = (hash ^ uint8_t(*c)) * 0x100000001b3ull;
        const uint8_t *bytes = static_cast<const uint8_t *>(id->getBytesNoCopy());
        for (unsigned i = 0; i < id->getLength(); ++i) { some |= bytes[i] != 0; hash = (hash ^ bytes[i]) * 0x100000001b3ull; }
        for (unsigned i = 0; i < 6; ++i) gServe.address[i] = uint8_t(hash >> (8 * i));
        gServe.address[0] = uint8_t((gServe.address[0] & 0xfc) | 2);
        if (some) chosen->setProperty("mac-address-bluetooth0", gServe.address, 6);
    }
    if (chosen) chosen->release();
    return some;
}

// What a device tree of Apple's has for the chip: a serial one (transport 1). Only with surface-bt=2, so that nothing looks for it otherwise.
bool bluetoothDescribe(IORegistryEntry *entry)
{
    uint32_t encoding = 1, speed = 115200;
    entry->setName("bluetooth");
    return entry->setProperty("device_type", const_cast<char *>("bluetooth"), 10) && entry->setProperty("transport-encoding", &encoding, 4) &&
           entry->setProperty("transport-speed", &speed, 4) && entry->setProperty("local-mac-address", gServe.address, 6);
}

void bluetoothPublish()
{
    static const qbt_transport_ops ops = {nullptr, [](void *) {}, [](void *, bool on) -> int {
        // macOS's Bluetooth service asks for power once, about 11 s into the start, and the serial device (qbt_tty.c, the component's
        // file) waits 30 s for the answer. The chip's two files go over the line at 115200 baud and it serves 31 s after its start,
        // which was 12 s in: the answer came 2 to 3 s after the 30 were over in every start since the login window came sooner
        // (builds 9366261 to e594385: 'open=0 packets out=0' to the end, Bluetooth off for macOS and AirDrop finding nobody). So
        // whoever asks while the chip is still starting is kept here, where no clock runs against it, 90 s at the most.
        for (unsigned waited = 0; gBluetoothState >= 0 && gBluetoothState < 2 && waited < 90000u; waited += 50u) IOSleep(50);   // 2: it serves
        if (gBluetoothState < 0) return 6;                                  // ENXIO: it did not start
        __atomic_store_n(&gServe.power, on ? 1u : 2u, __ATOMIC_RELEASE);
        return 0;
    }};
    const bool known = bluetoothAddress();
    bool node = false, nub = false;
    if (known) {
        IORegistryEntry *parent = IORegistryEntry::fromPath("/arm-io", gIODTPlane), *entry = new IORegistryEntry;
        node = parent && entry && entry->init() && bluetoothDescribe(entry) && entry->attachToParent(parent, gIODTPlane);
        if (entry) entry->release();                                        // its parent keeps it
        if (parent) parent->release();
        IOService *service = new IOService, *platform = IOService::getPlatform();
        nub = service && platform && service->init() && bluetoothDescribe(service) && service->attach(platform);
        if (nub) service->registerService();
        else if (service) service->release();
    }
    IOLog("Surface Bluetooth: for macOS: address=%u node=%u service=%u serial device=%d\n", unsigned(known), unsigned(node), unsigned(nub), qbt_transport_init(&ops));
}

void bluetoothNote(void *direction, const uint8_t *begin, uint32_t have, uint32_t)
{
    const bool out = direction != nullptr;
    const int i = hci_ledger_note(&gServe.ledger, begin, have);
    if (i < 0) return;
    auto &e = gServe.ledger.entry[i];
    const uint8_t seen = out ? 1 : e.status ? 4 : 2;                        // each command once, each kind of answer once
    if (e.told & seen) return;
    e.told |= seen;
    if (out) IOLog("Surface Bluetooth: macOS sends %04x (group %02x, %u bytes)\n", e.opcode, e.opcode >> 10, begin[3]);
    else if (e.status) IOLog("Surface Bluetooth: %04x refused by the chip: %02x\n", e.opcode, e.status);
}

int bluetoothServe()
{
    geni_uart &line = gBluetooth->line;
    const int set = hci_address_set(&gBluetooth->port, gServe.address);
    IOLog("Surface Bluetooth: address %s (%d)\n", set ? "not taken" : "set and read back", set);
    if (set) return set;
    gServe.out.packet = gServe.in.packet = bluetoothNote;
    gServe.out.ctx = &gServe;
    qbt_transport_power_result(true, 0, "WCN7850", 115200);
    gBluetoothState = 2;
    uint64_t told = microseconds();
    while (!gBluetooth->uart.faulted) {
        const uint32_t power = __atomic_exchange_n(&gServe.power, 0u, __ATOMIC_ACQ_REL);
        if (power) qbt_transport_power_result(true, 0, "WCN7850", 115200);  // it stays on; whoever opens it resets it with a command
        bool busy = false;
        if (gServe.waiting) {                                               // macOS had no room: the chip waits behind its flow control
            const uint32_t taken = qbt_transport_receive(gServe.held + gServe.offset, gServe.waiting);
            gServe.offset += taken;
            gServe.waiting -= taken;
            busy = taken != 0;
        }
        if (!gServe.waiting) {
            const uint32_t n = geni_uart_receive(&line, gServe.held, sizeof(gServe.held));
            gServe.offset = 0;
            gServe.waiting = hci_stream_pass(&gServe.in, gServe.held, n);
            busy |= n != 0;
        }
        // The chip's sender sleeps when idle and asks to be heard before every answer (0xfd, repeated). Nobody answered: boot 34 of
        // 2026-12-22 has macOS sending its reset and version commands, no packet coming back and about a hundred bytes a second taken
        // out of the line. The answer is one byte, 0xfc, between two of our own packets. This side never says that it sleeps, so the
        // chip goes on listening.
        if (gServe.in.wake_asks != gServe.heard && !gServe.out.at) {
            static const uint8_t awake = 0xfc;
            gServe.heard = gServe.in.wake_asks;
            if (geni_uart_send(&line, &awake, 1)) return -19;
            ++gServe.acks;
            busy = true;
        }
        if (uint32_t n = qbt_transport_tx_take(gServe.sending, sizeof(gServe.sending))) {
            n = hci_stream_pass(&gServe.out, gServe.sending, n);
            if (n && geni_uart_send(&line, gServe.sending, n)) return -19;
            busy = true;
        }
        if (microseconds() - told > 30000000) {
            told = microseconds();
            const hci_ledger &l = gServe.ledger;
            IOLog("Surface Bluetooth: macOS: open=%u packets out=%u in=%u dropped=%u/%u kinds=%u(+%u) last=%04x line errors=%llu; chip asked to be heard %u, answered %u, said it sleeps %u\n",
                  unsigned(qbt_transport_active()), gServe.out.packets, gServe.in.packets, gServe.out.dropped, gServe.in.dropped, l.count, l.lost, l.last_sent, line.errors,
                  gServe.in.wake_asks, gServe.acks, gServe.in.sleeps);
        }
        if (!busy) IOSleep(qbt_transport_active() ? 1 : 10);
    }
    return -20;
}

int bluetoothStart()
{
    gBluetooth = static_cast<Bluetooth *>(IOMallocZero(sizeof(Bluetooth)));
    if (!gBluetooth) return -12;
    Registers &pins = gBluetooth->pins;
    if (!pins.open(kPins, 0x75000)) return -13;
    for (unsigned n = 56; n < 60; ++n)
        if (!pinFunction("Bluetooth", pins, n, 1, 0)) return -13;
    if (!clocks(kBluetoothEngine, gBluetooth->gcc)) return -14;
    if (!gBluetooth->uart.open(kBluetoothEngine.registers, 0x4000)) return -15;
    static const geni_uart_io io = {nullptr, [](void *, uint32_t at) { return gBluetooth->uart.read(at); },
                                    [](void *, uint32_t at, uint32_t v) { gBluetooth->uart.write(at, v); }, [](void *, uint32_t us) { IODelay(us); }};
    const int started = geni_uart_start(&gBluetooth->line, &io, wrapperVersion(kBluetoothEngine), 4);
    IOLog("Surface Bluetooth: UART %d: protocol=%u version=%x fault=%u\n", started, gBluetooth->line.protocol, gBluetooth->line.version, unsigned(gBluetooth->uart.faulted));
    if (started || gBluetooth->uart.faulted) return -16;
    if (pinHigh("Bluetooth", pins, 116)) IOSleep(200);
    hci &port = gBluetooth->port;
    port.send = [](void *, const uint8_t *bytes, uint32_t length) { return geni_uart_send(&gBluetooth->line, bytes, length); };
    port.receive = [](void *, uint8_t *bytes, uint32_t room) { return geni_uart_receive(&gBluetooth->line, bytes, room); };
    port.wait_ms = [](void *, uint32_t ms) { IOSleep(ms); };
    hci_version version = {};
    int r = HCI_SILENT;
    for (unsigned attempt = 0; attempt < 3 && r; ++attempt) {
        if (attempt == 2) gBluetooth->uart.write(0x25c, gBluetooth->uart.read(0x25c) | 2u);      // without waiting for its flow control
        r = hci_version_get(&port, &version);
        IOLog("Surface Bluetooth: version: %d product=%x soc=%x rom=%x patch=%x (irq=%x rx=%x skipped=%u)\n", r, version.product, version.soc, version.rom, version.patch,
              gBluetooth->line.last_irq, gBluetooth->line.last_rx, port.skipped);
        if (gBluetooth->uart.faulted) return -17;
    }
    if (r) return r;
    IOSleep(300);                                           // 2200 until build e594385, for the log to reach the disk before the next step
    if (version.rom != 0x200) return -18;                   // the files on the disk are for this ROM (names end in 20)
    if ((r = bluetoothLoad("hmtbtfw20.tlv"))) return r;
    IOSleep(10);
    const int board = hci_board_get(&port, &version);
    IOLog("Surface Bluetooth: board %x (%d)\n", version.board, board);
    if ((r = bluetoothLoad(version.board == 0x10f ? "hmtnv20.b10f" : version.board == 0x112 ? "hmtnv20.b112" : "hmtnv20.bin"))) return r;
    uint8_t v[8] = {};
    r = hci_ready(&port, v);
    IOLog("Surface Bluetooth: running: %d hci=%x.%02x%02x lmp=%x maker=%02x%02x\n", r, v[0], v[2], v[1], v[3], v[5], v[4]);
    if (r) return r;
    if (surfaceSwitch("bt", 2) >= 2) return bluetoothServe();
    r = hci_listen(&port, 8000);
    IOLog("Surface Bluetooth: listened 8 s: %d, %u advertising reports\n", r, port.reports);
    return r;
}

void bluetoothThread(void *, wait_result_t)
{
    const bool serve = surfaceSwitch("bt", 2) >= 2;
    // Serving macOS: 3 s after the thread's start (10 until build e594385). The chip then serves about 24 s after the service has
    // asked, as in the starts where it worked (25 s, builds 4ee52ed and 1621796); the files wait for the disk by themselves.
    IOSleep(serve ? 3000 : 20000);
    const int failed = bluetoothStart();
    if (gBluetooth && gBluetooth->line.io.rd) geni_uart_stop(&gBluetooth->line);
    gBluetoothState = failed ? failed : 1;
    if (serve) qbt_transport_power_result(false, 5, "", 115200);            // EIO for whoever has it open or asks
    IOLog("Surface Bluetooth: %s (%d)\n", failed ? "stopped" : "works", failed);
    thread_terminate(current_thread());
}

void begin(const char *argument, void (*body)(void *, wait_result_t), volatile int &state)
{
    if (surfaceSwitch(argument, 1) < 1) return;                        // cover, touch and (since round 65) Bluetooth have shown that they work: on unless switched off
    thread_t thread = nullptr;
    if (kernel_thread_start(body, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else state = -1;
}

// ---- The bus of the cameras' power chip -------------------------------------------------------------------------------------------

struct CameraBus {
    Registers gcc, pins, i2c;
    geni_i2c bus;
    int state;                                               // 0 not opened yet, 1 open, negative: why not
};
CameraBus *gCameraBus;

int cameraBusStart()
{
    CameraBus &c = *gCameraBus;
    if (!c.pins.open(kPins, 0x16000) || !pinFunction("camera supply", c.pins, 20, 1, 3) || !pinFunction("camera supply", c.pins, 21, 1, 3)) return -3;
    if (!clocks(kCameraEngine, c.gcc)) return -3;
    if (!c.i2c.open(kCameraEngine.registers, 0x4000)) return -4;
    Registers &r = c.i2c;
    IOLog("Surface camera supply: engine as found: protocol=%x status=%x clk=%x scl=%x dma=%x hw=%x/%x version=%x fault=%u\n", r.read(0x68) >> 8 & 0xff, r.read(0x40),
          r.read(0x48), r.read(0x278), r.read(0x258), r.read(0xe24), r.read(0xe28), wrapperVersion(kCameraEngine), unsigned(r.faulted));
    if (r.faulted) return -5;
    static const geni_i2c_io io = {nullptr, [](void *, uint32_t at) { return gCameraBus->i2c.read(at); },
                                   [](void *, uint32_t at, uint32_t v) { gCameraBus->i2c.write(at, v); }, [](void *) { return microseconds(); },
                                   [](void *, uint32_t us) { if (us >= 1000) IOSleep(us / 1000); else IODelay(us); }};
    int started = geni_i2c_start(&c.bus, &io, 100000, GENI_I2C_IRQ_MASKED);
    if (started && (r.read(0x68) >> 8 & 0xff) == 3) {        // it runs the I2C firmware, only the settings are missing
        IOLog("Surface camera supply: engine set up anew (%s)\n", geni_i2c_result_name(started));
        i2cEngine(r, kDivide100, kCounts100);
        started = geni_i2c_start(&c.bus, &io, 100000, GENI_I2C_IRQ_MASKED);
    }
    if (started || r.faulted) {
        IOLog("Surface camera supply: engine not usable (%s)\n", geni_i2c_result_name(started));
        return -6;
    }
    return 1;
}

}  // namespace

// `sent` bytes to the cameras' power chip, then `got` bytes from it (SurfaceCamera.cpp, on its one thread). Its two addresses only; nothing
// happens on this bus before the first call. 0: done.
extern "C" int surface_camera_bus(unsigned device, const uint8_t *out, unsigned sent, uint8_t *in, unsigned got)
{
    if ((device != 8 && device != 9) || sent < 2 || sent > 4 || got > 4) return -1;
    if (!gCameraBus) gCameraBus = static_cast<CameraBus *>(IOMallocZero(sizeof(CameraBus)));
    if (!gCameraBus) return -2;
    CameraBus &c = *gCameraBus;
    if (!c.state) c.state = cameraBusStart();
    if (c.state != 1 || c.i2c.faulted) return -3;
    const int wrote = geni_i2c_write(&c.bus, static_cast<uint8_t>(device), out, sent, got != 0);
    if (wrote || !got) return wrote;
    return geni_i2c_read(&c.bus, static_cast<uint8_t>(device), in, got);
}

// For the wait of a sleep (SurfaceSleep.cpp, round 83): how many received words wait in the cover's serial port (GENI RX FIFO status).
// Called with the other cores off and interrupts masked: one register read.
extern "C" uint32_t surface_cover_listen(int begin, uint32_t heard[4])
{
    static struct sam_listen ear;
    if (gCoverState != 1 || !gCover || gCover->uart.faulted) return 0;
    if (begin) bzero(&ear, sizeof(ear));
    uint8_t bytes[64];
    for (unsigned n = 0; n < 8; ++n) {
        const uint32_t got = geni_uart_receive(&gCover->line, bytes, sizeof(bytes));
        if (!got) break;
        (void)sam_listen(&ear, bytes, got);
    }
    if (heard) { heard[0] = ear.bytes; heard[1] = ear.keys; heard[2] = ear.others; heard[3] = ear.last; }
    return ear.keys;
}

extern "C" void surface_input_probe(void)
{
    begin("cover", coverThread, gCoverState);
    begin("touch", touchThread, gTouchState);
    if (surfaceSwitch("bt", 2) >= 2) bluetoothPublish();
    begin("bt", bluetoothThread, gBluetoothState);
}

extern "C" void surface_input_report(void)
{
    if (gCoverState && gCover) {
        const sam &s = gCover->controller;
        IOLog("Surface cover: state=%d cover=%u reports=%llu/%llu frames=%llu broken=%llu repeated=%llu resent=%llu line errors=%llu\n", gCoverState, s.cover,
              s.device[0].reports, s.device[1].reports, s.count.frames, s.count.bad, s.count.repeated, s.count.resent, gCover->line.errors);
        const sam_battery &b = s.battery;
        surface_trackpad_report();
        if (b.fresh) IOLog("Surface battery: state=%x rate=%u remaining=%u of %u (new %u) mV=%u\n", b.state, b.rate, b.remaining, b.full, b.design, b.voltage);
    }
    if (gTouchState && gTouch) {
        const i2c_hid_stats &s = gTouch->device.stats;
        IOLog("Surface touch: state=%d polls=%u reports=%u errors=%u nacks=%u odd=%u frames=%llu\n", gTouchState, s.polls, s.reports, s.transfer_errors, s.nacks,
              s.bad_length + s.unknown_id + s.wrong_size, gTouch->pointer.frames);
    }
}
