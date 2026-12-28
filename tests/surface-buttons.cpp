// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++17 -Ipackage/yoga-usb tests/surface-buttons.cpp
// SurfaceButtons.h: the two volume buttons from the power chips' status bytes, against what the device showed (build 8367275, boot 45).
#include "SurfaceButtons.h"
#include <cassert>
#include <cstdio>
#include <vector>
using namespace surfaceButtons;

namespace {
struct Run {
    State s = {};
    uint64_t t = 0;
    std::vector<std::pair<uint64_t, uint8_t>> sent;   // when, what
    bool nearIsUp = false;                                   // the numbers below were written with the near one as down; the port's default is the last case
    // Looks every 25 ms for `ms`, with these two status bytes; what macOS is told is noted when it changes.
    void pass(uint32_t ms, int near, int far)
    {
        for (uint64_t end = t + ms; t < end; t += 25) {
            const uint8_t byte = now(s, near, far, nearIsUp, t);
            if (byte != s.sent) { s.sent = byte; sent.push_back({t, byte}); }
        }
    }
};
}

int main()
{
    // The descriptor: 25 bytes, one byte of report (2 bits of buttons, 6 of padding), usages Volume Increment and Decrement.
    assert(sizeof(kDescriptor) == 25 && kDescriptor[1] == 0x0c && kDescriptor[15] == 0xe9 && kDescriptor[17] == 0xea && kDescriptor[24] == 0xc0);

    // Boot 45 as it was: at rest the near block reads 0 and the far line 1. The near button for 0.9 s (0 -> 40 -> 0), then the
    // far one held for 6.2 s (1 -> 0 -> 1). Turned round here (kern.surface_volume_swap=1): near is down, far is up.
    Run r;
    r.pass(5000, 0x00, 0x01);
    assert(r.sent.empty());
    r.pass(875, 0x40, 0x01);
    r.pass(5000, 0x00, 0x01);
    assert(r.sent.size() == 2 && r.sent[0].second == kDown && r.sent[1].second == 0);
    assert(r.sent[0].first == 5025 && r.sent[1].first - r.sent[0].first == 875);        // one look later than the finger, as long as the finger
    r.pass(6200, 0x00, 0x00);
    r.pass(1000, 0x00, 0x01);
    assert(r.sent.size() == 4 && r.sent[2].second == kUp && r.sent[3].second == 0 && r.sent[3].first - r.sent[2].first == 6200);
    // Both at once: both bits.
    r.pass(500, 0x40, 0x00);
    assert(r.sent.back().second == (kUp | kDown));
    r.pass(500, 0x00, 0x01);
    assert(r.sent.back().second == 0);
    // Other bits of the two bytes moving mean nothing.
    const size_t before = r.sent.size();
    r.pass(500, 0xbf, 0xff);
    r.pass(500, 0x00, 0x01);
    assert(r.sent.size() == before);

    // One look that differs (a glitch, 25 ms) is not a press, and one that differs during a press is not a release.
    r.pass(25, 0x40, 0x01);
    r.pass(500, 0x00, 0x01);
    assert(r.sent.size() == before);
    r.pass(500, 0x40, 0x01);
    r.pass(25, 0x00, 0x01);
    r.pass(500, 0x40, 0x01);
    assert(r.sent.size() == before + 1 && r.sent.back().second == kDown);
    r.pass(100, 0x00, 0x01);
    assert(r.sent.size() == before + 2 && r.sent.back().second == 0);

    // The chip gives no answer: not pressed, and a press under way ends.
    r.pass(300, 0x00, 0x00);
    assert(r.sent.back().second == kUp);
    r.pass(100, -1, -1);
    assert(r.sent.back().second == 0);
    r.pass(1000, 0x00, 0x01);

    // Held longer than fifteen seconds is not a finger: let go, and nothing more until it has been seen let go.
    const size_t held = r.sent.size();
    r.pass(40000, 0x40, 0x01);
    assert(r.sent.size() == held + 2 && r.sent[held].second == kDown && r.sent[held + 1].second == 0);
    assert(r.sent[held + 1].first - r.sent[held].first > kLongestMs && r.sent[held + 1].first - r.sent[held].first <= kLongestMs + 50);
    r.pass(1000, 0x00, 0x01);
    r.pass(200, 0x40, 0x01);
    assert(r.sent.back().second == kDown);
    r.pass(200, 0x00, 0x01);

    // A status that reads "pressed" from the very first look (the wrong bit, a line that idles the other way) is never a key.
    Run wrong;
    wrong.pass(60000, 0x40, 0x00);
    assert(wrong.sent.empty());
    wrong.pass(500, 0x00, 0x01);
    wrong.pass(500, 0x40, 0x01);
    assert(wrong.sent.size() == 1 && wrong.sent[0].second == kDown);

    // After a sleep nothing is held, and a button down across the wake waits for its release.
    r.pass(300, 0x40, 0x01);
    assert(r.sent.back().second == kDown);
    rest(r.s);
    assert(now(r.s, 0x40, 0x01, false, r.t) == 0);
    r.s.sent = 0;
    const size_t woke = r.sent.size();
    r.pass(2000, 0x40, 0x01);
    assert(r.sent.size() == woke);
    r.pass(200, 0x00, 0x01);
    r.pass(200, 0x40, 0x01);
    assert(r.sent.size() == woke + 1 && r.sent.back().second == kDown);

    // The port's default (the owner, 2026-12-28): the one next to the power key is up.
    Run swapped;
    swapped.nearIsUp = true;
    swapped.pass(1000, 0x00, 0x01);
    swapped.pass(300, 0x40, 0x01);
    swapped.pass(300, 0x00, 0x00);
    assert(swapped.sent.size() == 2 && swapped.sent[0].second == kUp && swapped.sent[1].second == kDown);   // one let go and the other pressed in the same look
    puts("PASS: volume buttons: the device's two presses, both at once, glitches, no answer, held too long, pressed from the start, after a sleep, turned round");
    return 0;
}
