/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_wcn.h"

#define SEGMENT 0x80000u                                            /* also the boot loader's share: the first 512 KiB */
#define PAGE 4096u
#define CTX 44u                                                     /* bytes of a channel, event or command context */
#define CHANNELS 128u
#define EL 16u
static const uint32_t ring_bytes[2] = {32 * EL, 256 * EL};
#define COMMANDS (8 * EL)

static uint32_t align(uint32_t v, uint32_t to) { return (v + to - 1) & ~(to - 1); }
static uint32_t table_at(uint32_t image) { return align(image, SEGMENT); }
static uint32_t rings_at(uint32_t image) { return table_at(image) + PAGE; }
static uint32_t rings_bytes(void) { return align(align((CHANNELS + 3) * CTX, PAGE) + ring_bytes[0] + ring_bytes[1] + COMMANDS, PAGE); }
uint32_t wcn_interrupt_page(uint32_t image) { return rings_at(image) + rings_bytes(); }
uint32_t wcn_memory_needed(uint32_t image) { return wcn_interrupt_page(image) + PAGE; }

static uint32_t rd(struct wcn *w, uint32_t at)
{
    uint32_t v = ~0u;
    if (at + 4 > w->window || w->faults > 8) return ~0u;
    if (w->rd(w->ctx, at, &v)) { ++w->faults; return ~0u; }
    return v;
}
static void wr(struct wcn *w, uint32_t at, uint32_t v) { if (at + 4 <= w->window && w->faults <= 8) w->wr(w->ctx, at, v); }

/* Registers from 0x80000 on are seen through a window of 512 KiB that 0x310c selects. */
static uint32_t through(struct wcn *w, uint32_t at)
{
    if (at < 0x80000u) return at;
    if (w->selected != at >> 19) {
        w->selected = at >> 19;
        wr(w, 0x310c, 0x40000000u | (at >> 19 & 0x3fu));
        (void)rd(w, 0x310c);
    }
    return 0x80000u + (at & 0x7ffffu);
}
static uint32_t chip(struct wcn *w, uint32_t at) { return rd(w, through(w, at)); }
static void chip_set(struct wcn *w, uint32_t at, uint32_t v) { const uint32_t o = through(w, at); wr(w, o, v); }

static void put32(uint8_t *p, uint32_t v) { for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> 8 * i); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static uint64_t get64(const uint8_t *p) { uint64_t v = 0; for (unsigned i = 8; i--;) v = v << 8 | p[i]; return v; }
static void set64(struct wcn *w, uint32_t at, uint64_t v) { wr(w, at, (uint32_t)v); wr(w, at + 4, (uint32_t)(v >> 32)); }

/* ath12k_pci_power_up: out of power saving, interrupts and the warm start mark cleared, the chip and its MHI block reset. */
static int power_up(struct wcn *w)
{
    w->selected = ~0u;
    uint32_t v = chip(w, 0x1e081b0u);
    for (unsigned i = 0; v != 0x111u && i < 5; ++i) {
        if (v == ~0u) w->wait_ms(w->ctx, 5);
        chip_set(w, 0x1e081b0u, 0x111u);
        v = chip(w, 0x1e081b0u);
    }
    const uint32_t ltssm = v;
    chip_set(w, 0x1e40304u, chip(w, 0x1e40304u) | 0x10u);
    w->wait_ms(w->ctx, 5);
    chip_set(w, 0x1e08228u, ~0u);
    chip_set(w, 0x1f8031cu, chip(w, 0x1f8031cu) & ~4u);
    static const uint16_t vectors[] = {0x360, 0x368, 0x394, 0x39c};
    for (unsigned i = 0; i < 4; ++i) wr(w, vectors[i], 0);
    const uint32_t cookie = chip(w, 0x1f80500u), warm = chip(w, 0x1f80504u);
    w->wait_ms(w->ctx, 10);
    chip_set(w, 0x1f80504u, 0);
    w->wait_ms(w->ctx, 10);
    const uint32_t cause = chip(w, 0x1f8060cu);
    v = rd(w, 0x3008);
    if (v == ~0u) return WCN_SILENT;
    wr(w, 0x3008, v | 1u);
    (void)rd(w, 0x3008);
    w->wait_ms(w->ctx, 10);
    wr(w, 0x3008, v & ~1u);
    (void)rd(w, 0x3008);
    w->wait_ms(w->ctx, 10);
    if (rd(w, 0x3008) == ~0u) return WCN_SILENT;
    w->selected = ~0u;                                              /* the reset cleared the selection */
    const uint32_t before = rd(w, MHI_STATUS);
    wr(w, MHI_CTRL, MHI_CTRL_RESET);
    w->wait_ms(w->ctx, 10);
    w->say(w->ctx, "chip: link word, cookie, warm mark, reset cause", ltssm, cookie, warm, cause);
    w->say(w->ctx, "chip: MHI status before and after its reset, offsets", before, rd(w, MHI_STATUS), rd(w, MHI_BHIOFF), rd(w, MHI_BHIEOFF));
    return w->faults ? WCN_FAULT : WCN_OK;
}

