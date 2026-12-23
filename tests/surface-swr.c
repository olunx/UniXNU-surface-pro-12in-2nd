/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-swr.c package/yoga-usb/surface_swr.c: the look at the speaker bus on a model of the master. */
#include "surface_swr.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t reg[0x6000 / 4], order[32], orders, slept, attachAfter, noClock, alert;
static uint32_t answer, answers, wrongIds, flushes, lastCommand;   /* the read side: a word waits after a command, or nothing comes */
static uint32_t rd(void *c, uint32_t at)
{
    (void)c; assert(at < 0x6000 && !(at & 3));
    if (at == 0x014) return 1;                                             /* version 1's place: says nothing here */
    if (at == 0x5064) return (reg[0x004 / 4] & 1) && (reg[0x5060 / 4] & 1) && !noClock;
    if (at == 0x1090) return (reg[0x004 / 4] & 1) && reg[0x500 / 4] && slept >= attachAfter && !noClock ? 1u << 2 | (alert ? 2u : 1u) << 4 : 0;
    if (at == 0x5050) return answers ? 1u << 16 : 0;
    if (at == 0x5040) { assert(answers); --answers; uint32_t id = lastCommand >> 16 & 0xf; if (wrongIds) { --wrongIds; id ^= 1; } return answer | id << 8; }
    return reg[at / 4];
}
static void wr(void *c, uint32_t at, uint32_t v)
{
    (void)c; assert(at < 0x6000 && !(at & 3)); reg[at / 4] = v; if (orders < 32) order[orders++] = at;
    if (at == 0x308) ++flushes;
    if (at == 0x5024) lastCommand = v;
}
static void nap(void *c, uint32_t ms) { (void)c; slept += ms; }
int main(void)
{
    const struct surface_swr_io io = {0, rd, wr, nap};
    struct surface_swr_found f;
    memset(reg, 0, sizeof reg); reg[0] = 0x01070000;                       /* an older master: left alone */
    assert(surface_swr_look(&io, &f) == SURFACE_SWR_OLD && !orders);
    reg[0] = 0xffffffffu; assert(surface_swr_look(&io, &f) == SURFACE_SWR_OLD && !orders);
    reg[0] = 0x03010000; reg[0x100 / 4] = 0x164040cb; reg[0x1048 / 4] = 0x40;
    reg[0x530 / 4] = 0x02170204; reg[0x534 / 4] = 0x00002000; reg[0x538 / 4] = 0x02170204; reg[0x53c / 4] = 0x00002100;
    attachAfter = 120; slept = 0;
    assert(surface_swr_look(&io, &f) == SURFACE_SWR_OK && f.frames && f.attached == 2 && f.status == 0x14 && f.waited_ms == 120 && f.version == 0x03010000);
    assert(f.id1[0] == 0x02170204 && f.id2[1] == 0x2100 && !f.id1[2] && f.parameters == 0x164040cb);
    /* the order Linux starts it in: frame shape, enumeration, master, owner, clock, commands, then the component in three steps */
    const uint32_t want[] = {0x008, 0x101c, 0x500, 0x1048, 0x018, 0x5060, 0x314, 0x004, 0x004, 0x5008, 0x004};
    assert(orders == 11 && !memcmp(order, want, sizeof want) && reg[0x008 / 4] == 1 && f.old_state == 1);
    alert = 1; slept = 0; assert(surface_swr_look(&io, &f) == SURFACE_SWR_OK && f.attached == 2 && f.status == 0x24); alert = 0;   /* an alert is a device too */
    /* a register of device 2: the command's shape, its counter, a wrong answer thrown away, and nobody answering */
    uint8_t id = 0, value = 0;
    answer = 0x45; answers = 1;
    assert(surface_swr_read(&io, &id, 2, 0x3401, &value) == 0 && value == 0x45 && id == 1 && lastCommand == (0x3401u | 1u << 16 | 2u << 20 | 1u << 24) && !flushes);
    answer = 0x9a; answers = 2; wrongIds = 1;
    assert(surface_swr_read(&io, &id, 1, 0x3880, &value) == 0 && value == 0x9a && id == 2 && flushes == 1 && !answers);
    id = 14; answers = 0; flushes = 0; value = 7;
    assert(surface_swr_read(&io, &id, 1, 0x3401, &value) == -1 && value == 7 && id == 0 && flushes == 2);
    assert(reg[0x101c / 4] == 0x0f && reg[0x1048 / 4] == (0x40u | 0x1fu << 17) && reg[0x314 / 4] == 0x80000007u && reg[0x004 / 4] == 3 && reg[0x018 / 4] == 1);
    surface_swr_stop(&io); assert(!reg[0x004 / 4] && !reg[0x5060 / 4] && !reg[0x500 / 4]);
    attachAfter = 100000; slept = 0; orders = 0;                           /* nobody answers: a second, then the report */
    assert(surface_swr_look(&io, &f) == SURFACE_SWR_OK && f.frames && !f.attached && f.waited_ms == 1000);
    surface_swr_stop(&io); noClock = 1; slept = 0;                         /* the bus clock never comes: no long wait */
    assert(surface_swr_look(&io, &f) == SURFACE_SWR_NO_FRAMES && !f.frames && slept == 101 && !f.waited_ms);
    puts("PASS: speaker bus look: reset and started as Linux does, frames read at version 2's place, two devices found (attached or alert), a register read, nobody there, no clock, an old master left alone");
    return 0;
}
