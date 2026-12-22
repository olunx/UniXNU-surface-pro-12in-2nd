/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-hci.c package/yoga-usb/surface_hci.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_hci.h"

static uint8_t out[8192], loaded[40000];
static uint32_t outN, loadedN, scanning, mute, lie, chunk = 7, resets, boot, forget;
static uint8_t address[6];
static void put(const uint8_t *p, uint32_t n) { assert(outN + n < sizeof out); memcpy(out + outN, p, n); outN += n; }
static void complete(uint16_t op, const uint8_t *p, uint8_t n)
{
    uint8_t e[64] = {4, 0x0e, (uint8_t)(3 + n), 1, (uint8_t)op, (uint8_t)(op >> 8)};
    memcpy(e + 6, p, n);
    if (rand() % 3 == 0) put((const uint8_t *)"\xfd", 1);
    put(e, 6u + n);
}
static int send_(void *x, const uint8_t *b, uint32_t n)
{
    (void)x;
    const uint16_t op = (uint16_t)(b[1] | b[2] << 8);
    assert(b[0] == 1 && n == 4u + b[3]);
    if (mute) return 0;
    if (op == 0xfc00 && b[4] == 0x19) { const uint8_t a[15] = {0, 0x19, 12, 0x13, 0, 0, 0, 0x34, 0x12, 0, 2, 0, 2, 0x17, 0x40}; complete(op, a, 15); }
    else if (op == 0xfc00 && b[4] == 0x23) { const uint8_t a[5] = {0, 0x23, 2, 1, 0x0f}; complete(op, a, 5); }
    else if (op == 0xfc00 && b[4] == 0x1e) {
        assert(b[5] == n - 6 && loadedN + b[5] <= sizeof loaded);
        memcpy(loaded + loadedN, b + 6, b[5]);
        loadedN += b[5];
        const uint8_t a[2] = {(uint8_t)lie, 0x1e};
        if (boot || b[5] < 243) complete(op, a, 2);
    } else if (op == 0x0c03) { ++resets; complete(op, (const uint8_t *)"\0", 1); }
    else if (op == 0x1001) { const uint8_t a[9] = {0, 0x0d, 1, 2, 0x0d, 0x1d, 0, 3, 4}; complete(op, a, 9); }
    else if (op == 0xfc14) { assert(b[3] == 6); memcpy(address, b + 4, 6); put((const uint8_t *)"\x04\xff\x02\x00\x14", 5); }
    else if (op == 0x1009) { uint8_t a[7] = {0}; for (int i = 0; i < 6; ++i) a[1 + i] = address[5 - i]; a[1] ^= (uint8_t)forget; complete(op, a, 7); }
    else { if (op == 0x200c) scanning = b[4]; complete(op, (const uint8_t *)"\0", 1); }
    return 0;
}
static uint32_t receive(void *x, uint8_t *b, uint32_t room)
{
    (void)x;
    if (scanning && rand() % 4 == 0) { static const uint8_t r[17] = {4, 0x3e, 14, 2, 1, 0, 1, 9, 9, 9, 9, 9, 9, 2, 1, 6, 0xc0}; put(r, 17); }
    uint32_t n = outN < chunk ? outN : chunk;
    if (n > room) n = room;
    memcpy(b, out, n);
    memmove(out, out + n, outN -= n);
    return n;
}
static void nap(void *x, uint32_t ms) { (void)x; (void)ms; }
static uint32_t file(uint8_t *f, uint8_t type, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i) f[i] = (uint8_t)rand();
    if (type == 1) { f[0] = 1; f[14] = 3; return n; }
    uint32_t at = 0;
    if (type == 4) { f[0] = 4; f[1] = (uint8_t)n; f[2] = (uint8_t)(n >> 8); f[3] = 0; at = 4; }
    const uint8_t tags[] = {2, 0, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 17, 0, 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x95, 0x11, 0x22, 0, 0x2e, 0, 27, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1};
    f[at] = 2; f[at + 1] = sizeof tags; f[at + 2] = f[at + 3] = 0;
    memcpy(f + at + 4, tags, sizeof tags);
    return at + 4 + sizeof tags;
}
static uint32_t told, toldBytes;
static struct hci_ledger ledger;
static void packet(void *x, const uint8_t *begin, uint32_t have, uint32_t length)
{
    (void)x;
    assert(have == (length < 8 ? length : 8) && begin[0] >= 1 && begin[0] <= 5);
    ++told; toldBytes += length;
    (void)hci_ledger_note(&ledger, begin, have);
}
/* Packets of every kind with marks between them, cut anywhere: all of the packets comes out, none of the marks. */
static void stream(void)
{
    for (unsigned round = 0; round < 3000; ++round) {
        static uint8_t line[20000], want[20000], got[20000];
        uint32_t n = 0, w = 0, g = 0, sent = 0;
        struct hci_stream s = {.packet = packet};
        told = toldBytes = 0;
        for (unsigned k = 0; k < 20; ++k) {
            while (rand() % 3 == 0) line[n++] = (uint8_t)(0xfc + rand() % 3);
            const uint8_t type = (uint8_t)(1 + rand() % 5);
            const uint32_t body = type == 2 || type == 5 ? (uint32_t)rand() % 600 : (uint32_t)rand() % 256;
            uint8_t head[5] = {type, (uint8_t)rand(), (uint8_t)rand(), (uint8_t)body, (uint8_t)(body >> 8)};
            uint32_t h = 4;
            if (type == 2 || type == 5) { h = 5; if (type == 5) head[4] |= 0xc0; }
            if (type == 4) { head[2] = (uint8_t)body; h = 3; }
            memcpy(line + n, head, h); memcpy(want + w, head, h); n += h; w += h;
            for (uint32_t i = 0; i < body; ++i) line[n++] = want[w++] = (uint8_t)rand();
            ++sent;
        }
        for (uint32_t at = 0; at < n;) {
            uint32_t piece = 1 + (uint32_t)rand() % 256;
            if (piece > n - at) piece = n - at;
            uint8_t part[256];
            memcpy(part, line + at, piece);
            const uint32_t kept = hci_stream_pass(&s, part, piece);
            memcpy(got + g, part, kept);
            g += kept; at += piece;
        }
        assert(g == w && !memcmp(got, want, w) && told == sent && toldBytes == w && s.packets == sent && s.dropped == n - w && !s.at);
    }
    {   /* The chip's sleep marks are counted where they stand between packets, and are bytes like any other inside one. */
        struct hci_stream m; memset(&m, 0, sizeof m);
        uint8_t marks[] = {0xfe, 0xfd, 0xfd, 4, 0x0e, 4, 0xfd, 0xfe, 0xfc, 0, 0xfd, 0xfc, 0xfe, 0};
        assert(hci_stream_pass(&m, marks, sizeof marks) == 7 && m.packets == 1 && m.wake_asks == 3 && m.sleeps == 2 && m.dropped == 7 && !m.at);
    }
    memset(&ledger, 0, sizeof ledger);
    const uint8_t ask[] = {1, 0x79, 0xfc, 0}, no[] = {4, 0x0e, 4, 1, 0x79, 0xfc, 1}, wait[] = {4, 0x0f, 4, 0, 1, 1, 4}, more[] = {4, 0x0e, 3, 1, 0, 0, 0}, other[] = {4, 0x3e, 4, 1, 0, 0, 0};
    assert(hci_ledger_note(&ledger, ask, 4) == 0 && hci_ledger_note(&ledger, no, 7) == 0 && hci_ledger_note(&ledger, ask, 4) == 0);
    assert(ledger.entry[0].opcode == 0xfc79 && ledger.entry[0].sent == 2 && ledger.entry[0].answered == 1 && ledger.entry[0].status == 1 && ledger.last_sent == 0xfc79);
    assert(hci_ledger_note(&ledger, wait, 7) == 1 && ledger.entry[1].opcode == 0x0401 && !ledger.entry[1].status);
    assert(hci_ledger_note(&ledger, more, 7) == -1 && hci_ledger_note(&ledger, other, 7) == -1 && ledger.count == 2);
    for (unsigned i = 1; i < 200; ++i) { const uint8_t c[] = {1, (uint8_t)i, 0x20, 0}; (void)hci_ledger_note(&ledger, c, 4); }
    assert(ledger.count == 96 && ledger.lost == 199 - 94);
}
int main(void)
{
    stream();
    struct hci h = {.send = send_, .receive = receive, .wait_ms = nap};
    struct hci_version v = {0};
    uint8_t f[40000], version[8];
    for (unsigned round = 0; round < 60; ++round) {
        chunk = 1 + (unsigned)rand() % 70;
        assert(!hci_version_get(&h, &v) && v.product == 0x13 && v.patch == 0x1234 && v.rom == 0x200 && v.soc == 0x40170200);
        assert(!hci_board_get(&h, &v) && v.board == 0x10f);
        uint32_t n = file(f, 1, 30001);
        loadedN = boot = 0;
        assert(!hci_load(&h, f, n) && loadedN == n && !memcmp(f, loaded, n));
        for (uint8_t type = 2; type <= 4; type += 2) {
            n = file(f, type, 200);
            loadedN = 0; boot = 1;
            assert(!hci_load(&h, f, n) && loadedN == n);
            const uint8_t *t = loaded + (type == 4 ? 8 : 4) + 18;
            assert(t[0] == 17 && t[12] == 0x15 && t[13] == 0 && t[14] == 0x22 && t[18] == 27 && t[30] == 0 && t[31] == 1);
        }
        assert(!hci_ready(&h, version) && version[0] == 0x0d && resets == round + 1);
        const uint8_t mine[6] = {2, 1, 2, 3, 4, (uint8_t)round};
        forget = 0; assert(!hci_address_set(&h, mine) && !memcmp(address, mine, 6));
        forget = 1; assert(hci_address_set(&h, mine) == HCI_REFUSED);
        assert(!hci_listen(&h, 1000) && h.reports > 10 && !scanning);
    }
    lie = 5; loadedN = 0;
    uint32_t n = file(f, 2, 200);
    assert(hci_load(&h, f, n) == HCI_REFUSED);
    f[1] = 255;
    assert(hci_load(&h, f, n) == HCI_FILE);
    mute = 1;
    assert(hci_version_get(&h, &v) == HCI_SILENT);
    for (unsigned i = 0; i < 20000; ++i) {                  /* anything on the line */
        uint8_t junk[40];
        for (unsigned k = 0; k < sizeof junk; ++k) junk[k] = rand() % 3 ? (uint8_t)rand() : 4;
        put(junk, sizeof junk); chunk = 64;
        (void)hci_command(&h, 0x0c03, 0, 0, 10, version, 8, &n);
        outN = 0;
    }
    printf("PASS: Bluetooth version, patch, settings, reset, address, listening; packets cut anywhere, commands counted; refused, silent, noise\n");
    return 0;
}
