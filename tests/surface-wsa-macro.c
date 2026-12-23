/* SPDX-License-Identifier: GPL-2.0-only */
/* cc -Ipackage/yoga-usb tests/surface-wsa-macro.c package/yoga-usb/surface_wsa_macro.c: the speaker path switched on, on a block of
 * plain registers, and put back. */
#include "surface_wsa_macro.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t reg[0x1000 / 4], order[96], orders, stuck;
static uint32_t rd(void *c, uint32_t at) { (void)c; assert(at < 0x1000 && !(at & 3)); return reg[at / 4]; }
static void wr(void *c, uint32_t at, uint32_t v) { (void)c; assert(at < 0x1000 && !(at & 3)); if (at != stuck) reg[at / 4] = v; if (orders < 96) order[orders++] = at; }
int main(void)
{
    const struct surface_macro_io io = {0, rd, wr};
    struct surface_macro_state s;
    uint32_t before[0x1000 / 4];
    /* What a block might hold: an input word with the neighbouring field in use, a path muted with another rate, a mix path muted. */
    reg[0x100 / 4] = 0x35; reg[0x108 / 4] = 0x40; reg[0x400 / 4] = 0x12; reg[0x480 / 4] = 0x02; reg[0x414 / 4] = 0x54; reg[0x498 / 4] = 0x10;
    reg[0x504 / 4] = 0x83; reg[0x58c / 4] = 0x81; reg[0x408 / 4] = 0x64;
    memcpy(before, reg, sizeof reg);
    surface_macro_speakers_on(&io, &s);
    assert(s.input_was[0] == 0x35 && s.input_was[1] == 0x40 && !s.differ && s.changes == 8 + 2 + 2 * 11 + 1);
    assert(reg[0x100 / 4] == 0x31 && reg[0x108 / 4] == 0x42);                         /* channel 0 and channel 1, the other field kept */
    assert(reg[0x400 / 4] == 0x24 && reg[0x480 / 4] == 0x24 && s.path[0] == 0x24);    /* 48 kHz, clock on, mute off */
    assert(reg[0x408 / 4] == 0x6d && reg[0x488 / 4] == 0x09);                         /* the speakers' rate and the boost switch */
    assert(reg[0x410 / 4] == 0x3 && reg[0x430 / 4] == 0x11 && reg[0x404 / 4] == 0x4 && reg[0x44c / 4] == 0x1 && reg[0x4cc / 4] == 0x1);
    assert(reg[0x500 / 4] == 0x10 && reg[0x540 / 4] == 0x10 && reg[0x504 / 4] == 0xc7 && reg[0x544 / 4] == 0x44);
    assert(reg[0x58c / 4] == 0x01 && reg[0x498 / 4] == 0 && reg[0x418 / 4] == 0 && s.volume[0] == 0x54);
    /* The order within a path: muted before its clock goes on, the mute off last. */
    unsigned mute = 0, clock = 0, last = 0;
    for (unsigned i = 0; i < orders; ++i) if (order[i] == 0x400) { ++last; if (last == 2) mute = i; if (last == 3) clock = i; }
    assert(last == 4 && mute < clock);
    surface_macro_put_back(&io, &s);
    assert(!memcmp(before, reg, sizeof reg) && s.kept <= SURFACE_MACRO_KEPT && s.kept == 23);
    stuck = 0x44c;                                                                    /* a word that does not take: named, the rest goes on */
    surface_macro_speakers_on(&io, &s);
    assert(s.differ == 1 && s.first_differ == 0x44c && s.first_wanted == 1 && s.first_value == 0 && reg[0x480 / 4] == 0x24);
    puts("PASS: speaker path: both paths on in Linux's order at 48 kHz, every word read back, put back as found, a word that does not take");
    return 0;
}