/* The device context (mhi_init_dev_ctxt, mhi_init_mmio): channels left disabled, a control and a data event ring, the command ring. */
static void rings(struct wcn *w, uint32_t at, int fresh)
{
    uint8_t *m = w->memory + at;
    const uint64_t bus = w->address + at;
    const uint32_t events = CHANNELS * CTX, commands = events + 2 * CTX;
    uint32_t cursor = align(commands + CTX, PAGE);
    uint64_t last[2];
    for (unsigned r = 0; r < 2; ++r) {
        uint8_t *c = m + events + r * CTX;
        const uint64_t base = bus + cursor;
        last[r] = base + ring_bytes[r] - EL;
        if (fresh) {
            put32(c, r ? 1u << 16 : 0);                             /* moderation: 1 ms for data */
            put32(c + 4, 1);
            put32(c + 8, r + 1);                                    /* interrupt vector */
            put64(c + 12, base);
            put64(c + 20, ring_bytes[r]);
            put64(c + 28, base);
            put64(c + 36, last[r]);
        } else last[r] = get64(c + 36);
        cursor += ring_bytes[r];
    }
    if (fresh) {
        uint8_t *c = m + commands;
        put64(c + 12, bus + cursor);
        put64(c + 20, COMMANDS);
        put64(c + 28, bus + cursor);
        put64(c + 36, bus + cursor);
    }
    w->publish(w->ctx);
    set64(w, 0x58, bus);
    set64(w, 0x60, bus + events);
    set64(w, 0x68, bus + commands);
    set64(w, 0x80, 0);
    set64(w, 0x88, 0xffffffffu);
    set64(w, 0x98, 0);
    set64(w, 0xa0, 0xffffffffu);
    wr(w, 0x10, (rd(w, 0x10) & 0xffffu) | 2u << 16);
    const uint32_t bell = rd(w, 0x20);
    if (bell < w->window - 16) for (unsigned r = 0; r < 2; ++r) set64(w, bell + 8 * r, last[r]);
}

/* Events the chip posted are taken: the ring is free again up to just before them. */
static void events(struct wcn *w, uint32_t at)
{
    const uint32_t bell = rd(w, 0x20);
    for (unsigned r = 0; r < 2; ++r) {
        uint8_t *c = w->memory + at + CHANNELS * CTX + r * CTX;
        const uint64_t base = get64(c + 12), length = get64(c + 20), read = get64(c + 28), write = get64(c + 36);
        if (read < base || read >= base + length || (read - base) % EL) continue;
        const uint64_t next = read == base ? base + length - EL : read - EL;
        if (next == write) continue;
        put64(c + 36, next);
        w->publish(w->ctx);
        if (bell < w->window - 16) set64(w, bell + 8 * r, next);
        ++w->events;
    }
}

static uint32_t boot_rd(void *ctx, uint32_t at) { return rd((struct wcn *)ctx, at); }
static void boot_wr(void *ctx, uint32_t at, uint32_t v) { wr((struct wcn *)ctx, at, v); }

