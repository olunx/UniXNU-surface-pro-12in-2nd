/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-wcn.c package/yoga-usb/surface_wcn.c package/wcn/MhiBoot.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_wcn.h"

/* A chip that boots as the real one: a primary loader that checks where and what the first part is, a secondary one that wants the rings set and fetches the
 * image through the table, posting an event for each step, then the firmware. */
#define BUS 0xa0000000ull
#define BHI 0x200u
#define BHIE 0x300u
#define BELL 0x400u
static uint32_t regs[0x200000 / 4], select_, ee, faultAt, count, silent, wrong, ticks, bells;
static uint8_t *memory, *fetched, *image;
static uint32_t size, imageBytes, sblDone, imageDone, m0, resets;
static uint64_t q(uint64_t bus) { uint64_t v; assert(bus >= BUS && bus + 8 <= BUS + size); memcpy(&v, memory + (bus - BUS), 8); return v; }
static uint64_t r64(uint32_t at) { return regs[at / 4] | (uint64_t)regs[at / 4 + 1] << 32; }
static void event(void)
{
    const uint64_t c = r64(0x60);
    uint64_t base = q(c + 12), len = q(c + 20), rp = q(c + 28);
    assert(base >= BUS && len == 512);
    rp += 16;
    if (rp == base + len) rp = base;
    memcpy(memory + (c + 28 - BUS), &rp, 8);
}
static int rd(void *x, uint32_t at, uint32_t *v)
{
    (void)x;
    assert(at + 4 <= sizeof regs && !(at & 3));
    if (faultAt && ++count >= faultAt) return 1;
    if (silent) { *v = ~0u; return 0; }
    *v = regs[at / 4];
    if (at >= 0x80000) *v = select_ == (0x1e081b0u >> 19) && at == 0x80000 + (0x1e081b0u & 0x7ffff) ? regs[at / 4] : 0x20;
    if (at == BHI + 0x28) *v = ee;
    return 0;
}
static void wr(void *x, uint32_t at, uint32_t v)
{
    (void)x;
    assert(at + 4 <= sizeof regs && !(at & 3));
    regs[at / 4] = v;
    if (at == 0x310c) { assert(v >> 30 == 1); select_ = v & 0x3f; }
    if (at == 0x3008 && v & 1) ++resets;
    if (at == 0x38 && v & 2) { regs[0x38 / 4] = 0; regs[0x48 / 4] = 0; }
    if (at == BHI + 0x18) {
        assert(resets == 1 && r64(0x58) && r64(0x60) && r64(0x68) && !(regs[(BHI + 8) / 4] & 0x7ffff) && regs[(BHI + 0x10) / 4] == 0x80000);
        assert(!memcmp(memory + (regs[(BHI + 8) / 4] - BUS), image, 0x80000));
        sblDone = ticks + 3;
    }
    if (at == 0x38 && v >> 8 == 2) { assert(sblDone && r64(0x60)); m0 = ticks + 2; }
    if (at == BHIE + 0x3c) {
        assert(ee == 1 && regs[(BHIE + 0x30) / 4] == 0);
        uint32_t got = 0;
        for (uint32_t i = 0; i < regs[(BHIE + 0x34) / 4]; i += 16) {
            const uint64_t e = regs[(BHIE + 0x2c) / 4] + (uint64_t)i, a = q(e), n = q(e + 8);
            assert(a >= BUS && a + n <= BUS + size && got + n <= imageBytes);
            memcpy(fetched + got, memory + (a - BUS), n);
            got += (uint32_t)n;
        }
        assert(got == imageBytes && !memcmp(fetched, image, got));
        imageDone = ticks + 4;
    }
    if (at >= BELL && at < BELL + 16) ++bells;
}
static void wait_ms(void *x, uint32_t ms)
{
    (void)x; (void)ms;
    ++ticks;
    if (sblDone && ticks == sblDone) {
        if (wrong == 1) { regs[(BHI + 0x2c) / 4] = 3u << 30; regs[(BHI + 0x30) / 4] = 77; return; }
        regs[(BHI + 0x2c) / 4] = 2u << 30;
        for (uint32_t a = 0x58; a < 0x70; a += 4) regs[a / 4] = 0;  /* starting over */
        regs[0x48 / 4] = 1;
    }
    if (m0 && ticks == m0) { ee = 1; regs[0x48 / 4] = 0x201; event(); }
    if (imageDone && ticks == imageDone && wrong != 2) { regs[(BHIE + 0x44) / 4] = 2u << 30 | regs[(BHIE + 0x3c) / 4]; event(); }
    if (imageDone && ticks == imageDone + 5 && wrong != 2) { ee = 2; event(); }
}
static void say(void *x, const char *w, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { (void)x; (void)w; (void)a; (void)b; (void)c; (void)d; }
static void publish(void *x) { (void)x; }
static int run(unsigned fault, unsigned how)
{
    memset(regs, 0, sizeof regs);
    regs[0x28 / 4] = BHI; regs[0x2c / 4] = BHIE; regs[0x20 / 4] = BELL; regs[0x3008 / 4] = 0;
    select_ = ee = count = ticks = bells = sblDone = imageDone = m0 = resets = 0;
    faultAt = fault; wrong = how; silent = how == 3;
    memset(memory, 0xee, size);
    struct wcn w = {.rd = rd, .wr = wr, .wait_ms = wait_ms, .say = say, .publish = publish, .memory = memory, .address = BUS, .bytes = size, .window = sizeof regs};
    const int r = wcn_start(&w, image, imageBytes);
    if (!r) assert(w.events >= 2 && bells >= 6);
    return r;
}
int main(void)
{
    imageBytes = 0x80000 * 2 + 12345;
    image = malloc(imageBytes); fetched = malloc(imageBytes);
    for (uint32_t i = 0; i < imageBytes; ++i) image[i] = (uint8_t)(rand() >> 7);
    size = wcn_memory_needed(imageBytes);
    assert(!(size & 4095) && wcn_interrupt_page(imageBytes) + 4096 == size);
    memory = aligned_alloc(4096, size);
    assert(run(0, 0) == WCN_OK);
    const uint32_t reads = 400;
    assert(run(0, 1) == WCN_BOOT);
    assert(run(0, 2) == WCN_BOOT);
    assert(run(0, 3) == WCN_SILENT);
    for (unsigned n = 1; n < reads; n += 3) { const int r = run(n, 0); assert(r == WCN_FAULT || r == WCN_SILENT || r == WCN_LAYOUT || r == WCN_OK || r == WCN_BOOT); }
    size -= 4096;
    assert(run(0, 0) == WCN_NO_ROOM);
    printf("PASS: WCN7850 firmware started; refused, hanging, silent and faulting chip\n");
    return 0;
}
