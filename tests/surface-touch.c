/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-touch.c package/yoga-usb/surface_touch.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_touch.h"

static uint8_t sent[4096][SURFACE_POINTER_REPORT];
static unsigned n;
static void send(void *c, const uint8_t r[SURFACE_POINTER_REPORT]) { (void)c; if (n < 4096) memcpy(sent[n++], r, SURFACE_POINTER_REPORT); }
#define X(k) (sent[k][1] | sent[k][2] << 8)
#define Y(k) (sent[k][3] | sent[k][4] << 8)

/* A pen collection first, then a touchscreen with two fingers a report, 12-bit coordinates in 16 bits, and a contact count. */
static uint8_t d[400];
static unsigned len;
static void add(const uint8_t *b, unsigned k) { memcpy(d + len, b, k); len += k; }
#define A(...) do { const uint8_t b_[] = {__VA_ARGS__}; add(b_, sizeof(b_)); } while (0)
static void build(void)
{
    len = 0;
    A(0x05, 0x0d, 0x09, 0x02, 0xa1, 0x01, 0x85, 7, 0x09, 0x20, 0xa1, 0x00, 0x09, 0x42, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 1, 0x81, 2, 0x95, 7, 0x81, 3, 0xc0, 0xc0);
    A(0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x85, 0x40);
    for (unsigned f = 0; f < 2; ++f) {
        A(0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x42, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 1, 0x81, 2, 0x95, 3, 0x81, 3, 0x09, 0x51, 0x25, 15, 0x75, 4, 0x95, 1, 0x81, 2);
        A(0x05, 0x01, 0x09, 0x30, 0x26, 0xff, 0x0f, 0x75, 16, 0x95, 1, 0x81, 2, 0x09, 0x31, 0x26, 0x00, 0x08, 0x81, 2, 0xc0);
    }
    A(0x05, 0x0d, 0x09, 0x54, 0x25, 10, 0x75, 8, 0x95, 1, 0x81, 2, 0xc0);
}
static struct surface_touch t;
static void touch(unsigned count, unsigned tips, int x0, int y0, int x1, int y1, uint64_t us)
{
    const uint8_t r[12] = {0x40, (uint8_t)(tips & 1), (uint8_t)x0, (uint8_t)(x0 >> 8), (uint8_t)y0, (uint8_t)(y0 >> 8),
                           (uint8_t)((tips >> 1 & 1) | 0x10), (uint8_t)x1, (uint8_t)(x1 >> 8), (uint8_t)y1, (uint8_t)(y1 >> 8), (uint8_t)count};
    surface_touch_report(&t, r, 12, us);
}
static void begin(void) { struct surface_touch_layout l = t.layout; memset(&t, 0, sizeof(t)); t.layout = l; t.send = send; n = 0; }

/* A taker of whole frames (the touch screen of surface_screen.h): what it was offered, and whether it takes. */
static unsigned offered, lastN, takes;
static uint32_t lastId[10];
static int32_t lastX[10], lastY[10];
static int whole(void *c, uint32_t k, const uint32_t *id, const int32_t *x, const int32_t *y)
{
    (void)c;
    ++offered; lastN = k;
    for (uint32_t i = 0; i < k && i < 10; ++i) { lastId[i] = id[i]; lastX[i] = x[i]; lastY[i] = y[i]; }
    return (int)takes;
}

