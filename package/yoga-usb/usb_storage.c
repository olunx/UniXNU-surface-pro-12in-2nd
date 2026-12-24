/* SPDX-License-Identifier: MIT */
/* See usb_storage.h. The controller's memory is mapped uncached: bytes are moved one by one through volatile pointers. */
#include "usb_storage.h"
#include "YogaBurst.h"

static uint32_t le32(const uint8_t *p)
{
    const volatile uint8_t *v = p;
    return (uint32_t)v[0] | (uint32_t)v[1] << 8 | (uint32_t)v[2] << 16 | (uint32_t)v[3] << 24;
}
static uint32_t be32(const uint8_t *p)
{
    const volatile uint8_t *v = p;
    return (uint32_t)v[0] << 24 | (uint32_t)v[1] << 16 | (uint32_t)v[2] << 8 | (uint32_t)v[3];
}
static void put_le32(uint8_t *p, uint32_t n) { for (unsigned i = 0; i < 4; ++i) ((volatile uint8_t *)p)[i] = (uint8_t)(n >> (8 * i)); }

int usb_storage_find(const uint8_t *config, uint32_t bytes, uint32_t speed, struct usb_storage_endpoints *out)
{
    const volatile uint8_t *c = config;
    int ours = 0;
    for (unsigned i = 0; i < 2; ++i) out->dci[i] = out->packet[i] = out->burst[i] = 0;
    if (bytes < 9) return 0;
    out->configuration = c[5];
    for (uint32_t at = 0; at + 2 <= bytes;) {
        const uint32_t size = c[at], kind = c[at + 1];
        if (size < 2 || size > bytes - at) break;
        if (kind == 4 && size >= 9) {
            if (out->dci[0] && out->dci[1]) break;
            out->dci[0] = out->dci[1] = 0;
            ours = !c[at + 3] && c[at + 5] == 8 && c[at + 6] == 6 && c[at + 7] == 0x50;
        } else if (kind == 5 && size >= 7 && ours && (c[at + 3] & 3) == 2) {
            const uint32_t endpoint = c[at + 2] & 15u, in = c[at + 2] >> 7, packet = (c[at + 4] | (uint32_t)c[at + 5] << 8) & 0x7ffu;
            if (endpoint && packet && packet <= 1024) {
                out->dci[in] = endpoint * 2 + in;
                out->packet[in] = packet;
                out->burst[in] = yogaBulkBurst(config + at + size, bytes - at - size, speed, packet);
            }
        }
        at += size;
    }
    return out->configuration && out->dci[0] && out->dci[1];
}

/* The bytes moved, which may be none; -2 the device stalled the endpoint, which works again now; -1 broken. */
static int bulk(struct usb_storage *s, uint32_t endpoint, uint8_t *data, uint32_t bytes)
{
    if (xhci_post(s->x, s->device, endpoint, data, bytes) != 1) return -1;
    const uint64_t start = xhci_now_us();
    for (;;) {
        const int moved = xhci_reap(s->x, s->device, endpoint, bytes);
        if (moved < 0) return s->x->stats.last_reaped == 6 && !xhci_clear_stall(s->x, s->device, endpoint) ? -2 : -1;
        if (moved || !s->device->pending[endpoint]) return moved;
        const uint64_t waited = xhci_now_us() - start;
        /* A stick can take seconds over a write while it tidies up; one that was pulled out never answers, and mice wait meanwhile. */
        if (waited > 8000000) return -1;
        if (waited < 80) __asm__ volatile("" ::: "memory");
        else xhci_delay_us(waited < 2500 ? 8 : 50);
    }
}

/* 0 done, with everything moved; 1 refused, or less moved than asked for; -1 broken. *moved: the bytes of the data stage. */
static int command(struct usb_storage *s, const uint8_t *cdb, uint32_t length, uint32_t bytes, int reading, uint32_t *moved)
{
    volatile uint8_t *c = s->command;
    int data = 0;
    for (unsigned i = 0; i < 31; ++i) c[i] = 0;
    put_le32(s->command, 0x43425355u);
    put_le32(s->command + 4, ++s->tag);
    put_le32(s->command + 8, bytes);
    c[12] = bytes && reading ? 0x80 : 0;
    c[14] = (uint8_t)length;
    for (unsigned i = 0; i < length; ++i) c[15 + i] = cdb[i];
    if (bulk(s, s->out, s->command, 31) != 31) return -1;
    /* A device ends a data stage it has nothing (more) for with a stall; its answer follows (bulk-only 1.0, 6.7). */
    if (bytes && (data = bulk(s, reading ? s->in : s->out, s->buffer, bytes)) == -1) return -1;
    if (data < 0) data = 0;
    if (moved) *moved = (uint32_t)data;
    int answer = bulk(s, s->in, s->status, 13);
    if (answer == -2 || !answer) answer = bulk(s, s->in, s->status, 13);
    if (answer != 13 || le32(s->status) != 0x53425355u || le32(s->status + 4) != s->tag) return -1;
    const uint8_t result = ((const volatile uint8_t *)s->status)[12];
    if (result > 1) return -1;
    return result || (uint32_t)data != bytes || le32(s->status + 8) ? 1 : 0;
}
static int refusal(struct usb_storage *s)
{
    const uint8_t sense[6] = {3, 0, 0, 0, 18, 0};
    ++s->refused;
    return command(s, sense, 6, 18, 1, 0) < 0 ? -1 : 1;
}
static void words(char *to, const uint8_t *from, unsigned n)
{
    unsigned end = 0;
    for (unsigned i = 0; i < n; ++i) {
        const uint8_t c = ((const volatile uint8_t *)from)[i];
        to[i] = c < 0x20 || c > 0x7e ? ' ' : (char)c;
        if (to[i] != ' ') end = i + 1;
    }
    to[end] = 0;
}

