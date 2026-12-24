/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Surface controller link (surface_geni.c, surface_sam.c) against a model of the serial engine and of a controller with a keyboard
 * cover: cc -Ipackage/yoga-usb tests/surface-sam.c package/yoga-usb/surface_geni.c package/yoga-usb/surface_sam.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_geni.h"
#include "surface_sam.h"

static uint32_t reg[0x400];
static uint8_t wire[65536], sent[512];                      /* controller -> host; the message being sent */
static uint32_t in, out, sentLength, m, sActive;
static uint64_t clockUs;
static unsigned loseAck, corrupt, twice, coverOn = 1, deaf, enabled[8], outputs, noAnswer;
static uint8_t outputBytes[16];
static const uint8_t keyboard[] = {5, 1, 9, 6, 0xa1, 1, 0x85, 1, 5, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2, 0xc0};
static uint8_t touchpad[700];
static uint8_t seq = 0x40;

static void put(const uint8_t *b, uint32_t n) { for (uint32_t k = 0; k < n; ++k) wire[in++ % sizeof(wire)] = b[k]; }
static void emit(uint8_t type, uint8_t number, const uint8_t *payload, uint32_t n)
{
    uint8_t b[600] = {0xaa, 0x55, type, (uint8_t)n, (uint8_t)(n >> 8), number};
    uint16_t c = sam_crc(b + 2, 4);
    b[6] = (uint8_t)c; b[7] = (uint8_t)(c >> 8);
    if (n) memcpy(b + 8, payload, n);
    c = sam_crc(b + 8, n);
    b[8 + n] = (uint8_t)c; b[9 + n] = (uint8_t)(c >> 8);
    if (corrupt && type == 0x80) { --corrupt; b[8 + n] ^= 0x55; put(b, n + 10); b[8 + n] ^= 0x55; }     /* once broken, then again whole */
    put(b, n + 10);
}
static void reply(const uint8_t *to, const uint8_t *data, uint32_t n)
{
    uint8_t b[400] = {0x80, to[1], 0, to[2], to[4], to[5], to[6], to[7]};
    memcpy(b + 8, data, n);
    ++seq;
    emit(0x80, seq, b, n + 8);
    if (twice) { --twice; emit(0x80, seq, b, n + 8); }
}
static void event(uint8_t tc, uint8_t source, uint8_t instance, uint8_t cid, const uint8_t *data, uint32_t n)
{
    uint8_t b[400] = {0x80, tc, 0, source, instance, tc, 0, cid};
    memcpy(b + 8, data, n);
    emit(0x80, ++seq, b, n + 8);
}
/* What the controller does with one whole message of the host's. */
static int shown = -1;                                     /* what the controller was last told of the display: 1 on, 0 off */
static void controller(void)
{
    assert(sentLength >= 10 && sent[0] == 0xaa && sent[1] == 0x55);
    const uint32_t n = sent[3] | sent[4] << 8;
    assert(sentLength == n + 10 && sam_crc(sent + 2, 4) == (sent[6] | sent[7] << 8) && sam_crc(sent + 8, n) == (sent[8 + n] | sent[9 + n] << 8));
    if (sent[2] == 0x40 || sent[2] == 4) return;
    assert(sent[2] == 0x80);
    if (deaf) return;
    if (loseAck) { --loseAck; return; }
    const uint8_t noise[3] = {0x00, 0xaa, 0x17};
    put(noise, 3);
    emit(0x40, sent[5], NULL, 0);
    const uint8_t *c = sent + 8, *data = c + 8;
    assert(c[0] == 0x80 && c[3] == 0 && (c[5] | c[6] << 8) > 38);
    if (noAnswer) { --noAnswer; return; }
    const uint8_t zero = 0, one = 1;
    if (c[1] == 1 && c[7] == 0x13) { const uint8_t v[4] = {0x86, 0x10, 0x23, 0x01}; reply(c, v, 4); }
    else if (c[1] == 1 && (c[7] == 0x34 || c[7] == 0x16 || c[7] == 0x15)) { if (c[7] != 0x34) shown = c[7] == 0x16; reply(c, &zero, 1); }
    else if (c[1] == 1 && c[7] == 0x0b) { assert(data[0] == 0x0e && data[1] == 1 && data[2] == 0x0e && !data[3] && !data[4]); reply(c, &zero, 1); }
    else if (c[1] == 0x0e && c[7] == 0x2c) reply(c, coverOn ? &one : &zero, 1);
    else if (c[1] == 0x21 && c[7] == 1) { assert(c[2] == 2 && data[0] == 0x15 && !data[1] && data[2] == 0x15 && !data[3]); enabled[data[4]] = 1; reply(c, &zero, 1); }
    else if (c[1] == 0x15 && c[7] == 4) {
        uint8_t hid[9] = {9, 0x21, 0x11, 1, 0, 1, 0x22}, attributes[32] = {32, 0, 0, 0, 0x5e, 4, c[4] == 1 ? 0xb1 : 0xb2, 9};
        const uint32_t length = c[4] == 1 ? sizeof(keyboard) : sizeof(touchpad);
        hid[7] = (uint8_t)length; hid[8] = (uint8_t)(length >> 8);
        const uint8_t *from = data[0] == 0 ? hid : data[0] == 2 ? attributes : c[4] == 1 ? keyboard : touchpad;
        const uint32_t whole = data[0] == 0 ? 9 : data[0] == 2 ? 32 : length, at = data[1] | data[2] << 8;
        uint32_t part = whole - at;
        assert(c[2] == 2 && data[5] == 0x76 && at < whole);
        if (part > 0x76) part = 0x76;
        uint8_t slice[128] = {data[0], data[1], data[2], 0, 0, (uint8_t)part, 0, 0, 0, at + part == whole};
        memcpy(slice + 10, from + at, part);
        reply(c, slice, 10 + part);
    } else if (c[1] == 0x15 && c[7] == 1) { ++outputs; memcpy(outputBytes, data, n - 8); }
    else if (c[1] == 2) {
        uint8_t b[119] = {0};
        if (c[7] == 1) { b[0] = 0x1f; reply(c, b, 4); }
        else if (c[7] == 0x0d) { b[0] = 1; reply(c, b, 4); }
        else if (c[7] == 2) { b[29] = 7; b[5] = 0x10; b[6] = 0x27; b[9] = 0x28; b[10] = 0x23; reply(c, b, 119); }
        else { b[0] = 1; b[8] = 0x88; b[9] = 0x13; b[12] = 0x20; b[13] = 0x1e; reply(c, b, 16); }
    } else assert(!"a command the controller does not know");
}
/* Where bit `k` of byte `n`, counted as the line sends them, is in a FIFO word: what the packing registers say (start 9:5, downwards 4, length 3:1). */
static unsigned place(uint32_t base, unsigned n, unsigned k)
{
    const uint32_t f = reg[(base + 4 * (n / 2)) / 4] >> 10 * (n & 1);
    assert((f >> 1 & 7) == 7 && (f & 1) == (n == 3));
    return (f >> 5 & 31) + (f >> 4 & 1 ? -k : k);
}
static uint32_t rdReg(void *c, uint32_t at)
{
    (void)c;
    if (at == 0x40) return m | sActive << 12;
    if (at == 0x800) return 0;
    if (at == 0x804) {
        const uint32_t have = in - out;
        if (!sActive || !have) return 0;
        const uint32_t words = have > 64 ? 16 : (have + 3) / 4;
        return words | (have <= 64 ? 1u << 31 | (have & 3) << 28 : 0);
    }
    if (at == 0x780) {
        uint32_t w = 0;
        assert(in != out);
        for (unsigned n = 0; n < 4 && out != in; ++n, ++out)
            for (unsigned k = 0; k < 8; ++k) w |= (uint32_t)(wire[out % sizeof(wire)] >> k & 1) << place(0x284, n, k);
        return w;
    }
    return reg[at / 4];
}
static void wrReg(void *c, uint32_t at, uint32_t v)
{
    (void)c;
    if (at == 0x618) { reg[0x610 / 4] &= ~v; return; }
    if (at == 0x648) { reg[0x640 / 4] &= ~v; return; }
    if (at == 0x604) { m = 0; reg[0x610 / 4] |= v & 4 ? 1u << 4 : 1u << 5; return; }
    if (at == 0x634) { sActive = 0; reg[0x640 / 4] |= v & 4 ? 1u << 4 : 1u << 5; return; }
    if (at == 0x630) { assert(v == 1u << 27 && !sActive); sActive = 1; return; }
    if (at == 0x600) { assert(v == 1u << 27 && !m); m = 1; sentLength = 0; return; }
    if (at == 0x700) {
        assert(m);
        const uint32_t want = reg[0x270 / 4];
        for (unsigned n = 0; n < 4 && sentLength < want; ++n, ++sentLength) {
            sent[sentLength] = 0;
            for (unsigned k = 0; k < 8; ++k) sent[sentLength] |= (uint8_t)((v >> place(0x260, n, k) & 1) << k);
        }
        if (sentLength == want) { m = 0; reg[0x610 / 4] |= 1; controller(); }
        return;
    }
    reg[at / 4] = v;
}
static void wait(void *c, uint32_t us) { (void)c; clockUs += us; }
static uint64_t nowUs(void *c) { (void)c; return clockUs += 1; }

