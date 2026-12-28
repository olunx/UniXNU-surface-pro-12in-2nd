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

    // The clock as this machine's firmware leaves it is 3900 MHz. Followed: clearly down, and back.
    assert(followed(3900, 800, 3900) && followed(3900, 3000, 3700));
    assert(!followed(3900, 3900, 3900));                    // nothing happened
    assert(!followed(3900, 3500, 3900));                    // within what the measurement wanders
    assert(!followed(3900, 800, 800));                      // went down and stayed there
    assert(!followed(0, 0, 0) && !followed(3900, 0, 3900));
    std::printf("PASS: the look for this chip's speed controller: channel, level to go back to, clock followed\n");
    return 0;
}
