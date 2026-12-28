// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the look for this chip's speed controller decides from numbers alone (SurfacePerf.cpp, surface-perf=5); here so that the
// host test has them (tests/surface-perf-look.cpp).
#pragma once
#include <stdint.h>

namespace surfacePerf {
// A shared section is a message channel nobody is using: its state word says free and nothing else (bit 1 would be an error left
// behind), its flags are 0 or 1, and the length of the last message fits the section (0x180 bytes, 0x18 of them the header).
// Bytes that are somebody else's must not pass: a state word that merely has its lowest bit set does not.
inline bool channelFree(uint32_t state, uint32_t flags, uint32_t length)
{
    return state == 1u && flags <= 1u && length <= 0x168u;
}
// The level to ask for again after the lowest: the one found, if the controller named one inside its limits, else the highest it
// allows; 0 when it names none (then nothing is asked for at all).
inline uint32_t levelBack(uint32_t found, uint32_t low, uint32_t high)
{
    if (high <= low) return 0;
    return found > low && found <= high ? found : high;
}
// The clock followed: clearly slower at the lowest level, and back within a tenth of where it was.
inline bool followed(uint32_t before, uint32_t low, uint32_t after)
{
    return before && low && low < before - before / 5 && after > before - before / 10;
}
}  // namespace surfacePerf
