// SPDX-License-Identifier: BSD-2-Clause-Patent
// c++ -std=c++17 -Ipackage/yoga-usb tests/surface-perf-look.cpp
// SurfacePerfLook.h: what the look for this chip's speed controller (surface-perf=5) decides from numbers alone, against what this
// machine has shown and what a live channel shows.
#include "SurfacePerfLook.h"
#include <cassert>
#include <cstdio>
using namespace surfacePerf;

int main()
{
    // A channel nobody is using, as the controller leaves it: free, no flags, the last answer's length.
    assert(channelFree(1, 0, 0) && channelFree(1, 1, 0x24) && channelFree(1, 0, 0x168));
    // What this machine had where the reference board's section is (builds 7e8f5b8 and the look after it): somebody else's bytes.
    // The second has its lowest bit set and must not pass for that.
    assert(!channelFree(0x7575c0de, 0xc3f0c97f, 0x5afb9565));
    assert(!channelFree(0x81dd5a01, 0x6c4b618c, 0x98f94cca));
    assert(!channelFree(0x81dd5a01, 0, 0));
    // Busy, an error left behind, flags or a length that no message has.
    assert(!channelFree(0, 0, 0) && !channelFree(3, 0, 0) && !channelFree(1, 2, 0) && !channelFree(1, 0, 0x16c));

    // Back to the level found; to the highest allowed when the controller named none or one outside its limits; nothing without limits.
    assert(levelBack(13, 1, 20) == 13 && levelBack(20, 1, 20) == 20);
    assert(levelBack(0, 1, 20) == 20 && levelBack(1, 1, 20) == 20 && levelBack(25, 1, 20) == 20);
    assert(levelBack(13, 0, 0) == 0 && levelBack(13, 5, 5) == 0 && levelBack(13, 9, 3) == 0);

    // No limits named (this machine, boot 45: level 13 of 16, limits 0..0): the table says where to and back.
    {
        uint32_t index[16], mhz[16];
        for (uint32_t n = 0; n < 16; ++n) { index[n] = n; mhz[n] = 600 + 213 * n; }
        Step s = stepFromTable(index, mhz, 16, 13);
        assert(s.low == 0 && s.lowMhz == 600 && s.back == 13 && s.backMhz == 600 + 213 * 13);
        // The level found is not one of the table's, or is the lowest already, or the table is empty: nothing is asked for.
        s = stepFromTable(index, mhz, 16, 17);
        assert(!s.low && !s.back);
        s = stepFromTable(index, mhz, 16, 0);
        assert(!s.back);
        s = stepFromTable(index, mhz, 0, 13);
        assert(!s.back);
        // A table that is not in order, with levels that are not their own position, and an entry without a frequency.
        const uint32_t i2[4] = {40, 10, 30, 20}, m2[4] = {3800, 0, 900, 2400};
        s = stepFromTable(i2, m2, 4, 40);
        assert(s.low == 30 && s.lowMhz == 900 && s.back == 40 && s.backMhz == 3800);
        s = stepFromTable(i2, m2, 4, 10);                   // the level found has no frequency: not known to stand above the lowest
        assert(!s.back);
    }

    // The clock as this machine's firmware leaves it is 3900 MHz. Followed: clearly down, and back.
    assert(followed(3900, 800, 3900) && followed(3900, 3000, 3700));
    assert(!followed(3900, 3900, 3900));                    // nothing happened
    assert(!followed(3900, 3500, 3900));                    // within what the measurement wanders
    assert(!followed(3900, 800, 800));                      // went down and stayed there
    assert(!followed(0, 0, 0) && !followed(3900, 0, 3900));
    std::printf("PASS: the look for this chip's speed controller: channel, level to go back to, clock followed\n");
    return 0;
}