int main(void)
{
    build();
    assert(surface_touch_layout_find(d, len, &t.layout));
    assert(t.layout.report == 0x40 && t.layout.contacts == 2 && t.layout.bits == 88 && t.layout.x[0].high == 4095 && t.layout.y[1].high == 2048 && t.layout.x[1].bit == 48);
    begin();
    touch(1, 1, 2048, 1024, 0, 0, 1000); touch(1, 1, 2050, 1024, 0, 0, 20000); assert(n == 1 && sent[0][0] == 0);
    touch(1, 0, 2050, 1024, 0, 0, 60000);
    assert(n == 3 && sent[1][0] == 1 && sent[2][0] == 0 && abs(X(1) - 16387) < 30 && abs(Y(1) - 16383) < 30);
    begin();                                                /* a drag starts where the finger came down */
    touch(1, 1, 100, 100, 0, 0, 1000);
    for (int k = 1; k <= 20; ++k) touch(1, 1, 100 + 50 * k, 100, 0, 0, 1000 + 8000u * k);
    assert(sent[1][0] == 1 && X(1) == X(0) && sent[n - 1][0] == 1 && X(n - 1) > X(1));
    touch(1, 0, 1100, 100, 0, 0, 200000); assert(sent[n - 1][0] == 0);
    begin();                                                /* two fingers up: the page goes up, no button, the pointer stays */
    touch(1, 1, 1000, 1500, 0, 0, 1000); touch(2, 3, 1000, 1500, 1200, 1500, 9000);
    int wheel = 0;
    for (int k = 1; k <= 40; ++k) touch(2, 3, 1000, 1500 - 20 * k, 1200, 1500 - 20 * k, 9000 + 8000u * k);
    touch(1, 1, 1000, 700, 0, 0, 400000); touch(1, 0, 1000, 700, 0, 0, 410000);
    for (unsigned k = 0; k < n; ++k) { wheel += (int8_t)sent[k][5]; assert(!sent[k][0] && X(k) == X(0) && Y(k) == Y(0)); }
    assert(wheel >= 26 && wheel <= 28);
    begin();                                                /* a resting finger: right click, once */
    touch(1, 1, 3000, 300, 0, 0, 1000);
    for (uint64_t us = 1000; us < 2000000; us += 16000) { touch(1, 1, 3000, 300, 0, 0, us); surface_touch_tick(&t, us); }
    touch(1, 0, 3000, 300, 0, 0, 2000000);
    assert(n == 3 && sent[1][0] == 2 && sent[2][0] == 0);
    begin();                                                /* the device falls silent in a drag: the button comes up */
    touch(1, 1, 10, 10, 0, 0, 1000); touch(1, 1, 900, 900, 0, 0, 9000); surface_touch_tick(&t, 100000); assert(sent[n - 1][0] == 1);
    surface_touch_tick(&t, 400000); assert(sent[n - 1][0] == 0 && t.mode == 0);
    begin(); t.map = 7;                                     /* turned panel */
    touch(1, 1, 0, 2048, 0, 0, 1000); assert(X(0) == 0 && Y(0) == 32767);
    begin(); t.turn = 1;                                    /* an upright size, its top at the panel's left edge: the panel's top left is the picture's top right */
    touch(1, 1, 0, 0, 0, 0, 1000); assert(X(0) == 32767 && Y(0) == 0);
    begin(); t.turn = 2;                                    /* its top at the right edge: the panel's top left is the picture's bottom left */
    touch(1, 1, 0, 0, 0, 0, 1000); assert(X(0) == 0 && Y(0) == 32767);
    begin();                                                /* three fingers in two reports are one frame */
    touch(3, 3, 100, 100, 200, 100, 1000); assert(!n); touch(0, 1, 300, 100, 0, 0, 1100); assert(n == 1 && t.fingers == 3);
    for (unsigned k = 0; k < 300000; ++k) {
        uint8_t r[400]; const unsigned size = rand() % 400;
        for (unsigned b = 0; b < size; ++b) r[b] = (uint8_t)rand();
        struct surface_touch_layout l; (void)surface_touch_layout_find(r, size, &l);
        uint8_t broken[400]; memcpy(broken, d, len); broken[rand() % len] = (uint8_t)rand();
        if (surface_touch_layout_find(broken, len, &l)) {
            struct surface_touch u = {.layout = l, .send = send};
            uint8_t body[8200]; const unsigned bytes = l.bits / 8 + 2 < sizeof(body) ? l.bits / 8 + 2 : sizeof(body);
            for (unsigned b = 0; b < bytes; ++b) body[b] = (uint8_t)rand();
            body[0] = (uint8_t)l.report; n = 0;
            surface_touch_report(&u, body, bytes, k); surface_touch_tick(&u, k + 1000000);
        }
    }
    /* The taker. Not taking: offered every frame, and the pointer works as before. */
    begin(); t.whole = whole; offered = takes = 0;
    touch(1, 1, 1000, 1000, 0, 0, 1000); touch(0, 0, 0, 0, 0, 0, 20000);
    assert(offered == 2 && n == 3 && sent[1][0] == 1 && sent[2][0] == 0 && !t.taken);              /* there, click, let go */
    /* Taking: the fingers with the device's numbers and their places, nothing for the pointer; all up when they leave. */
    takes = 1; n = 0;
    touch(2, 3, 1000, 1000, 3000, 1500, 30000);
    assert(lastN == 2 && lastId[0] == 0 && lastId[1] == 1 && lastX[0] == 1000 * 32767 / 4095 && lastY[1] == 1500 * 32767 / 2048 && t.taken == 3 && !n);
    touch(2, 2, 0, 0, 3100, 1500, 40000);                                                           /* the first left */
    assert(lastN == 1 && lastId[0] == 1 && lastX[0] == 3100 * 32767 / 4095 && t.taken == 2);
    surface_touch_tick(&t, 100000);                                                                 /* a pause is no lift */
    assert(lastN == 1 && offered == 4);
    surface_touch_tick(&t, 40000 + 250001);                                                         /* the device fell silent: up */
    assert(lastN == 0 && offered == 5 && t.taken == 1 && !n);
    surface_touch_tick(&t, 900000);
    assert(offered == 5);
    /* The taker comes while the pointer drags: the button is let go, without a click. */
    takes = 0; n = 0;
    touch(1, 1, 1000, 1000, 0, 0, 1000000); touch(1, 1, 2000, 1000, 0, 0, 1010000);
    assert(n == 3 && sent[2][0] == 1);
    takes = 1;
    touch(1, 1, 2100, 1000, 0, 0, 1020000);
    assert(n == 4 && sent[3][0] == 0 && t.taken == 2);
    takes = 0;                                                                                      /* and goes: the pointer starts afresh */
    touch(0, 0, 0, 0, 0, 0, 1030000);
    assert(n == 4 && !t.taken);
    puts("PASS: touch layout, tap, drag, two-finger scroll, right click, silence, turned panel, split frames, a taker of whole frames");
    return 0;
}
