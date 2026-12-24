/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See surface_screen.h (after TouchScreenHid.h and TouchNative.h, Copyright (c) 2026, Leo Zhang. All rights reserved.). */
#include "surface_screen.h"
#include <string.h>

enum { TIP = 1, IN_RANGE = 2, VALID = 4, UNTOUCH = 8 };
enum { FREE, DOWN, LEAVING };

struct writer { uint8_t *out; uint32_t at, capacity; };
static void item(struct writer *w, uint8_t tag, int32_t value, uint32_t size)
{
    if (w->at + 1 + size > w->capacity) { w->at = w->capacity + 1; return; }
    w->out[w->at++] = (uint8_t)(tag | size);
    for (uint32_t i = 0; i < size; ++i) w->out[w->at++] = (uint8_t)((uint32_t)value >> (8 * i));
}

uint32_t surface_screen_descriptor(uint8_t *out, uint32_t capacity, int32_t width, int32_t height)
{
    struct writer w = {out, 0, capacity};
    item(&w, 0x04, 0x0d, 1); item(&w, 0x08, 0x04, 1);           /* digitizers, touch screen */
    item(&w, 0xa0, 0x01, 1);                                    /* application */
    item(&w, 0x84, 1, 1);                                       /*   report 1 */
    for (uint32_t f = 0; f < SURFACE_SCREEN_FINGERS; ++f) {
        item(&w, 0x04, 0x0d, 1); item(&w, 0x08, 0x22, 1);       /*   a finger */
        item(&w, 0xa0, 0x02, 1);                                /*   logical */
        item(&w, 0x64, 0, 1); item(&w, 0x54, 0, 1);             /*     no unit */
        item(&w, 0x34, 0, 1); item(&w, 0x44, 0, 1);             /*     physical as logical */
        item(&w, 0x08, 0x42, 1); item(&w, 0x08, 0x32, 1);       /*     tip, in range */
        item(&w, 0x08, 0x47, 1); item(&w, 0x08, 0x34, 1);       /*     valid, untouch */
        item(&w, 0x14, 0, 1); item(&w, 0x24, 1, 1);
        item(&w, 0x74, 1, 1); item(&w, 0x94, 4, 1); item(&w, 0x80, 0x02, 1);
        item(&w, 0x94, 4, 1); item(&w, 0x80, 0x03, 1);          /*     four bits unused */
        item(&w, 0x08, 0x51, 1);                                /*     the finger's number */
        item(&w, 0x24, 255, 2);
        item(&w, 0x74, 8, 1); item(&w, 0x94, 1, 1); item(&w, 0x80, 0x02, 1);
        item(&w, 0x04, 0x01, 1);                                /*     generic desktop */
        item(&w, 0x24, SURFACE_SCREEN_MAX, 2);
        item(&w, 0x64, 0x11, 1); item(&w, 0x54, 0x0e, 1);       /*     centimetres, by a hundredth: tenths of a millimetre */
        item(&w, 0x74, 16, 1); item(&w, 0x94, 1, 1);
        item(&w, 0x44, width, 2); item(&w, 0x08, 0x30, 1);      /*     x */
        item(&w, 0x80, 0x02, 1);
        item(&w, 0x44, height, 2); item(&w, 0x08, 0x31, 1);     /*     y */
        item(&w, 0x80, 0x02, 1);
        item(&w, 0xc0, 0, 0);
    }
    item(&w, 0xc0, 0, 0);
    return w.at <= capacity ? w.at : 0;
}

static void put(uint8_t *report, uint32_t f, uint32_t flags, uint16_t x, uint16_t y)
{
    uint8_t *p = report + 1 + 6 * f;
    p[0] = (uint8_t)flags;
    p[1] = (uint8_t)(f + 1);
    p[2] = (uint8_t)x; p[3] = (uint8_t)(x >> 8);
    p[4] = (uint8_t)y; p[5] = (uint8_t)(y >> 8);
}
static uint16_t place(int32_t v) { return (uint16_t)(v < 0 ? 0 : v > SURFACE_SCREEN_MAX ? SURFACE_SCREEN_MAX : v); }

int surface_screen_frame(struct surface_screen *s, uint32_t n, const uint32_t *id, const int32_t *x, const int32_t *y, uint8_t report[SURFACE_SCREEN_REPORT])
{
    int tell = 0;
    uint32_t down = 0;
    memset(report, 0, SURFACE_SCREEN_REPORT);
    report[0] = 1;
    for (uint32_t f = 0; f < SURFACE_SCREEN_FINGERS; ++f)       /* who left with the last frame is gone now */
        if (s->finger[f].state == LEAVING) s->finger[f].state = FREE;
    for (uint32_t f = 0; f < SURFACE_SCREEN_FINGERS; ++f) {
        if (s->finger[f].state != DOWN) continue;
        uint32_t c = 0;
        while (c < n && id[c] != s->finger[f].id) ++c;
        tell = 1;
        if (c < n) {
            s->finger[f].x = place(x[c]);
            s->finger[f].y = place(y[c]);
            put(report, f, TIP | IN_RANGE | VALID, s->finger[f].x, s->finger[f].y);
        } else {
            put(report, f, VALID, s->finger[f].x, s->finger[f].y);
            s->finger[f].state = LEAVING;
            ++s->ups;
        }
    }
    for (uint32_t c = 0; c < n; ++c) {
        uint32_t f = 0, known = 0;
        for (uint32_t k = 0; k < SURFACE_SCREEN_FINGERS; ++k) known |= s->finger[k].state != FREE && s->finger[k].id == id[c];
        if (known) continue;                                    /* followed above, or the same number again in the frame it left in */
        while (f < SURFACE_SCREEN_FINGERS && s->finger[f].state != FREE) ++f;
        if (f == SURFACE_SCREEN_FINGERS) { ++s->crowded; continue; }
        s->finger[f].state = DOWN;
        s->finger[f].id = id[c];
        s->finger[f].x = place(x[c]);
        s->finger[f].y = place(y[c]);
        put(report, f, TIP | IN_RANGE | VALID, s->finger[f].x, s->finger[f].y);
        tell = 1;
        ++s->downs;
    }
    for (uint32_t f = 0; f < SURFACE_SCREEN_FINGERS; ++f) down += s->finger[f].state == DOWN;
    if (down > s->most) s->most = down;
    if (tell) ++s->reports;
    return tell;
}

uint32_t surface_screen_cancel(struct surface_screen *s, uint8_t reports[2][SURFACE_SCREEN_REPORT])
{
    uint32_t any = 0;
    memset(reports, 0, 2 * SURFACE_SCREEN_REPORT);
    reports[0][0] = reports[1][0] = 1;
    for (uint32_t f = 0; f < SURFACE_SCREEN_FINGERS; ++f) {
        if (s->finger[f].state == DOWN) {
            put(reports[0], f, TIP | IN_RANGE | VALID | UNTOUCH, s->finger[f].x, s->finger[f].y);
            put(reports[1], f, VALID, s->finger[f].x, s->finger[f].y);
            any = 1;
        }
        s->finger[f].state = FREE;
    }
    if (!any) return 0;
    ++s->cancels;
    s->reports += 2;
    return 2;
}
