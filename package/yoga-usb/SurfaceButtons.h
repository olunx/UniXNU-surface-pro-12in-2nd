// SPDX-License-Identifier: BSD-2-Clause-Patent
// The two volume buttons on the tablet's edge, as the device showed them (switch vol; read in SurfaceSleep.cpp, which has the power
// chips' channels). Found by watching every block of the power chips while the owner pressed them (switch keys):
//   the button next to the power key: power chip 0, block 0x48 (kind 7, 9), real-time status bit 6 set while pressed
//     (build 8367275, boot 45: 0 -> 40 for 0.9 s when the owner pressed it once; the same in build aa133c7, boot 44);
//   the other button: power chip 1, block 0x8d (line 6; kind 10, 13), status bit 0 clear while pressed
//     (boot 45: 1 -> 0 for 6.2 s while he held it; boots 38 and 43 the same). Linux's reference board has volume up there.
// The owner (2026-12-28): the first is the one next to the power key, the second the other one. Which of them is "up": he
// looked at the machine and said so the same day, the one next to the power key is up, the other one is down (Linux's reference board
// has them the other way round). sudo sysctl kern.surface_volume_swap=1 turns them round while the system runs.
// What is decided from the two status bytes alone is here, so that the host test has it (tests/surface-buttons.cpp).
#pragma once
#include <stdint.h>

namespace surfaceButtons {
constexpr uint8_t kNearChip = 0, kNearBlock = 0x48, kNearMask = 0x40;   // pressed: the bit is set
constexpr uint8_t kFarChip = 1, kFarBlock = 0x8d, kFarMask = 0x01;      // pressed: the bit is clear (the line is low)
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
// near, far: the two status bytes as read, below zero when the chip gave no answer (then: not pressed). The report byte for now.
inline uint8_t now(State &s, int near, int far, bool nearIsUp, uint64_t nowMs)
{
    const uint8_t n = look(s.near, near >= 0 && (near & kNearMask), nowMs), f = look(s.far, far >= 0 && !(far & kFarMask), nowMs);
    return static_cast<uint8_t>((n ? (nearIsUp ? kUp : kDown) : 0) | (f ? (nearIsUp ? kDown : kUp) : 0));
}
// Before a sleep and after a wake: nothing is held, and each button is to be seen let go again first.
inline void rest(State &s) { s.near = Button{}; s.far = Button{}; }
}  // namespace surfaceButtons