static struct geni_uart uart;
static struct { uint32_t instance, vendor, product, length, reports, gone; uint8_t last[64], descriptor[2048]; } hid[8];
static int hostSend(void *c, const uint8_t *b, uint32_t n) { (void)c; return geni_uart_send(&uart, b, n); }
static uint32_t hostReceive(void *c, uint8_t *b, uint32_t n) { (void)c; return geni_uart_receive(&uart, b, n); }
static void *attach(void *c, uint32_t i, uint32_t v, uint32_t p, const uint8_t *d, uint32_t n)
{
    (void)c;
    hid[i].instance = i; hid[i].vendor = v; hid[i].product = p; hid[i].length = n;
    memcpy(hid[i].descriptor, d, n);
    return &hid[i];
}
static void input(void *c, void *client, const uint8_t *b, uint32_t n) { (void)c; __typeof__(&hid[0]) h = client; ++h->reports; h->length = n; memcpy(h->last, b, n); }
static void detach(void *c, void *client) { (void)c; __typeof__(&hid[0]) h = client; ++h->gone; }
static void logLine(void *c, const char *w, uint32_t a, uint32_t b, uint32_t d, uint32_t e) { (void)c; if (getenv("SAM_LOG")) printf("  %s: %x %x %x %x\n", w, a, b, d, e); }

