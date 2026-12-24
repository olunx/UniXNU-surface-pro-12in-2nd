/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-screen.c package/yoga-usb/surface_screen.c package/yoga-usb/surface_touch.c */
/* surface_screen.c: the descriptor read back with the port's own HID reader, fingers coming, moving, leaving and coming again,
 * more fingers than places, the device's numbers reused, and everything given up at once. */
#include "surface_screen.h"
#include "surface_touch.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t flags(const uint8_t *r, unsigned f) { return r[1 + 6 * f]; }
static uint32_t number(const uint8_t *r, unsigned f) { return r[2 + 6 * f]; }
static uint32_t xOf(const uint8_t *r, unsigned f) { return r[3 + 6 * f] | (uint32_t)r[4 + 6 * f] << 8; }
static uint32_t yOf(const uint8_t *r, unsigned f) { return r[5 + 6 * f] | (uint32_t)r[6 + 6 * f] << 8; }

int main(void)
{
    uint8_t d[768], r[SURFACE_SCREEN_REPORT], two[2][SURFACE_SCREEN_REPORT];
    const uint32_t length = surface_screen_descriptor(d, sizeof d, 2536, 1691);
    struct surface_touch_layout l;
    assert(length && length < 700 && !surface_screen_descriptor(d, 100, 2536, 1691));
    assert(d[0] == 0x05 && d[1] == 0x0d && d[2] == 0x09 && d[3] == 0x04 && d[length - 1] == 0xc0);
    /* The port's own reader of touch screens finds eight fingers of 48 bits in report 1, tip first, x and y of 16 bits to 32767. */
    assert(surface_screen_descriptor(d, sizeof d, 2536, 1691) == length && surface_touch_layout_find(d, length, &l));
    assert(l.report == 1 && l.numbered && l.contacts == 8 && l.bits == 8 * 48 && !l.count.present);
    for (unsigned f = 0; f < 8; ++f)
        assert(l.tip[f].bit == 48 * f && l.id[f].bit == 48 * f + 8 && l.id[f].bits == 8 && l.x[f].bit == 48 * f + 16 && l.x[f].bits == 16 && l.x[f].high == 32767 &&
               l.y[f].bit == 48 * f + 32 && l.y[f].high == 32767);

    struct surface_screen s;
    memset(&s, 0, sizeof s);
    assert(!surface_screen_frame(&s, 0, 0, 0, 0, r));                   /* nothing down, nothing to tell */
    uint32_t id[10] = {7, 3};
    int32_t x[10] = {100, 20000}, y[10] = {200, 30000};
    assert(surface_screen_frame(&s, 1, id, x, y, r) && r[0] == 1 && flags(r, 0) == 7 && number(r, 0) == 1 && xOf(r, 0) == 100 && yOf(r, 0) == 200 && !flags(r, 1) && !number(r, 1));
    x[0] = 150;                                                         /* it moves, a second comes */
    assert(surface_screen_frame(&s, 2, id, x, y, r) && flags(r, 0) == 7 && xOf(r, 0) == 150 && flags(r, 1) == 7 && number(r, 1) == 2 && xOf(r, 1) == 20000 && yOf(r, 1) == 30000);
    /* The first leaves: told once more as valid only, where it was; the second stays in its place in the report. */
    assert(surface_screen_frame(&s, 1, id + 1, x + 1, y + 1, r) && flags(r, 0) == 4 && number(r, 0) == 1 && xOf(r, 0) == 150 && flags(r, 1) == 7);
    /* The frame after: its place is empty; a new finger with the device's old number takes it. */
    uint32_t id2[2] = {3, 7};
    int32_t x2[2] = {20000, 9}, y2[2] = {30000, 8};
    assert(surface_screen_frame(&s, 2, id2, x2, y2, r) && flags(r, 1) == 7 && flags(r, 0) == 7 && number(r, 0) == 1 && xOf(r, 0) == 9 && s.downs == 3 && s.ups == 1 && s.most == 2);
    assert(surface_screen_frame(&s, 0, 0, 0, 0, r) && flags(r, 0) == 4 && flags(r, 1) == 4 && s.ups == 3);      /* both leave */
    assert(!surface_screen_frame(&s, 0, 0, 0, 0, r) && !flags(r, 0) && !number(r, 0));                         /* and then nothing */
    /* A number that leaves and comes back in the very next frame: left in one, down in the next but one (its place is told as left first). */
    id[0] = 5; x[0] = 1; y[0] = 1;
    assert(surface_screen_frame(&s, 1, id, x, y, r) && flags(r, 0) == 7);
    assert(surface_screen_frame(&s, 0, 0, 0, 0, r) && flags(r, 0) == 4);
    assert(surface_screen_frame(&s, 1, id, x, y, r) && flags(r, 0) == 7 && number(r, 0) == 1);
    assert(surface_screen_frame(&s, 0, 0, 0, 0, r));
    assert(!surface_screen_frame(&s, 0, 0, 0, 0, r));
    /* Ten fingers: eight places, two counted as crowded out; places out of range are held to the panel. */
    for (unsigned c = 0; c < 10; ++c) { id[c] = 20 + c; x[c] = c == 0 ? -5 : c == 1 ? 40000 : (int32_t)(1000 * c); y[c] = 500; }
    assert(surface_screen_frame(&s, 10, id, x, y, r) && s.crowded == 2 && s.most == 8 && xOf(r, 0) == 0 && xOf(r, 1) == 32767 && xOf(r, 7) == 7000);
    for (unsigned f = 0; f < 8; ++f) assert(flags(r, f) == 7 && number(r, f) == f + 1);
    /* All given up: with tip and untouch, then valid only; nothing is down afterwards. */
    assert(surface_screen_cancel(&s, two) == 2 && s.cancels == 1);
    for (unsigned f = 0; f < 8; ++f) assert(flags(two[0], f) == 15 && flags(two[1], f) == 4 && number(two[0], f) == f + 1 && xOf(two[1], f) == xOf(two[0], f));
    assert(surface_screen_cancel(&s, two) == 0 && !surface_screen_frame(&s, 0, 0, 0, 0, r));

    puts("PASS: touch screen: descriptor (eight fingers, read back by the port's own reader), down, move, leave, a place reused, a number reused, ten fingers, all given up");
    return 0;
}
