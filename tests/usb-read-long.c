/* SPDX-License-Identifier: MIT
 * The system disk's reads into memory of the caller's own and in commands of up to 128 KiB (package/yoga-usb/usb_msc.c, xhci_post and
 * xhci_reap in xhci.c) against a model of a controller with one bulk-only disk: the command, the data and the status of each command, the
 * rings with their Link TRBs, and what the specification asks of a transfer of several TRBs. Built and run by tests/usb-read-long.sh. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "usb_msc.h"

#define DB 0x3000u
#define ARENA_BUS 0x800000000ull
#define FAR_BUS 0x912340000ull
#define DISK_SECTORS 65536u
static uint64_t now;
static uint8_t arena[1 << 18] __attribute__((aligned(65536)));
static uint8_t far_memory[3 << 16] __attribute__((aligned(65536)));
static uint8_t disk_memory[DISK_SECTORS * 512u];
static struct yoga_usb_msc m;
static uint32_t events, event_cycle = 1;

/* What the model does with the next data transfer in: all of it, or less than asked at TRB `short_at` (and whether, as a controller
 * of version 1.0 does, it then reports at the last TRB as well), or an error at TRB `error_at`. */
static int short_at = -1, short_twice, error_at = -1;
static uint32_t short_left;
static struct { uint32_t tds, chained, across_link, longest_pieces, arrived, arrived_bytes; } seen;
static struct model_ring { uint32_t index, cycle; } rings[XHCI_MAX_DCI];
static struct { uint32_t tag, bytes, lba, sectors; int in, data_pending, status_pending; uint32_t residue; } bot;

void xhci_delay_us(uint64_t us) { now += us; }
uint64_t xhci_now_us(void) { return ++now; }
uint64_t xhci_rd64(uintptr_t a) { (void)a; return 0; }
void xhci_wr64(uintptr_t a, uint64_t v) { (void)a; (void)v; }
uint32_t xhci_rd32(uintptr_t a) { (void)a; return 0; }

static uint8_t *host(uint64_t bus, uint32_t bytes)
{
    if (bus >= ARENA_BUS && bus + bytes <= ARENA_BUS + sizeof arena) return arena + (bus - ARENA_BUS);
    assert(bus >= FAR_BUS && bus + bytes <= FAR_BUS + sizeof far_memory);
    return far_memory + (bus - FAR_BUS);
}
static void post(uint64_t trb, uint32_t code, uint32_t left, uint32_t dci)
{
    uint32_t *e = (uint32_t *)(m.controller.event + 16 * events);
    e[0] = (uint32_t)trb; e[1] = (uint32_t)(trb >> 32); e[2] = code << 24 | left; e[3] = 32u << 10 | dci << 16 | 7u << 24 | event_cycle;
    if (++events == XHCI_EVENT_TRBS) { events = 0; event_cycle ^= 1; }
}
static uint8_t pattern(uint32_t sector, uint32_t at) { return (uint8_t)(sector * 7u + at * 3u + (sector >> 8)); }

/* One transfer descriptor off the ring of `dci`: its TRBs, checked against the specification. */
struct piece { uint64_t trb, data; uint32_t bytes; };
static uint32_t take(uint32_t dci, struct piece *pieces, uint32_t *total)
{
    const struct xhci_ring *ring = &m.device.ep[dci];
    struct model_ring *r = &rings[dci];
    uint32_t count = 0, more = 1, crossed = 0;
    *total = 0;
    while (more) {
        const uint32_t *t = (const uint32_t *)(ring->base + 16 * r->index);
        assert((t[3] & 1u) == r->cycle);                                    /* every TRB of it is there when the doorbell rings */
        if ((t[3] >> 10 & 63) == 6) {                                       /* the Link TRB */
            assert(r->index == ring->count - 1 && (t[3] & 2u));
            assert(((uint64_t)t[1] << 32 | t[0]) == ARENA_BUS + (uint64_t)(ring->base - arena));
            assert((t[3] >> 4 & 1u) == (count ? 1u : 0u));                  /* chained exactly when a transfer runs across it */
            if (count) crossed = 1;
            r->index = 0; r->cycle ^= 1;
            continue;
        }
        assert((t[3] >> 10 & 63) == 1 && count < 8);
        const uint64_t data = (uint64_t)t[1] << 32 | t[0];
        const uint32_t bytes = t[2] & 0x1ffff;
        assert(bytes && bytes <= 0x10000 && (data & 0xffff) + bytes <= 0x10000);   /* 64 KiB at most, within one 64 KiB line */
        assert(t[3] & 4u);                                                  /* an event if the device sends less */
        more = t[3] >> 4 & 1u;
        assert((t[3] >> 5 & 1u) == !more);                                  /* an event at the end of the last one only */
        pieces[count++] = (struct piece){ARENA_BUS + (uint64_t)((const uint8_t *)t - arena), data, bytes};
        *total += bytes;
        r->index++;
    }
    /* The packets still to come after each TRB (TD Size), 31 standing for more; and the data in one run. */
    const uint32_t packet = m.device.packet[dci] ? m.device.packet[dci] : 512;
    for (uint32_t n = 0, done = 0; n < count; ++n) {
        done += pieces[n].bytes;
        uint32_t after = n + 1 < count ? (*total + packet - 1) / packet - done / packet : 0;
        if (after > 31) after = 31;
        const uint32_t *t = (const uint32_t *)host(pieces[n].trb, 16);
        assert((t[2] >> 17 & 31u) == after);
        if (n) assert(pieces[n].data == pieces[n - 1].data + pieces[n - 1].bytes);
    }
    ++seen.tds;
    if (count > 1) ++seen.chained;
    if (crossed) ++seen.across_link;
    if (count > seen.longest_pieces) seen.longest_pieces = count;
    return count;
}

