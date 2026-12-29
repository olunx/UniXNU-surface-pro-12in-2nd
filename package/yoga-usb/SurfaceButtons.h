// SPDX-License-Identifier: BSD-2-Clause-Patent
// The volume buttons on the tablet's edge, as the device showed them (switch vol; read in SurfaceSleep.cpp, which has the power chips'
// channels):
//   the button next to the power key, volume up: power chip 1, block 0x8d (line 6; kind 10, 13), status bit 0 clear while pressed.
//     Linux's reference board has volume up on that line too.
//   the other one, volume down: chip 11 on the arbiter's second bus, block 0x8c (line 5; kind 12, an input, the same pull-up as line 6
//     above, status 1 at rest). None of the 96 lines on the first bus moved when the owner held it down (build bbe8316, boot 46). Of the 88
//     on the other two buses (build 8d4626a, three boots) two only are inputs that are switched on and rest high: this one, and chip 3
//     line 12, which goes low by itself many times a minute with nobody near the tablet. That build looked for a line pressed twice
//     and took the second for the button, so the volume fell by itself. The search is gone. Not yet pressed under a build that reads this line,
//     so it is read where the switch says vol:2 (the start under test) and not where it says vol (every day's, volume up alone).
// Until bbe8316 this file had it otherwise: line 6 as the button further away, and chip 0, block 0x48, status bit 6 as the one next to
// the power key. That came from two presses the owner remembered and a pulse that happened to fall there. Boot 46 settled it: every
// press of the button next to the power key moved line 6, and block 0x48 is no button at all: it goes up for a tenth of a second
// every 62.5 seconds with nobody near it, so the volume moved by itself. It is not read any more.
// sudo sysctl kern.surface_volume_swap=1 changes the two round.
// What is decided from the status byte alone is here, so that the host test has it (tests/surface-buttons.cpp).
#pragma once
#include <stdint.h>

namespace surfaceButtons {
constexpr uint8_t kChip = 1, kBlock = 0x8d, kMask = 0x01;                // up: on the first bus; pressed: the bit is clear (the line is low)
constexpr uint8_t kFarBus = 1, kFarChip = 11, kFarBlock = 0x8c;          // down: on the second
constexpr uint8_t kUp = 1, kDown = 2;                                    // the report's bits
constexpr uint32_t kLongestMs = 15000;                                   // held longer than this is not a finger: let go, wait for a release

// The report macOS gets: one byte, bit 0 Volume Increment, bit 1 Volume Decrement (HID usage page 0x0c, Consumer).
constexpr uint8_t kDescriptor[] = {
    0x05, 0x0c,        // Usage Page (Consumer)
    0x09, 0x01,        // Usage (Consumer Control)
    0xa1, 0x01,        // Collection (Application)
    0x15, 0x00,        //   Logical Minimum (0)
    0x25, 0x01,        //   Logical Maximum (1)
    0x75, 0x01,        //   Report Size (1)
    0x95, 0x02,        //   Report Count (2)
    0x09, 0xe9,        //   Usage (Volume Increment)
    0x09, 0xea,        //   Usage (Volume Decrement)
    0x81, 0x02,        //   Input (Data, Variable, Absolute)
    0x95, 0x06,        //   Report Count (6)
    0x81, 0x01,        //   Input (Constant)
    0xc0,              // End Collection
};

struct Button { uint8_t armed, down, last; uint64_t since; };
struct State { Button near, far; uint8_t sent; };

// One look at one button (every 25 ms). It counts as pressed or let go when two looks in a row say so. It is not armed until it
// has been seen let go once: a status that reads "pressed" from the start (the wrong bit, a line that idles the other way) never
// becomes a key held down for ever, and neither does a button held longer than kLongestMs.
inline uint8_t look(Button &b, bool pressed, uint64_t nowMs)
{
    if (!b.armed) {
        if (!pressed) b.armed = 1;
        b.down = b.last = 0;
        return 0;
    }
    if (pressed != (b.down != 0)) {
        if (pressed == (b.last != 0)) {
            b.down = pressed;
            b.since = nowMs;
        }
    }
    b.last = pressed;
    if (b.down && nowMs - b.since > kLongestMs) b.armed = b.down = b.last = 0;
    return b.down;
}
// line: the status byte as read, below zero when the chip gave no answer (then: not pressed); other: the same of the other button's
// line, below zero while it is not known. The report byte for now.
inline uint8_t now(State &s, int line, int other, bool isUp, uint64_t nowMs)
{
    const uint8_t near = look(s.near, line >= 0 && !(line & kMask), nowMs) ? (isUp ? kUp : kDown) : 0;
    return near | (look(s.far, other >= 0 && !(other & kMask), nowMs) ? (isUp ? kDown : kUp) : 0);
}
// Before a sleep and after a wake: nothing is held, and the button is to be seen let go again first.
inline void rest(State &s) { s.near = s.far = Button{}; }
}  // namespace surfaceButtons
