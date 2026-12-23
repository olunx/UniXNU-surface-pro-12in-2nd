/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-mhi.c package/yoga-usb/surface_mhi.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_mhi.h"

/* A modem: takes contexts, commands and buffers from shared memory as the specification has it, and insists on their being right. */
enum { WINDOW = 0x4000, CH = 0x1000, ER = 0x1800, BH = 0x400 };
static uint32_t reg[WINDOW / 4], booting, answer, silent, loops, lazy;
static uint32_t held = 1, rests, wakes, stubborn, deaf, bellsAfterWake;    /* the wake bell's value; M3 entered, left; refuses to rest; does not come back */
static uint8_t *mem;
static const uint64_t BASE = 0xa0000000;
static uint64_t doorbell[128], done[128], commanded;
static unsigned enabled[128], outs, ins, lastBytes, moreSeen;
static uint8_t last[70000];
static uint8_t *at(uint64_t a, uint32_t n) { assert(a >= BASE && a + n <= BASE + mhi_memory_needed()); return mem + (a - BASE); }
static uint64_t g64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t g32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint8_t *context(unsigned which, unsigned n) { return at((reg[(0x58 + 8 * which) / 4] | (uint64_t)reg[(0x5c + 8 * which) / 4] << 32) + n * 44, 44); }
static void event(unsigned r, uint64_t pointer, uint32_t low, uint32_t high)
{
    uint8_t *c = context(1, r);
    const uint64_t base = g64(c + 12), bytes = g64(c + 20), write = g64(c + 36);
    uint64_t read = g64(c + 28);
    assert(g32(c + 4) == 1 && base % bytes == 0);
    assert(read != write);                                          /* never a full ring in this test */
    uint8_t *e = at(read, 16);
    memcpy(e, &pointer, 8); memcpy(e + 8, &low, 4); memcpy(e + 12, &high, 4);
    read += 16;
    if (read == base + bytes) read = base;
    memcpy(c + 28, &read, 8);
}
static void commands(void)
{
    uint8_t *c = context(2, 0);
    const uint64_t base = g64(c + 12), bytes = g64(c + 20), write = g64(c + 36);
    if (!commanded) commanded = base;
    assert(write == (reg[0x70 / 4] | (uint64_t)reg[0x74 / 4] << 32));
    while (commanded != write) {
        const uint32_t word = g32(at(commanded, 16) + 12), ch = word >> 24;
        assert((word >> 16 & 0xff) == 18);
        uint8_t *k = context(0, ch);
        assert((g32(k) & 0xff) == 1 && (g32(k) >> 8 & 3) == (ch >= 100 ? 3 : 2) && g32(k + 4) == (ch & 1 ? 2u : 1u) && g64(k + 12) % g64(k + 20) == 0);
        enabled[ch] = 1;
        done[ch] = g64(k + 12);
        event(0, commanded, (answer ? answer : 1u) << 24, 0x21u << 16);
        commanded += 16;
        if (commanded == base + bytes) commanded = base;
    }
}
static void taken(unsigned ch)                                      /* what the host sent */
{
    uint8_t *k = context(0, ch);
    const uint64_t base = g64(k + 12), bytes = g64(k + 20), write = g64(k + 36);
    uint64_t end = 0;
    while (done[ch] != write) {
        const uint8_t *e = at(done[ch], 16);
        lastBytes = g32(e + 8);
        assert(g32(e + 12) == (2u << 16 | 1u << 9));
        memcpy(last, at(g64(e), lastBytes), lastBytes);
        end = done[ch];
        ++outs;
        done[ch] += 16;
        if (done[ch] == base + bytes) done[ch] = base;
        if (!lazy) event(g32(k + 8), end, 2u << 24, 0x22u << 16 | ch << 24);
    }
    if (lazy && end) event(g32(k + 8), end, 2u << 24, 0x22u << 16 | ch << 24);          /* one event for all of them */
}
static int deliver(unsigned ch, const uint8_t *data, uint32_t n, unsigned code)
{
    uint8_t *k = context(0, ch);
    const uint64_t base = g64(k + 12), bytes = g64(k + 20), write = g64(k + 36);
    if (done[ch] == write) return 0;
    const uint8_t *e = at(done[ch], 16);
    assert(n <= g32(e + 8));
    memcpy(at(g64(e), n), data, n);
    event(g32(k + 8), done[ch], code << 24 | n, 0x22u << 16 | ch << 24);
    done[ch] += 16;
    if (done[ch] == base + bytes) done[ch] = base;
    return 1;
}
static int rd(void *c, uint32_t o, uint32_t *v)
{
    (void)c;
    assert(o + 4 <= WINDOW && !(o & 3));
    if (silent) return 1;
    *v = reg[o / 4];
    return 0;
}
static void wr(void *c, uint32_t o, uint32_t v)
{
    (void)c;
    assert(o + 4 <= WINDOW && !(o & 3));
    reg[o / 4] = v;
    if (o == 0x38 && v & 2) { reg[o / 4] = 0; reg[0x48 / 4] = 0; booting = 5; }
    if (o == 0x38 && (v >> 8 & 0xff) == 5 && !stubborn) {          /* rest: only when the host does not hold it awake, from M0 */
        assert(held == 0 && (reg[0x48 / 4] >> 8 & 0xff) == 2);
        reg[0x48 / 4] = 1 | 5 << 8;
        event(0, 0, 5u << 24, 0x20u << 16);
        ++rests;
        return;
    }
    if (o == 0x38 && (v >> 8 & 0xff) == 2 && (reg[0x48 / 4] >> 8 & 0xff) == 5) {       /* and back */
        if (deaf) return;
        reg[0x48 / 4] = 1 | 2 << 8;
        event(0, 0, 2u << 24, 0x20u << 16);
        ++wakes;
        bellsAfterWake = 0;
        return;
    }
    if (o == 0x38 && (v >> 8 & 0xff) == 2 && (reg[0x48 / 4] >> 8 & 0xff) == 2 && stubborn) return;       /* told to stay as it is */
    if (o == 0x38 && (v >> 8 & 0xff) == 2) {
        assert(reg[0x48 / 4] & 1 && (reg[4] >> 16 & 0xff) == 6 && reg[4] >> 24 == 2 && reg[0x5c / 4] == 0 && reg[0x58 / 4] == BASE);
        assert(reg[0x88 / 4] >= BASE + mhi_memory_needed());
        reg[0x48 / 4] = 1 | 2 << 8;
        event(0, 0, 2u << 24, 0x20u << 16);
        reg[(BH + 0x28) / 4] = 2;
        event(0, 0, 2u << 24, 0x40u << 16);
    }
    if (o == 0x70) commands();
    if (o >= CH && o < CH + 1024 && !((o - CH) & 7)) {
        const unsigned ch = (o - CH) / 8;
        if (ch == 127) { assert(v <= 1); held = v; return; }
        assert(enabled[ch] && (reg[0x48 / 4] >> 8 & 0xff) != 5);    /* no bell while it rests */
        ++bellsAfterWake;
        doorbell[ch] = v | (uint64_t)reg[o / 4 + 1] << 32;
        assert(doorbell[ch] == g64(context(0, ch) + 36));
        if (!(ch & 1)) taken(ch);
    }
}
static void nap(void *c, uint32_t ms) { (void)c; (void)ms; assert(++loops < 100000); if (booting && !--booting) reg[0x48 / 4] = 1; }
static void say(void *c, const char *w, uint32_t a, uint32_t b, uint32_t d, uint32_t e) { (void)c; (void)w; (void)a; (void)b; (void)d; (void)e; }
static void barrier(void *c) { (void)c; }
static uint8_t got[70000];
static uint32_t gotBytes;
static void received(void *c, unsigned n, const uint8_t *d, uint32_t b, int more)
{
    (void)c;
    ++ins;
    moreSeen += (unsigned)more;
    assert(n == MHI_CONTROL_IN || n == MHI_DATA_IN);
    memcpy(got, d, gotBytes = b);
}
static void fresh(struct mhi *m)
{
    memset(reg, 0, sizeof(reg)); memset(enabled, 0, sizeof(enabled)); memset(done, 0, sizeof(done));
    memset(mem, 0xee, mhi_memory_needed());
    reg[0] = WINDOW; reg[2] = 0x01000000; reg[0x18 / 4] = CH; reg[0x20 / 4] = ER; reg[0x28 / 4] = BH; reg[0x48 / 4] = 1;
    commanded = loops = silent = answer = booting = lazy = outs = ins = moreSeen = rests = wakes = stubborn = deaf = 0;
    held = 1;
    *m = (struct mhi){.rd = rd, .wr = wr, .wait_ms = nap, .say = say, .barrier = barrier, .received = received, .memory = mem, .address = BASE, .bytes = mhi_memory_needed(), .window = WINDOW};
}
int main(void)
{
    struct mhi m;
    mem = aligned_alloc(65536, (mhi_memory_needed() + 65535) & ~65535u);
    uint8_t data[4096];
    for (unsigned i = 0; i < sizeof(data); ++i) data[i] = (uint8_t)(i * 7);
    for (unsigned late = 0; late < 3; ++late) {                     /* ready; still starting; left running by someone else */
        fresh(&m);
        if (late == 1) { reg[0x48 / 4] = 0; booting = 300; }
        if (late == 2) reg[0x48 / 4] = 1 | 2 << 8;
        assert(mhi_open(&m) == MHI_OK && m.stage == 2 && m.state == 2 && m.events == 2);
        assert(mhi_send(&m, MHI_CONTROL_OUT, data, 10) == MHI_REFUSED);
        assert(mhi_start(&m, 0) == MHI_OK && enabled[12] && enabled[13] && !enabled[100]);
        assert(mhi_start(&m, 1) == MHI_OK && enabled[100] && enabled[101]);
    }
    for (unsigned i = 1; i <= 1000; ++i) {                          /* round the rings many times */
        const uint32_t n = 1 + i * 13 % 2048;
        assert(mhi_send(&m, MHI_DATA_OUT, data, n) == MHI_OK);
        taken(100);                                                 /* in burst mode it looks by itself */
        if (i == 1) assert(outs == 1 && lastBytes == n && !memcmp(last, data, n));
        assert(mhi_send(&m, MHI_CONTROL_OUT, data, n) == MHI_OK && (mhi_poll(&m), 1) && lastBytes == n && !memcmp(last, data, n));
        assert(deliver(101, data, n, 2) && deliver(13, data, 16, 2) && mhi_poll(&m) == 2 && !m.errors && !m.odd);
        if (i % 40 == 0) { event(4, 0, 6u << 24, 0x22u << 16 | 100u << 24); mhi_poll(&m); }     /* asks for the bell */
    }
    assert(ins == 2000 && gotBytes == 713 && !memcmp(got, data, 713));
    unsigned filled = 0;                                            /* until it has no buffer left, then all at once, and it goes on */
    while (deliver(101, data, 100, 2)) ++filled;
    assert(filled == 127 && mhi_poll(&m) == 127 && deliver(101, data, 100, 3) && mhi_poll(&m) == 1 && moreSeen == 1);
    /* the host's sleep: the modem rests and comes back with everything where it was, and traffic goes on in both directions */
    for (unsigned round = 1; round <= 3; ++round) {
        assert(mhi_suspend(&m) == MHI_OK && m.state == 5 && rests == round && held == 0);
        assert(mhi_resume(&m) == MHI_OK && m.state == 2 && wakes == round && held == 1 && bellsAfterWake >= 2 && !m.dead && !m.errors);
        assert(mhi_send(&m, MHI_DATA_OUT, data, 60) == MHI_OK);
        taken(100);
        assert(lastBytes == 60 && deliver(101, data, 77, 2) && deliver(13, data, 16, 2) && mhi_poll(&m) >= 2 && gotBytes == 77 && !m.odd);
        assert(mhi_send(&m, MHI_CONTROL_OUT, data, 33) == MHI_OK && (mhi_poll(&m), 1) && lastBytes == 33);
    }
    assert(mhi_resume(&m) == MHI_OK && wakes == 3);                 /* found awake: nothing to do but the bells */
    stubborn = 1;                                                   /* it will not rest: told to stay awake again, and it works on */
    assert(mhi_suspend(&m) == MHI_NOT_M0 && held == 1 && rests == 3 && mhi_send(&m, MHI_CONTROL_OUT, data, 9) == MHI_OK && (mhi_poll(&m), 1) && lastBytes == 9);
    stubborn = 0;
    assert(mhi_suspend(&m) == MHI_OK);
    deaf = 1;                                                       /* it does not come back: from the beginning */
    assert(mhi_resume(&m) == MHI_NOT_M0 && wakes == 3);
    fresh(&m);                                                      /* the model starts anew with the host */
    assert(mhi_open(&m) == MHI_OK && mhi_start(&m, 0) == MHI_OK && mhi_start(&m, 1) == MHI_OK && held == 1);
    reg[0x48 / 4] = 1 | 0xffu << 8;                                 /* in an error when the host is back */
    assert(mhi_resume(&m) == MHI_DEAD && m.dead);
    /* the packets wait while the modem does not take any */
    fresh(&m); assert(!mhi_open(&m) && !mhi_start(&m, 0) && !mhi_start(&m, 1));
    lazy = 1;
    unsigned sent = 0;
    while (mhi_send(&m, MHI_DATA_OUT, data, 60) == MHI_OK && sent < 1000) ++sent;
    assert(sent == 127 && mhi_send(&m, MHI_DATA_OUT, data, 60) == MHI_BUSY);
    assert(mhi_suspend(&m) == MHI_BUSY && rests == 0 && held == 1); /* not with packets it has not taken */
    taken(100); mhi_poll(&m);
    assert(mhi_send(&m, MHI_DATA_OUT, data, 60) == MHI_OK && !m.odd);
    assert(mhi_send(&m, MHI_DATA_OUT, data, 2049) == MHI_REFUSED);
    /* nonsense from the modem */
    event(5, 0x1234, 2u << 24 | 9, 0x22u << 16 | 101u << 24); event(5, BASE + 8, 2u << 24 | 9, 0x22u << 16 | 101u << 24); event(0, 0, 0, 0x77u << 16); event(4, 0, 2u << 24, 0x22u << 16 | 55u << 24);
    const unsigned before = ins;
    mhi_poll(&m);
    assert(ins == before && m.errors == 2 && m.odd == 2);
    event(0, 0, 0xffu << 24, 0x20u << 16); mhi_poll(&m);
    assert(m.dead && mhi_send(&m, MHI_DATA_OUT, data, 60) == MHI_DEAD);
    fresh(&m); silent = 1; assert(mhi_open(&m) == MHI_SILENT);
    fresh(&m); reg[0x18 / 4] = 0x3fff0; assert(mhi_open(&m) == MHI_LAYOUT);
    fresh(&m); reg[0x48 / 4] = 0; assert(mhi_open(&m) == MHI_NOT_READY);
    fresh(&m); m.bytes -= 1; assert(mhi_open(&m) == MHI_NO_ROOM);
    fresh(&m); assert(!mhi_open(&m)); answer = 0x11; assert(mhi_start(&m, 0) == MHI_REFUSED);
    printf("PASS: modem bus: three ways to start, 4000 transfers, full rings, late bells, rest and back for the host's sleep, nonsense, crash; %u KB shared\n", mhi_memory_needed() / 1024);
    return 0;
}
