// SPDX-License-Identifier: BSD-2-Clause-Patent
// The keyboard cover over a sleep, the part without hardware (round 82): when the Surface controller is told that the display is off
// and when that it is on again. Used by SurfaceInput.cpp's cover thread, checked by tests/surface-cover-sleep.cpp.
//
// What the notices do is Linux's documentation of them (drivers/platform/surface/aggregator/controller.c, ssam_ctrl_notif_display_off):
// with the display off the controller sends no event by itself; its wake line (pin 71 here) is high as long as one waits, and the
// events come when it is told the display is on again. On machines with a fixed keyboard the keys' light goes out with it; whether
// this cover's does is to be seen on the device. Only the two notices are used, no command to fetch single events.
//
// - Awake: display on.
// - A sleep is announced (the cores stop some seconds later): display off. An event that comes in those seconds (a finger leaving
//   the pad) raises the line; it is let out at once, 60 ms of display on, so that the wait begins with the line low and its next
//   rise means a new event. Twenty times at most.
// - The cores are back and macOS is not fully awake ("in the dark"): display on for two seconds if the line is high, so that what raised
//   it can come (round 87; until then at every return, which lit the keys each time macOS woke for itself. This controller sends the reports of
//   its cover with the display off, too). A report from the keys or the pad in that time is a person (the caller tells the sleep driver, which makes
//   the wake a full one); then it stays on. Nothing from a person: display off again, for the sleep macOS goes back to by itself,
//   and on again whenever the line rises.
#pragma once
#include <stdint.h>

namespace surfaceCover {
struct Watch {
    bool held;                                              // the controller has been told the display is off, and took it
    bool person;                                            // a report from the keys or the pad came in the dark
    uint32_t seen, turns;                                   // the sleep driver's count at the last look in the dark; events let out while a sleep is announced
    uint64_t again;                                         // ms: not before
};
enum Step { Leave, Off, On };

// phase and count: SurfaceSleep.cpp's surface_sleep_phase() and surface_sleep_count(). line: the wake line is high. The caller sends
// the notice and sets `held` by its result.
inline Step step(Watch &w, uint32_t phase, uint32_t count, bool line, uint64_t now)
{
    if (phase == 0) {
        w.person = false;
        w.turns = 0;
        w.again = 0;
        w.seen = count;
        return w.held ? On : Leave;
    }
    if (phase == 1 || phase == 3) {                         // 3 (round 87): only the display sleeps; the keys' light goes out with it
        if (!w.held) return now >= w.again ? Off : Leave;
        if (line && w.turns < 20) { ++w.turns; w.again = now + 60; return On; }
        return Leave;
    }
    if (count != w.seen) {                                  // back from another stop of the cores
        w.seen = count;
        w.person = false;
        w.again = now + 2000;
        return w.held && line ? On : Leave;
    }
    if (w.held) {
        if (!line) return Leave;
        w.again = now + 2000;
        return On;
    }
    return !w.person && now >= w.again ? Off : Leave;
}
}  // namespace surfaceCover
