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
// A controller that names no limits (this machine's: 0..0, build 8367275, boot 45) still gives a table of levels. From the table: the
// level with the least MHz to go down to, and the level found to go back to. Nothing ({0, 0}) unless the level found is one of the
// table's and stands above the lowest: without a level known to be the present one, none is asked for.
struct Step { uint32_t low, back, lowMhz, backMhz; };
inline Step stepFromTable(const uint32_t *index, const uint32_t *mhz, uint32_t count, uint32_t found)
{
    Step s = {};
    uint32_t low = ~0u, at = ~0u;
    for (uint32_t n = 0; n < count; ++n) {
        if (mhz[n] && (low == ~0u || mhz[n] < mhz[low])) low = n;
        if (index[n] == found) at = n;
    }
    if (low == ~0u || at == ~0u || !mhz[at] || mhz[at] <= mhz[low]) return s;
    s.low = index[low]; s.lowMhz = mhz[low]; s.back = found; s.backMhz = mhz[at];
    return s;
}
// The clock followed: clearly slower at the lowest level, and back within a tenth of where it was.
inline bool followed(uint32_t before, uint32_t low, uint32_t after)
{
    return before && low && low < before - before / 5 && after > before - before / 10;
}
}  // namespace surfacePerf
