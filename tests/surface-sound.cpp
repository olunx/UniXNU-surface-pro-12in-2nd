// SPDX-License-Identifier: BSD-2-Clause-Patent
// SurfaceSound.h: the timeline, the plan of what to hand to the audio processor, and taking a period out of the ring.
//   c++ -std=gnu++17 -Wall -Wextra -Werror -Ipackage/yoga-usb tests/surface-sound.cpp -o t && ./t
#include "SurfaceSound.h"
#include <assert.h>
#include <stdio.h>
#include <vector>
using namespace surfaceSound;

int main()
{
    // The time base this port runs with (24 MHz, timebase-hz=24000000: 125/3 ns a tick): 500 ticks a frame. And a 19.2 MHz timer.
    assert(ticksPerFrameQ32(125, 3) == 500ull << 32 && ticksPerFrameQ32(625, 12) == 400ull << 32 && ticksPerFrameQ32(0, 1) == 0);
    const uint64_t tick = ticksPerFrameQ32(125, 3), anchor = 1000000;
    assert(framesAt(anchor, anchor, tick) == 0 && framesAt(anchor - 5, anchor, tick) == 0 && framesAt(anchor + 499, anchor, tick) == 0);
    assert(framesAt(anchor + 500, anchor, tick) == 1 && framesAt(anchor + 24000000ull, anchor, tick) == 48000);
    assert(framesAt(anchor + 24000000ull * 86400 * 30, anchor, tick) == 48000ull * 86400 * 30 && framesAt(5, 1, 0) == 0);   // a month; no rate

    // Starting: the first period is the next one that begins, on a boundary (round 82; four periods ahead before).
    assert(firstPeriod(0) == 480 && firstPeriod(1) == 960 && firstPeriod(480) == 960 && firstPeriod(100000) == 100800);
    // In step: one period each time ten milliseconds have passed, none in between.
    uint64_t sent = firstPeriod(100000);
    assert(plan(sent, 100000, 8).count == 0 && plan(sent, 100319, 8).count == 0);
    Plan p = plan(sent, 100800, 8);
    assert(p.count == 1 && p.from == sent && !p.skipped);
    p = plan(sent, 100800 + 3 * 480, 8);                    // this side was held up for 30 ms: the four that are due, in order
    assert(p.count == 4 && p.from == sent && !p.skipped);
    p = plan(sent, 100800 + 3 * 480, 2);                    // only two buffers free: two now, the rest later
    assert(p.count == 2 && p.from == sent && !p.skipped && plan(sent, 100800, 0).count == 0);
    p = plan(sent, 100800 + 7 * 480, 8);                    // eight behind: still what the buffers hold
    assert(p.count == 8 && !p.skipped);
    p = plan(sent, 100800 + 8 * 480, 8);                    // nine behind: eight are left out, the one that is due now goes
    assert(p.count == 1 && p.skipped == 8 && p.from == sent + 8 * 480 && p.from + 480 == (100800 + 8 * 480 + kAhead * 480) / 480 * 480);
    p = plan(sent, 100800 + 48000, 0);                      // a second behind and no buffer free: the count of what is left out stands
    assert(p.count == 0 && p.skipped == 100 && p.from == sent + 100 * 480);
    assert(plan(sent + 4800, 100800, 8).count == 0);        // ahead of the time: nothing

    // Taking a period: copied in order, cleared in the ring, also across the ring's end.
    const uint32_t frames = 1000;
    std::vector<int16_t> ring(2 * frames), out(2 * kPeriod);
    for (uint32_t i = 0; i < 2 * frames; ++i) ring[i] = static_cast<int16_t>(i + 1);
    take(ring.data(), frames, 3 * frames + 100, out.data());
    for (uint32_t i = 0; i < 2 * kPeriod; ++i) assert(out[i] == static_cast<int16_t>(200 + i + 1));
    for (uint32_t i = 0; i < 2 * frames; ++i) assert(ring[i] == (i >= 200 && i < 200 + 2 * kPeriod ? 0 : static_cast<int16_t>(i + 1)));
    for (uint32_t i = 0; i < 2 * frames; ++i) ring[i] = static_cast<int16_t>(i + 1);
    take(ring.data(), frames, 800, out.data());             // 200 frames to the end, 280 from the start
    for (uint32_t i = 0; i < 400; ++i) assert(out[i] == static_cast<int16_t>(1600 + i + 1));
    for (uint32_t i = 0; i < 560; ++i) assert(out[400 + i] == static_cast<int16_t>(i + 1));
    for (uint32_t i = 0; i < 2 * frames; ++i) assert(ring[i] == (i < 560 || i >= 1600 ? 0 : static_cast<int16_t>(i + 1)));
    assert(kPeriodBytes == 1920 && kPeriodBytes <= kSlotBytes && kSlots * kSlotBytes <= 65536);
    // The ceiling: a fifth when nothing is said, 5 to 100 percent; every sample scaled towards zero, full scale untouched at 100.
    assert(kCeilingPercent == 20 && ceilingQ15(20) == 6553 && ceilingQ15(0) == ceilingQ15(5) && ceilingQ15(5) == 1638 && ceilingQ15(100) == 32768 && ceilingQ15(400) == 32768);
    std::vector<int16_t> loud(2 * kPeriod);
    for (uint32_t i = 0; i < 2 * kPeriod; ++i) loud[i] = i % 2 ? 32767 : -32768;
    loud[4] = 5; loud[5] = -5; loud[6] = 0;
    std::vector<int16_t> same = loud;
    quieter(same.data(), ceilingQ15(100));
    assert(same == loud);
    quieter(loud.data(), ceilingQ15(20));
    assert(loud[0] == -6553 && loud[1] == 6552 && loud[4] == 0 && loud[5] == 0 && loud[6] == 0 && loud[2 * kPeriod - 1] == 6552);
    {   // The microphones: where a captured period goes (lead of one period: the ring is written two periods ahead of now).
        Place q = capturePlace(5000, 100000, 480, 480, true);                 // the first after a start: placed afresh
        assert(q.moved && q.at == 100000 + 960 - 480);
        uint64_t next = q.at + 480, now = 100000;
        for (unsigned n = 0; n < 2000; ++n) {                                // in step, and late by up to 12 ms now and then: one behind the other
            now += 480;
            q = capturePlace(next, now + (n % 7 == 3 ? 576 : 0), 480, 480, false);
            assert(!q.moved && q.at == next);
            next += 480;
        }
        q = capturePlace(next, now + 480 + 800, 480, 480, false);              // 26 ms late: the plug-in has read past it; afresh
        assert(q.moved && q.at == now + 480 + 800 + 480);
        next = q.at + 480; now += 480 + 800;
        q = capturePlace(next, now + 480 * 5, 480, 5 * 480, false);                // five come back at once after a hold-up of 50 ms: still in step
        assert(!q.moved && q.at == next);
        q = capturePlace(next, now, 480, 4 * 480, false);                          // four at once without the time having passed: too far ahead
        assert(q.moved && q.at == now + 960 - 4 * 480);
        assert(capturePlace(0, 100, 1920, 480, true).at == 0);                 // never before the timeline's beginning
        q = capturePlace(7000, 7000 - 480 + 1440 - 720, 1920, 480, false);     // a lead of four periods: the band lies three periods lower
        assert(!q.moved);
        int16_t ring[8] = {9, 9, 9, 9, 9, 9, 9, 9};
        const int16_t both[8] = {100, 300, -200, -400, 32767, 32767, -32768, 0};
        int32_t peak[2] = {};
        captureStore(ring, 8, 6, both, 4, peak);                             // around the ring's end: the mean of the two channels
        assert(ring[6] == 200 && ring[7] == -300 && ring[0] == 32767 && ring[1] == -16384 && ring[2] == 9 && peak[0] == 32768 && peak[1] == 32767);
    }
    {   // The hiss: taken down by 24 dB or more alone, and beside a tone; the tone itself stays, 512 samples late.
        static Denoise clean;
        clean.prepare();
        uint32_t seed = 1;
        int32_t before = 0;
        uint64_t in = 0, out = 0, wrong = 0, heard = 0;
        static const int32_t wave[8] = {0, 7071, 10000, 7071, 0, -7071, -10000, -7071};                       // 6 kHz, in the middle of a frequency
        const auto tone = [&](unsigned i) { return i >= 4 * 48000 && (i / 9600) % 2 ? wave[i & 7] : 0; };     // 200 ms on, 200 off
        for (unsigned i = 0; i < 8 * 48000; ++i) {
            seed = seed * 1664525u + 1013904223u;
            const int32_t white = static_cast<int32_t>(seed >> 22) - 512, hiss = white - before;              // rises with the frequency, as the machine's does
            before = white;
            const int32_t w = clean.take(hiss + tone(i)), was = i >= 512 ? tone(i - 512) : 0;
            if (i >= 48000 && i < 4 * 48000) { in += static_cast<uint64_t>(hiss * hiss); out += static_cast<uint64_t>(w * w); }
            if (i >= 4 * 48000 && (i - 512) % 9600 >= 1024 && (i - 512) % 9600 < 9600 - 1024 && was) { heard += static_cast<uint64_t>(was * was); wrong += static_cast<uint64_t>((w - was) * (w - was)); }
            if (i == 4 * 48000 - 1) clean.reset();                                                            // a new recording: the noise is still known
            if (i >= 4 * 48000 + 512 && i < 4 * 48000 + 4096) assert(w < 400 && w > -400);
        }
        assert(out * 250 < in);
        assert(wrong * 100 < heard);                                                                          // a few hundredths of its strength at most
        clean.prepare();                                                                                      // full scale does not run over
        for (unsigned i = 0; i < 48000; ++i) { const int32_t v = i / 40 % 2 ? 32767 : -32768, w = clean.take(v); assert(w <= 32767 && w >= -32768); }
    }
    puts("PASS: sound device: the timeline, what to hand over (in step, held up, too far behind), a period out of the ring, the loudness ceiling");
    return 0;
}
