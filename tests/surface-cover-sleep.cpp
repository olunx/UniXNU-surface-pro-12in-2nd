// SPDX-License-Identifier: BSD-2-Clause-Patent
// package/yoga-usb/SurfaceCoverSleep.h: what the Surface controller is told over a sleep, case by case.
#include "SurfaceCoverSleep.h"
#include <cassert>
#include <cstdio>
using namespace surfaceCover;

int main()
{
    Watch w = {};
    uint64_t now = 100000;
    auto does = [&](uint32_t phase, uint32_t count, bool line) {
        const Step s = step(w, phase, count, line, now);
        if (s == Off) w.held = true;                        // the controller takes every notice here
        if (s == On) w.held = false;
        return s;
    };
    // Awake: nothing to tell, whatever the line does.
    assert(does(0, 0, false) == Leave && does(0, 0, true) == Leave && !w.held);
    // A sleep is announced: display off at once, then nothing while the line is low.
    assert(does(1, 0, false) == Off && w.held && does(1, 0, false) == Leave);
    // A finger leaves the pad: the event is let out, and 60 ms later the display is off again.
    now += 500;
    assert(does(1, 0, true) == On && !w.held && does(1, 0, true) == Leave);
    now += 59; assert(does(1, 0, false) == Leave);
    now += 1;  assert(does(1, 0, false) == Off && w.held && w.turns == 1);
    // The cores stop and come back for the line (count 1), in the dark: display on, two seconds to see who it was.
    now += 30000;
    assert(does(2, 1, true) == On && !w.held && !w.person);
    now += 1999; assert(does(2, 1, false) == Leave);
    now += 1;                                               // nobody: off again, for the sleep macOS goes back to
    assert(does(2, 1, false) == Off && w.held && does(2, 1, false) == Leave);
    // Still in the dark, the line rises once more: on again, and this time a key was pressed: it stays on.
    now += 4000;
    assert(does(2, 1, true) == On && !w.held);
    w.person = true;
    now += 5000;
    assert(does(2, 1, false) == Leave && does(2, 1, true) == Leave && !w.held);
    // macOS is fully awake: nothing more to tell, the marks are cleared.
    assert(does(0, 1, false) == Leave && !w.person && !w.turns);
    // A sleep ended by the cover or the power key: awake before the two seconds are over, the display is on and stays on.
    assert(does(1, 1, false) == Off);
    now += 60000;
    assert(does(2, 2, false) == Leave && w.held && does(0, 2, false) == On && !w.held);
    // A sleep called off before the cores stopped: display on again.
    assert(does(1, 2, false) == Off && does(0, 2, false) == On && !w.held);
    // Back in the dark by itself (count goes up) with nothing on the line, twice: the keys stay dark.
    assert(does(1, 2, false) == Off);
    for (uint32_t count = 3; count < 5; ++count) {
        now += 100000;
        assert(does(2, count, false) == Leave && w.held);
        now += 2000;
        assert(does(2, count, false) == Leave && w.held);
    }
    assert(does(0, 4, false) == On);
    // Only the display sleeps: off, and on again when it wakes.
    assert(does(3, 4, false) == Off && does(3, 4, false) == Leave && does(0, 4, false) == On && !w.held);
    // The controller refuses the notice (held stays as it was): asked again every time, nothing else changes.
    Watch r = {};
    assert(step(r, 1, 0, false, now) == Off && step(r, 1, 0, false, now) == Off && !r.held && step(r, 0, 0, false, now) == Leave);
    // Events without end while the sleep is announced: let out twenty times, then left.
    Watch many = {};
    many.held = true;
    for (unsigned n = 0; n < 20; ++n) { assert(step(many, 1, 0, true, now) == On); many.held = false; now += 60; assert(step(many, 1, 0, true, now) == Off); many.held = true; }
    assert(step(many, 1, 0, true, now) == Leave && many.turns == 20);
    puts("PASS: keyboard cover over a sleep: display off when announced, events let out before the cores stop, two seconds in the dark, a person, nobody, called off, refused");
    return 0;
}
