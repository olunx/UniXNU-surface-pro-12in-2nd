// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++17 -Ipackage/yoga-usb tests/surface-buttons.cpp
// SurfaceButtons.h: the volume button next to the power key from its line's status byte, against what the device showed (build bbe8316, boot 46).
#include "SurfaceButtons.h"
#include <cassert>
#include <cstdio>
#include <vector>
using namespace surfaceButtons;

namespace {
constexpr int kLetGo = 0x01, kPressed = 0x00;
struct Run {
    State s = {};
    uint64_t t = 0;
    std::vector<std::pair<uint64_t, uint8_t>> sent;   // when, what
    bool isUp = true;
    int other = -1;                                   // the other button's line, not known
    // Looks every 25 ms for `ms`, with this status byte; what macOS is told is noted when it changes.
    void pass(uint32_t ms, int line)
    {
        for (uint64_t end = t + ms; t < end; t += 25) {
            const uint8_t byte = now(s, line, other, isUp, t);
            if (byte != s.sent) { s.sent = byte; sent.push_back({t, byte}); }
        }
    }
};
}

int main()
{
    // The descriptor: 25 bytes, one byte of report (2 bits of buttons, 6 of padding), usages Volume Increment and Decrement.
    assert(sizeof(kDescriptor) == 25 && kDescriptor[1] == 0x0c && kDescriptor[15] == 0xe9 && kDescriptor[17] == 0xea && kDescriptor[24] == 0xc0);
    // The line boot 46 showed, and not the block that pulses by itself every 62.5 seconds (chip 0, 0x48).
    assert(kChip == 1 && kBlock == 0x8d);

    // At rest the line reads 1. A short press, then one held for 6.2 s (boot 45): volume up, one look later than the finger, as long as it.
    Run r;
    r.pass(5000, kLetGo);
    assert(r.sent.empty());
    r.pass(875, kPressed);
    r.pass(5000, kLetGo);
    assert(r.sent.size() == 2 && r.sent[0].second == kUp && r.sent[1].second == 0);
    assert(r.sent[0].first == 5025 && r.sent[1].first - r.sent[0].first == 875);
    r.pass(6200, kPressed);
    r.pass(1000, kLetGo);
    assert(r.sent.size() == 4 && r.sent[2].second == kUp && r.sent[3].second == 0 && r.sent[3].first - r.sent[2].first == 6200);
    // Other bits of the byte moving mean nothing.
    const size_t before = r.sent.size();
    r.pass(500, 0xff);
    r.pass(500, kLetGo);
    assert(r.sent.size() == before);

    // One look that differs (a glitch, 25 ms) is not a press, and one that differs during a press is not a release.
    r.pass(25, kPressed);
    r.pass(500, kLetGo);
    assert(r.sent.size() == before);
    r.pass(500, kPressed);
    r.pass(25, kLetGo);
    r.pass(500, kPressed);
    assert(r.sent.size() == before + 1 && r.sent.back().second == kUp);
    r.pass(100, kLetGo);
    assert(r.sent.size() == before + 2 && r.sent.back().second == 0);

    // The chip gives no answer: not pressed, and a press under way ends.
    r.pass(300, kPressed);
    assert(r.sent.back().second == kUp);
    r.pass(100, -1);
    assert(r.sent.back().second == 0);
    r.pass(1000, kLetGo);

    // Held longer than fifteen seconds is not a finger: let go, and nothing more until it has been seen let go.
    const size_t held = r.sent.size();
    r.pass(40000, kPressed);
    assert(r.sent.size() == held + 2 && r.sent[held].second == kUp && r.sent[held + 1].second == 0);
    assert(r.sent[held + 1].first - r.sent[held].first > kLongestMs && r.sent[held + 1].first - r.sent[held].first <= kLongestMs + 50);
    r.pass(1000, kLetGo);
    r.pass(200, kPressed);
    assert(r.sent.back().second == kUp);
    r.pass(200, kLetGo);

    // A status that reads "pressed" from the very first look (a line that idles the other way) is never a key.
    Run wrong;
    wrong.pass(60000, kPressed);
    assert(wrong.sent.empty());
    wrong.pass(500, kLetGo);
    wrong.pass(500, kPressed);
    assert(wrong.sent.size() == 1 && wrong.sent[0].second == kUp);

    // After a sleep nothing is held, and a button down across the wake waits for its release.
    r.pass(300, kPressed);
    assert(r.sent.back().second == kUp);
    rest(r.s);
    assert(now(r.s, kPressed, -1, true, r.t) == 0);
    r.s.sent = 0;
    const size_t woke = r.sent.size();
    r.pass(2000, kPressed);
    assert(r.sent.size() == woke);
    r.pass(200, kLetGo);
    r.pass(200, kPressed);
    assert(r.sent.size() == woke + 1 && r.sent.back().second == kUp);

    // Turned round while the system runs (kern.surface_volume_swap=1): the same button is volume down.
    Run swapped;
    swapped.isUp = false;
    swapped.pass(1000, kLetGo);
    swapped.pass(300, kPressed);
    swapped.pass(300, kLetGo);
    assert(swapped.sent.size() == 2 && swapped.sent[0].second == kDown && swapped.sent[1].second == 0);
    // The other button once its line is known: volume down, both at once, and changed round with the first.
    Run both;
    both.other = kLetGo; both.pass(1000, kLetGo);
    both.other = kPressed; both.pass(300, kLetGo); both.pass(300, kPressed); both.other = kLetGo; both.pass(300, kPressed); both.pass(300, kLetGo);
    assert(both.sent.size() == 4 && both.sent[0].second == kDown && both.sent[1].second == (kUp | kDown) && both.sent[2].second == kUp && both.sent[3].second == 0);
    both.isUp = false; both.other = kPressed; both.pass(300, kLetGo);
    assert(both.sent.back().second == kUp);

    // Chip 11 line 5 on the second bus, and not the line there that moves by itself (chip 3, line 12: block 0x93).
    assert(kFarBus == 1 && kFarChip == 11 && kFarBlock == 0x8c);
    puts("PASS: volume button: the device's presses, glitches, no answer, held too long, pressed from the start, after a sleep, turned round; the other one beside it");
    return 0;
}