void xhci_wr32(uintptr_t a, uint32_t dci)
{
    if (a != DB + 4 * 7) return;
    struct piece p[8];
    uint32_t total;
    const uint32_t count = take(dci, p, &total);
    if (dci == 2 && !bot.data_pending) {                                    /* the command */
        const uint8_t *c = host(p[0].data, 31);
        assert(count == 1 && total == 31 && !memcmp(c, "USBC", 4) && !bot.status_pending);
        memcpy(&bot.tag, c + 4, 4); memcpy(&bot.bytes, c + 8, 4);
        bot.in = c[12] >> 7;
        bot.lba = (uint32_t)c[17] << 24 | c[18] << 16 | c[19] << 8 | c[20];
        bot.sectors = c[22] << 8 | c[23];
        assert((c[15] == 0x28 || c[15] == 0x2a) && bot.bytes == bot.sectors * 512u && bot.lba + bot.sectors <= DISK_SECTORS);
        assert((c[15] == 0x28) == bot.in);
        bot.data_pending = 1; bot.residue = 0;
        post(p[0].trb, 1, 0, dci);
    } else if (dci == 2) {                                                  /* a write's data: one TRB out of the arena, as ever */
        assert(count == 1 && total == bot.bytes && !bot.in && p[0].data >= ARENA_BUS && p[0].data < FAR_BUS);
        memcpy(disk_memory + bot.lba * 512u, host(p[0].data, total), total);
        bot.data_pending = 0; bot.status_pending = 1;
        post(p[0].trb, 1, 0, dci);
    } else if (bot.data_pending) {                                          /* a read's data */
        assert(dci == 3 && bot.in && total == bot.bytes);
        bot.data_pending = 0; bot.status_pending = 1;
        uint32_t done = 0;
        for (uint32_t n = 0; n < count; ++n) {
            if ((int)n == error_at) { post(p[n].trb, 4, p[n].bytes, dci); error_at = -1; bot.status_pending = 0; return; }
            uint32_t part = p[n].bytes;
            if ((int)n == short_at) part -= short_left;
            uint8_t *to = host(p[n].data, p[n].bytes);
            for (uint32_t i = 0; i < part; ++i) to[i] = pattern(bot.lba + (done + i) / 512, (done + i) % 512);
            done += part;
            if ((int)n == short_at) {
                post(p[n].trb, 13, short_left, dci);
                if (short_twice && n + 1 < count) post(p[count - 1].trb, 13, p[count - 1].bytes, dci);
                short_at = -1;
                bot.residue = bot.bytes - done;
                return;
            }
        }
        post(p[count - 1].trb, 1, 0, dci);
    } else {                                                                /* the status */
        assert(dci == 3 && bot.status_pending && count == 1 && total == 13);
        uint8_t *s = host(p[0].data, 13);
        memcpy(s, "USBS", 4); memcpy(s + 4, &bot.tag, 4); memcpy(s + 8, &bot.residue, 4); s[12] = 0;
        bot.status_pending = 0;
        post(p[0].trb, 1, 0, dci);
    }
}