int wcn_start(struct wcn *w, const uint8_t *image, uint32_t bytes)
{
    w->faults = w->events = 0;
    if (bytes <= SEGMENT || bytes > 0x4000000u || wcn_memory_needed(bytes) > w->bytes) return WCN_NO_ROOM;
    for (uint32_t i = 0; i < bytes; i += 4) {                       /* whole words: the memory may be uncached */
        uint32_t v = 0;
        for (unsigned k = 0; k < 4 && i + k < bytes; ++k) v |= (uint32_t)image[i + k] << 8 * k;
        *(volatile uint32_t *)(void *)(w->memory + i) = v;
    }
    for (uint32_t i = table_at(bytes); i < wcn_memory_needed(bytes); i += 4) *(volatile uint32_t *)(void *)(w->memory + i) = 0;
    uint32_t segments = 0;
    for (uint32_t at = 0; at < bytes; at += SEGMENT, ++segments) {
        put64(w->memory + table_at(bytes) + 16 * segments, w->address + at);
        put64(w->memory + table_at(bytes) + 16 * segments + 8, bytes - at < SEGMENT ? bytes - at : SEGMENT);
    }
    w->publish(w->ctx);

    int r = power_up(w);
    if (r) return r;
    const MhiIo io = {boot_rd, boot_wr, w, w->window < 0x80000u ? w->window : 0x80000u};      /* the rest is behind the selector */
    if (mhi_boot_open(&w->boot, &io)) return w->faults ? WCN_FAULT : WCN_LAYOUT;
    rings(w, rings_at(bytes), 1);
    uint32_t phase = mhi_boot_begin(&w->boot, 0, w->address, SEGMENT, w->address + table_at(bytes), segments * 16, 0x5eed), last = phase, since = 0;
    w->say(w->ctx, "firmware offered: phase, segments, stage", phase, segments, w->boot.ee, 0);
    while (phase != MhiDone && phase != MhiFailed) {
        if (phase == MhiNeedContexts) {                             /* its boot loader reset the MHI block */
            rings(w, rings_at(bytes), 1);
            phase = mhi_boot_contexts_done(&w->boot);
        } else {
            w->wait_ms(w->ctx, 5);
            phase = mhi_boot_step(&w->boot);
        }
        if (phase >= MhiWaitSbl && phase < MhiDone) events(w, rings_at(bytes));
        if (phase != last) {
            w->say(w->ctx, "firmware: phase, stage, state, events", phase, w->boot.ee, w->boot.state, w->events);
            last = phase;
            since = 0;
        } else if (++since > 4000) phase = mhi_boot_timeout(&w->boot);     /* 20 s, as ath12k waits */
        if (w->faults > 8) return WCN_FAULT;
    }
    if (phase == MhiFailed) {
        w->say(w->ctx, "firmware failed: in phase, reason, last status, code", w->boot.failed_phase, w->boot.error, w->boot.last_status, w->boot.errcode);
        return WCN_BOOT;
    }
    /* The loop above ended with the last register read; what the firmware has to say comes after that. The rings' words are for the log, should nothing come. */
    for (unsigned n = 0; n < 600 && w->events < 3 && w->faults <= 8; ++n) {
        w->wait_ms(w->ctx, 5);
        events(w, rings_at(bytes));
    }
    const uint8_t *c = w->memory + rings_at(bytes) + CHANNELS * CTX, *e = w->memory + rings_at(bytes) + align((CHANNELS + 3) * CTX, PAGE);
    w->say(w->ctx, "events: taken, first ring's read and write pointers, interrupts seen", w->events, (uint32_t)get64(c + 28), (uint32_t)get64(c + 36),
           *(const volatile uint32_t *)(const void *)(w->memory + wcn_interrupt_page(bytes)));
    w->say(w->ctx, "events: first two, their second halves", (uint32_t)get64(e), (uint32_t)(get64(e + 8) >> 32), (uint32_t)get64(e + 16), (uint32_t)(get64(e + 24) >> 32));
    return WCN_OK;
}
