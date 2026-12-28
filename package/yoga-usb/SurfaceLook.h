// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the read-only looks (SurfaceLook.cpp) work out from numbers alone; tests/surface-look.cpp.
#pragma once
#include <stdint.h>

namespace surfaceLook {
// The picture a display timing interface makes, from its registers. They count in clocks: a line is `hsync` >> 16 of them, the frame's
// length and the picture's first and last clock are whole lines of that. With the wide bus (bit 0 of the second configuration word) two
// pixels go in one clock.
struct Timing { uint32_t width, height, across, down; };     // the picture, and with its blanking
inline Timing timing(uint32_t hsync, uint32_t vperiod, uint32_t vstart, uint32_t vend, uint32_t hdisplay, uint32_t config2)
{
    Timing t = {};
    const uint32_t line = hsync >> 16, each = config2 & 1 ? 2 : 1, first = hdisplay & 0xffff, last = hdisplay >> 16;
    if (!line || vend < vstart || last < first) return t;
    t.across = line * each;
    t.down = vperiod / line;
    t.width = (last - first + 1) * each;
    t.height = (vend - vstart + line) / line;                // from the first line's start to the last one's end, whole lines
    return t;
}
// Thousandths of a hertz, from a pixel clock in kHz and the picture with its blanking.
inline uint32_t refresh(uint32_t khz, uint32_t across, uint32_t down)
{
    return across && down ? static_cast<uint32_t>(uint64_t(khz) * 1000000u / (uint64_t(across) * down)) : 0;
}
// The pixel clock of a DisplayPort link in kHz: the link's symbol clock times M over N. rate: the link rate's code (27 MHz each).
inline uint32_t pixelClock(uint32_t rate, uint32_t m, uint32_t n)
{
    return n ? static_cast<uint32_t>(uint64_t(rate) * 27000u * m / n) : 0;
}
// A clock's register: on is bit 0 (asked for) with bit 31 (it stands still) clear. A power switch's second word: bit 16, power is up.
inline bool runs(uint32_t branch) { return (branch & 1u) && !(branch >> 31); }
inline bool powered(uint32_t second) { return second >> 16 & 1u; }
}  // namespace surfaceLook