static void ring(uint32_t dci, uint8_t *base)
{
    m.device.ep[dci] = (struct xhci_ring){base, XHCI_EP_TRBS, 0, 1};
    uint32_t *link = (uint32_t *)(base + 16 * (XHCI_EP_TRBS - 1));
    const uint64_t at = ARENA_BUS + (uint64_t)(base - arena);
    link[0] = (uint32_t)at; link[1] = (uint32_t)(at >> 32); link[3] = 6u << 10 | 2u | 1u;
    rings[dci] = (struct model_ring){0, 1};
    m.device.packet[dci] = 1024;
}
static void arrived(const uint8_t *data, uint32_t bytes)
{
    assert(data == far_memory && bytes == bot.bytes);                       /* all that was asked for, */
    assert(!bot.data_pending);                                              /* after the data's transfer ended, however it ended */
    ++seen.arrived; seen.arrived_bytes += bytes;
}
static void same(const uint8_t *got, uint32_t lba, uint32_t sectors)
{
    for (uint32_t i = 0; i < sectors * 512u; ++i) assert(got[i] == pattern(lba + i / 512, i % 512));
}
/* A transfer on endpoint 5, which the model's disk does not serve: queued with the doorbell pointed elsewhere, then looked at. */
static uint32_t queued(uint8_t *data, uint32_t bytes, struct piece *p, uint32_t *total)
{
    struct xhci *x = &m.controller;
    x->db = 0x9000;
    assert(xhci_post(x, &m.device, 5, data, bytes) == 1);
    x->db = DB;
    return take(5, p, total);
}