int usb_storage_open(struct usb_storage *s)
{
    const uint8_t inquiry[6] = {0x12, 0, 0, 0, 36, 0}, ready[6] = {0}, capacity[10] = {0x25}, mode[6] = {0x1a, 0, 0x3f, 0, 192, 0};
    uint32_t got = 0;
    int r = command(s, inquiry, 6, 36, 1, &got);
    if (r < 0 || got < 36) return -1;
    if ((((const volatile uint8_t *)s->buffer)[0] & 0x1f) != 0) return -2;                 /* not a plain disk (a CD, say) */
    s->removable = ((const volatile uint8_t *)s->buffer)[1] >> 7;
    words(s->vendor, s->buffer + 8, 8);
    words(s->product, s->buffer + 16, 16);
    words(s->revision, s->buffer + 32, 4);
    for (unsigned n = 0; (r = command(s, ready, 6, 0, 0, 0)) != 0; ++n) {
        if (r < 0 || refusal(s) < 0) return -3;
        if (n == 20) return -4;                                                            /* a reader without a card */
        xhci_delay_us(150000);
    }
    if (command(s, capacity, 10, 8, 1, 0)) return -5;
    s->blocks = (uint64_t)be32(s->buffer) + 1;
    s->block = be32(s->buffer + 4);
    if (s->blocks == 1ull << 32) {                                                         /* 2 TiB and more: the longer form */
        const uint8_t longer[16] = {0x9e, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 32, 0, 0};
        if (command(s, longer, 16, 32, 1, 0)) return -6;
        s->blocks = ((uint64_t)be32(s->buffer) << 32 | be32(s->buffer + 4)) + 1;
        s->block = be32(s->buffer + 8);
    }
    if ((s->block != 512 && s->block != 4096) || !s->blocks) return -7;
    got = 0;
    r = command(s, mode, 6, 192, 1, &got);                                                 /* write protected? many answer short or refuse */
    if (r < 0) return -8;
    if (got >= 4) s->protected_ = ((const volatile uint8_t *)s->buffer)[2] >> 7;
    else if (r && refusal(s) < 0) return -8;
    return 0;
}

int usb_storage_move(struct usb_storage *s, uint64_t block, uint32_t count, int reading)
{
    if (!count || count > USB_STORAGE_BYTES / s->block || block >= s->blocks || count > s->blocks - block) return 1;
    uint8_t cdb[16] = {0};
    uint32_t length = 10;
    if (block + count > 0xffffffffull) {
        length = 16;
        cdb[0] = reading ? 0x88 : 0x8a;
        for (unsigned i = 0; i < 8; ++i) cdb[2 + i] = (uint8_t)(block >> (56 - 8 * i));
        cdb[12] = (uint8_t)(count >> 8);
        cdb[13] = (uint8_t)count;
    } else {
        cdb[0] = reading ? 0x28 : 0x2a;
        for (unsigned i = 0; i < 4; ++i) cdb[2 + i] = (uint8_t)(block >> (24 - 8 * i));
        cdb[7] = (uint8_t)(count >> 8);
        cdb[8] = (uint8_t)count;
    }
    const int r = command(s, cdb, length, count * s->block, reading, 0);
    if (!r) s->moved[!reading] += (uint64_t)count * s->block;
    return r == 1 ? refusal(s) : r;
}

int usb_storage_sync(struct usb_storage *s)
{
    const uint8_t cdb[10] = {0x35};
    const int r = command(s, cdb, 10, 0, 0, 0);
    /* Sticks without a cache refuse this; there is nothing to write out then. */
    return r == 1 ? (refusal(s) < 0 ? -1 : 0) : r;
}