int main(void)
{
    static struct sam s;
    const struct geni_uart_io gio = {NULL, rdReg, wrReg, wait};
    const struct sam_io io = {NULL, hostSend, hostReceive, nowUs, wait, attach, input, detach, logLine};
    for (unsigned n = 0; n < sizeof(touchpad); ++n) touchpad[n] = (uint8_t)(n * 7 + 3);
    assert(sam_crc((const uint8_t *)"123456789", 9) == 0x29b1);

    reg[0x68 / 4] = 1 << 8;
    assert(geni_uart_start(&uart, &gio, 0x30000000u, 1) == GENI_UART_NOT_UART);
    reg[0x68 / 4] = 2 << 8;
    reg[0xe24 / 4] = 16 << 16; reg[0xe28 / 4] = 16 << 16;
    sActive = 1; m = 1;                                      /* the firmware left both engines busy */
    assert(geni_uart_start(&uart, &gio, 0x30000000u, 1) == GENI_UART_OK);
    assert(reg[0x48 / 4] == 0x11 && reg[0x4c / 4] == 0x11 && reg[0x268 / 4] == 8 && reg[0x260 / 4] == 0x4380e && !(reg[0x25c / 4] & 3) && reg[0x814 / 4] == 14);

    sam_init(&s, &io);
    assert(sam_open(&s) == SAM_OK && s.version == 0x01231086);
    for (unsigned n = 0; n < 20; ++n) { sam_run(&s); clockUs += 2000; }
    assert(s.cover == 2 && enabled[1] && enabled[3]);
    assert(hid[1].vendor == 0x45e && hid[1].product == 0x9b1 && !memcmp(hid[1].descriptor, keyboard, sizeof(keyboard)));
    assert(hid[3].product == 0x9b2 && !memcmp(hid[3].descriptor, touchpad, sizeof(touchpad)));
    assert(s.battery.fresh && s.battery.present && s.battery.design == 10000 && s.battery.full == 9000 && s.battery.remaining == 5000 && s.battery.voltage == 7712 && s.battery.cycles == 7 && s.battery.external == 1);

    /* Keys: whole, broken once on the way, sent twice, split over several reads. */
    for (unsigned n = 0; n < 200; ++n) {
        const uint8_t key[9] = {1, 0, 0, (uint8_t)n};
        if (n % 5 == 1) corrupt = 1;
        event(0x15, 2, 1, 0, key, 9);
        if (n % 7 == 2) { in -= 5; }                         /* the end arrives later */
        sam_run(&s);
        if (n % 7 == 2) { in += 5; sam_run(&s); }
        assert(hid[1].reports == n + 1 && hid[1].length == 9 && hid[1].last[3] == (uint8_t)n);
    }
    assert(s.count.bad >= 40 && !hid[3].reports);
    twice = 3; loseAck = 1;
    uint8_t answer[4];
    assert(sam_command(&s, 1, 1, 0, 0x13, NULL, 0, answer, 4) == 4 && s.count.resent == 1 && s.count.repeated >= 1);
    twice = 0;
    noAnswer = 1;
    assert(sam_command(&s, 1, 1, 0, 0x13, NULL, 0, answer, 4) == SAM_NO_ANSWER);
    const uint8_t leds[2] = {1, 2};
    assert(sam_set_report(&s, &hid[1], 2, leds, 2) == SAM_OK && outputs == 1 && outputBytes[1] == 2);
    assert(sam_set_report(&s, &hid[5], 2, leds, 2) == SAM_REFUSED);

    /* The cover comes off, and on again. */
    const uint8_t off = 0, on = 1;
    coverOn = 0; event(0x0e, 1, 0, 0x2c, &off, 1);
    for (unsigned n = 0; n < 400; ++n) clockUs += sam_run(&s);
    assert(s.cover == 1 && hid[1].gone == 1 && hid[3].gone == 1);
    coverOn = 1; event(0x0e, 1, 0, 0x2c, &on, 1);
    for (unsigned n = 0; n < 400; ++n) clockUs += sam_run(&s);
    assert(s.cover == 2 && s.device[0].client && s.device[1].client);
    deaf = 1;
    assert(sam_command(&s, 1, 1, 0, 0x13, NULL, 0, answer, 4) == SAM_NO_ACK);

    /* Nothing that arrives may be read or written out of bounds. */
    deaf = 0; srand(5);
    for (unsigned n = 0; n < 200000; ++n) {
        uint8_t b[64];
        for (unsigned k = 0; k < 64; ++k) b[k] = (uint8_t)(rand() % 5 ? rand() : k & 1 ? 0x55 : 0xaa);
        put(b, 1 + rand() % 64);
        sam_service(&s);
    }
    /* Round 82: the display notices of a sleep. Told on at the start; off and on again are taken (0), and a dead line is its error. */
    assert(shown == 1 && sam_display(&s, 0) == 0 && shown == 0 && sam_display(&s, 1) == 0 && shown == 1);
    {   /* Hearing only (a sleep's wait): noise, a battery event and a message with a broken head are no keys; a report of the cover is, however it is cut. */
        struct sam_listen ear;
        uint8_t line[256] = {0x00, 0xaa, 0xaa, 0x13, 0xff};
        uint32_t n = 5;
        for (unsigned kind = 0; kind < 3; ++kind) {             /* 0 battery event, 1 a report, 2 the same with a broken head */
            uint8_t b[28] = {0xaa, 0x55, 0x80, 18, 0, (uint8_t)kind, 0, 0, 0x80, kind ? 0x15 : 0x02, 0, 1, 1, kind ? 0x15 : 0x02, 0, 0x00};
            const uint16_t c = sam_crc(b + 2, 4);
            b[6] = (uint8_t)(c ^ (kind == 2)); b[7] = (uint8_t)(c >> 8);
            memcpy(line + n, b, sizeof b); n += sizeof b;
        }
        for (uint32_t cut = 1; cut < 9; ++cut) {
            memset(&ear, 0, sizeof ear);
            for (uint32_t at = 0; at < n; at += cut) (void)sam_listen(&ear, line + at, n - at < cut ? n - at : cut);
            assert(ear.keys == 1 && ear.others == 1 && ear.last == 0x02 && ear.bytes == n);
        }
    }
    printf("PASS: cover found, %llu frames, %llu broken, %llu repeated, battery, cover off and on\n", (unsigned long long)s.count.frames,
           (unsigned long long)s.count.bad, (unsigned long long)s.count.repeated);
    return 0;
}