int main(void)
{
    struct xhci *x = &m.controller;
    x->db = DB; x->dma = arena; x->dma_bus_base = ARENA_BUS; x->dma_size = sizeof arena;
    x->event = arena; x->event_cycle = 1;
    m.device.slot = 7;
    ring(2, arena + 4096); ring(3, arena + 8192);
    m.out_endpoint = 2; m.in_endpoint = 3;
    m.command = arena + 12288; m.status = arena + 12288 + 64; m.buffer = arena + 65536;
    m.in = m.buffer; m.in_bytes = YOGA_USB_READ_BYTES; m.sectors = DISK_SECTORS;

    /* As before: 64 KiB at most, one TRB, through the arena, and nobody is told that anything arrived. */
    m.arrived = arrived;
    for (uint32_t n = 0; n < 150; ++n) {
        const uint32_t sectors = 8 * (1 + n % 16), lba = n * 331 % (DISK_SECTORS - sectors);
        assert(!yoga_usb_msc_read(&m, lba, sectors));
        same(m.buffer, lba, sectors);
    }
    assert(seen.chained == 0 && seen.longest_pieces == 1 && seen.arrived == 0 && seen.tds == 450);
    assert(yoga_usb_msc_read(&m, 0, 136) == -1 && yoga_usb_msc_write(&m, 0, 136) == -1 && seen.tds == 450);   /* too long: not sent */

    /* Into memory of the caller's own, up to 128 KiB a command: two chained TRBs beyond 64 KiB, and the caller told of each. */
    x->far = far_memory; x->far_bus = FAR_BUS; x->far_size = YOGA_USB_LONG_BYTES;
    m.in = far_memory; m.in_bytes = YOGA_USB_LONG_BYTES;
    uint32_t reads = 0, bytes = 0;
    for (uint32_t n = 0; n < 400; ++n) {
        const uint32_t sectors = 8 * (1 + n * 5 % 32), lba = n * 977 % (DISK_SECTORS - sectors);
        memset(far_memory, 0xee, sizeof far_memory);
        assert(!yoga_usb_msc_read(&m, lba, sectors));
        same(far_memory, lba, sectors);
        assert(far_memory[sectors * 512u] == 0xee);
        ++reads; bytes += sectors * 512u;
    }
    assert(seen.arrived == reads && seen.arrived_bytes == bytes && seen.tds == 450 + 3 * reads);
    assert(seen.chained > 100 && seen.longest_pieces == 2 && seen.across_link > 2);
    assert(yoga_usb_msc_read(&m, 0, 264) == -1 && seen.tds == 450 + 3 * reads);

    /* A write is as it was: its data through the arena in one TRB, 64 KiB at most. */
    for (uint32_t i = 0; i < 65536; ++i) m.buffer[i] = (uint8_t)(i * 13 + 5);
    assert(!yoga_usb_msc_write(&m, 4096, 128) && !memcmp(disk_memory + 4096 * 512, m.buffer, 65536));
    assert(yoga_usb_msc_write(&m, 4096, 136) == -1 && seen.arrived == reads);

    /* The device sends less than asked, in the first TRB of two: the command fails, at once, whichever way the controller reports
     * it, and the reads after it are right (the report at the last TRB that a newer controller adds is not taken for theirs). */
    for (short_twice = 0; short_twice < 2; ++short_twice) {
        for (uint32_t n = 0; n < 70; ++n) {
            short_at = 0; short_left = 512 * (1 + n % 100);
            const uint64_t began = now;
            assert(yoga_usb_msc_read(&m, 1000 + n, 256) == -1 && now - began < 100000);
            assert(!yoga_usb_msc_read(&m, 5000 + n * 3, 256));
            same(far_memory, 5000 + n * 3, 256);
        }
    }
    /* Less than asked in the last TRB of two, and in a read of one TRB. */
    short_at = 1; short_left = 1024;
    assert(yoga_usb_msc_read(&m, 20, 256) == -1 && !yoga_usb_msc_read(&m, 40, 256));
    short_at = 0; short_left = 512;
    assert(yoga_usb_msc_read(&m, 20, 64) == -1 && !yoga_usb_msc_read(&m, 40, 64));
    same(far_memory, 40, 64);

    /* What xhci_post makes of data that does not begin on a 64 KiB line: pieces that end on each line. */
    struct piece p[8];
    uint32_t total;
    assert(xhci_post(x, &m.device, 5, far_memory, 16) == -1);                   /* no such endpoint yet */
    ring(5, arena + 16384);
    x->far_size = sizeof far_memory;
    assert(queued(far_memory + 0x8000, 0x18000, p, &total) == 2 && total == 0x18000 && p[0].bytes == 0x8000 && p[1].bytes == 0x10000);
    assert(p[0].data == FAR_BUS + 0x8000 && m.device.pending[5] == p[1].trb);
    assert(xhci_post(x, &m.device, 5, far_memory, 16) == 0);                    /* one at a time */
    post(p[1].trb, 1, 0, 5);
    assert(xhci_reap(x, &m.device, 5, 0x18000) == 0x18000 && !m.device.pending[5]);
    /* Less in the first of them: what came is counted from its report, with or without one at the last. */
    assert(queued(far_memory + 0x8000, 0x18000, p, &total) == 2);
    assert(xhci_reap(x, &m.device, 5, 0x18000) == 0);                           /* nothing yet */
    post(p[0].trb, 13, 0x7000, 5);
    assert(xhci_reap(x, &m.device, 5, 0x18000) == 0x1000 && !m.device.pending[5]);
    assert(queued(far_memory + 0x8000, 0x18000, p, &total) == 2);
    post(p[0].trb, 13, 0x7e00, 5); post(p[1].trb, 13, 0x10000, 5);
    assert(xhci_reap(x, &m.device, 5, 0x18000) == 0x200 && !m.device.pending[5]);
    /* A failure in the first of them is the transfer's, without a report at the last. */
    assert(queued(far_memory + 0x8000, 0x18000, p, &total) == 2);
    post(p[0].trb, 4, 0x8000, 5);
    assert(xhci_reap(x, &m.device, 5, 0x18000) == -1 && !m.device.pending[5]);
    /* Three pieces, and 64 KiB from a line's beginning, which is the one TRB it always was. */
    assert(queued(far_memory + 0xf000, 0x20000, p, &total) == 3 && p[0].bytes == 0x1000 && p[1].bytes == 0x10000 && p[2].bytes == 0xf000);
    post(p[2].trb, 1, 0, 5);
    assert(xhci_reap(x, &m.device, 5, 0x20000) == 0x20000);
    assert(queued(far_memory + 0x10000, 0x10000, p, &total) == 1 && m.device.pieces[5] == 1);
    post(p[0].trb, 13, 0x200, 5);
    assert(xhci_reap(x, &m.device, 5, 0x10000) == 0xfe00);

    /* An error in the first TRB of a read: known at once, not after the twenty seconds a disk may take. */
    error_at = 0;
    const uint64_t began = now;
    assert(yoga_usb_msc_read(&m, 20, 256) == -1 && now - began < 100000);
    printf("The system disk's long reads: %u transfers, %u of them chained, %u across a Link TRB: passed\n", seen.tds, seen.chained, seen.across_link);
    return 0;
}
