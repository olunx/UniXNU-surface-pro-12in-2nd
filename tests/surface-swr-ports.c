/* SPDX-License-Identifier: MIT */
/* cc -Ipackage/yoga-usb tests/surface-swr-ports.c package/yoga-usb/surface_swr.c: two streams switched on and off, on a model of a
 * version 3.1 master with two devices: the bank not in use is filled first, the link changes bank on the broadcast, the channels
 * come with the second change, and at no time does the bank in use hold a half-written port. */
#include "surface_swr.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t reg[0x6000 / 4], lastRead, pending, deaf, changes, tornWrites;
static uint8_t dev[3][0x400], answer;
static uint32_t rd(void *c, uint32_t at)
{
    (void)c;
    if (at == 0x000) return 0x03010000;
    if (at == 0x100) return 0x164040cb;
    if (at == 0x5050) return pending ? 1u << 16 : 0;
    if (at == 0x5040) { assert(pending); pending = 0; return answer | (lastRead >> 16 & 0xf) << 8; }
    return reg[at / 4];
}
static void wr(void *c, uint32_t at, uint32_t v)
{
    (void)c; assert(at < 0x6000 && !(at & 3));
    const unsigned device = v >> 20 & 0xf, r = v & 0xffff, bank = reg[0x104c / 4] & 1;
    if (at == 0x5020) {
        if (device == 15) {                                           /* the broadcast: every device and the master change bank */
            assert((v >> 16 & 0xf) == 15 && (r == 0x60 || r == 0x70) && v >> 24 == 0x0f);
            if (!deaf) { reg[0x104c / 4] = r == 0x70; ++changes; }
            return;
        }
        assert(device == 1 || device == 2); assert(r < 0x400);
        if (r >= 0x120 && r < 0x130 + 0x10 && ((r >> 4) & 1) == bank && (r & 0xf) != 0) ++tornWrites;   /* a place changed in the bank in use */
        dev[device][r] = (uint8_t)(v >> 24);
        return;
    }
    if (at == 0x5024) { lastRead = v; assert(device == 1 || device == 2); answer = dev[device][r]; pending = 1; return; }
    if (at >= 0x1224 && at < 0x1224 + 0x100 * 8 && (at - 0x1224) % 0x100 < 0x80 && ((at - 0x1224) % 0x100) / 0x40 == bank && (at - 0x1224) % 0x40 != 8) ++tornWrites;
    reg[at / 4] = v;
}
static void nap(void *c, uint32_t ms) { (void)c; (void)ms; }
int main(void)
{
    const struct surface_swr_io io = {0, rd, wr, nap};
    /* The Surface's two amplifiers: the left one (device 2) on the master's port 1, the right one (device 1) on port 4. */
    const struct surface_swr_port ports[2] = {{2, 1, 1, 1, 0xff, 7, 0, 1}, {1, 1, 4, 2, 0xff, 7, 0, 1}};
    struct surface_swr_ports_report told;
    uint8_t ids[2] = {0, 0};
    dev[2][0x102] = 0x35;                                             /* a port left in another mode */
    reg[0x105c / 4] = 0x1200;                                         /* the second bank's frame word has more in it than the shape */
    assert(surface_swr_streams(&io, ids, ports, 2, 1, &told) == 0 && told.bank_before == 0 && told.bank_after == 0 && changes == 2 && !tornWrites);
    assert(told.master_word[0] == (1u << 24 | 0xffu << 16 | 1u << 8 | 7) && told.master_word[1] == (1u << 24 | 0xffu << 16 | 2u << 8 | 7) && !told.unread);
    assert(told.device_channels[0] == 1 && told.device_channels[1] == 1 && dev[2][0x102] == 0x30);
    assert(dev[2][0x122] == 7 && dev[2][0x124] == 1 && dev[2][0x125] == 0xff && dev[2][0x127] == 0 && dev[1][0x124] == 2 && dev[1][0x120] == 1);
    assert(reg[0x1234 / 4] == 0xf0 && reg[0x1238 / 4] == 0 && reg[0x122c / 4] == 0 && reg[0x1524 / 4] == told.master_word[1] && reg[0x105c / 4] == 0x120f);
    assert(dev[2][0x130] == 0 && (reg[(0x1224 + 0x40) / 4] >> 24) == 0);   /* the other bank: the places, no channel */
    assert(surface_swr_streams(&io, ids, ports, 2, 0, &told) == 0 && changes == 4 && !tornWrites && dev[2][0x120] == 0 && dev[1][0x120] == 0 && !(told.master_word[0] >> 24));
    deaf = 1;                                                         /* the link does not change bank: said, and nothing more is done */
    assert(surface_swr_streams(&io, ids, ports, 2, 1, &told) == SURFACE_SWR_BANK && told.bank_after == 0 && dev[2][0x120] == 0);
    puts("PASS: speaker link streams: two ports on and off through both banks, nothing changed in the bank in use, a link that does not change bank");
    return 0;
}
