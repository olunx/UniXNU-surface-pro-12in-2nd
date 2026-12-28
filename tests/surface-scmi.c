/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-scmi.c package/yoga-usb/surface_scmi.c */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "surface_scmi.h"

static uint32_t m[0x180 / 4] = {0, 1};
static unsigned pending, slow, silent, level[2] = {0, 0}, polls;
static uint32_t rd(void *c, uint32_t at) { (void)c; assert(at < 0x180); if (at == 4 && pending && ++polls > slow) { pending = 0; m[1] = 1; } return m[at / 4]; }
static void wr(void *c, uint32_t at, uint32_t v) { (void)c; assert(at < 0x180 && at % 4 == 0); m[at / 4] = v; }
static void nap(void *c, uint32_t us) { (void)c; (void)us; }
static void ring(void *c, uint32_t v)
{
    (void)c; (void)v;
    const uint32_t h = m[6], id = h & 0xff, d = m[7], a = m[8];
    uint32_t *p = m + 8, n = 0;
    int status = 0;
    if (silent) return;
    assert((h >> 10 & 0xff) == 0x13 && !(h >> 8 & 3) && !m[1]);
    if (id == 0) { p[0] = 0x40000; n = 1; }
    else if (id == 1) { p[0] = 2; p[1] = p[2] = p[3] = 0; n = 4; }
    else if (d > 1) status = -2;
    else if (id == 3) { const uint32_t w[8] = {0xea000000u, 0, d ? 3400000 : 3000000, d ? 13 : 9, 0, 0, 0, 0}; memcpy(p, w, 32); memcpy(p + 4, d ? "PDP1" : "PDP0", 5); n = 8; }
    else if (id == 4) {                                     /* 16 levels, at most 7 a message */
        const uint32_t left = 16 - a, now = left > 7 ? 7 : left;
        p[0] = now | (left - now) << 16;
        for (uint32_t k = 0; k < now; ++k) { const uint32_t w[5] = {a + k, 0, 0, 400000 + 250000 * (a + k), a + k}; memcpy(p + 1 + 5 * k, w, 20); }
        n = 1 + 5 * now;
    } else if (id == 6) { p[0] = 15; p[1] = 0; n = 2; }
    else if (id == 7) { if (a > 15) status = -2; else level[d] = a; }
    else if (id == 8) { p[0] = level[d]; n = 1; }
    else if (id == 0xb) { const uint32_t w[11] = {5, 0, 0x1a980118, 0, 4, 0x1a98011c, 0, 0xf}; memcpy(p, w, 44); n = 11; }
    else assert(0);
    m[7] = (uint32_t)status; m[5] = 8 + 4 * n; pending = 1; polls = 0;
}
int main(void)
{
    struct scmi_channel c = {.rd = rd, .wr = wr, .ring = ring, .wait_us = nap};
    struct scmi_perf p;
    slow = 9;
    assert(!scmi_perf_query(&c, &p) && p.version == 0x40000 && p.count == 2 && !c.failures);
    assert(p.domain[1].levels == 16 && p.domain[1].top_mhz == 4150 && p.domain[1].sustained_mhz == 3650 && !strcmp(p.domain[1].name, "PDP1"));
    assert(p.domain[0].fast.level == 0x1a980118 && p.domain[0].fast.bell_set == 0xf);
    /* The table itself is kept: what is asked for and its MHz, in the order given (two messages of seven and one of two). */
    for (uint32_t n = 0; n < 16; ++n) assert(p.domain[0].level_index[n] == n && p.domain[0].level_mhz[n] == 400 + 250 * n);
    assert(p.domain[1].level_index[15] == 15 && p.domain[1].level_mhz[15] == 4150 && p.domain[1].level_value[15] == 15 && !p.domain[1].left);
    uint32_t l = 0;
    assert(!scmi_perf_set(&c, 1, 13) && !scmi_perf_get(&c, 1, &l) && l == 13 && level[0] == 0);
    assert(scmi_perf_set(&c, 1, 99) == -2 && scmi_perf_set(&c, 7, 1) == -2);
    silent = 1;
    assert(scmi_perf_set(&c, 1, 1) == -101 && scmi_perf_set(&c, 1, 1) == -100);
    puts("PASS: SCMI query, set, refusal, silence");
    return 0;
}
