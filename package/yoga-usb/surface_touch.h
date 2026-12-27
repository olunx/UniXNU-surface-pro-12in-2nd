/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The touchscreen's reports (a HID multi-touch digitizer) as an absolute pointer, which macOS takes from any device: a tap is a click, a
 * finger that moves drags, two fingers scroll, a finger that stays is a right click. Hardware independent (tests/surface-touch.c). */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SURFACE_TOUCH_CONTACTS 10u
#define SURFACE_POINTER_REPORT 7u       /* buttons, x (2), y (2), wheel, horizontal wheel */
extern const uint8_t surface_pointer_descriptor[];
extern const uint32_t surface_pointer_descriptor_length;

struct surface_field { uint16_t bit; uint8_t bits, present; int32_t low, high; };
struct surface_touch_layout {
    uint32_t report, bits, contacts, numbered;                  /* report identifier, its length in bits */
    struct surface_field tip[SURFACE_TOUCH_CONTACTS], id[SURFACE_TOUCH_CONTACTS], x[SURFACE_TOUCH_CONTACTS], y[SURFACE_TOUCH_CONTACTS], count;
};

struct surface_touch {
    struct surface_touch_layout layout;
    void (*send)(void *ctx, const uint8_t report[SURFACE_POINTER_REPORT]);
    void *ctx;
    /* Optional (surface_screen.h): every whole frame is offered here first, each finger with the device's own number; 1 = taken, and
     * the pointer is left alone (let go, if it was held). */
    int (*whole)(void *ctx, uint32_t n, const uint32_t *id, const int32_t *x, const int32_t *y);
    uint32_t taken;                     /* the last frame was taken, with this many fingers plus one */
    uint32_t map;                       /* 1 swap x and y, 2 mirror x, 4 mirror y */
    uint32_t turn;                      /* 0, or while macOS draws an upright size: 1 its top is at the panel's left edge, 2 at the right */
    uint32_t mode, buttons, left;       /* left: contacts of a frame still to come (one frame can span reports) */
    int32_t x, y, startX, startY, scrollX, scrollY;
    uint32_t fingers, gathered, gatherId[SURFACE_TOUCH_CONTACTS];
    int32_t gatherX[SURFACE_TOUCH_CONTACTS], gatherY[SURFACE_TOUCH_CONTACTS];
    uint64_t since, last;
    uint64_t frames, ignored;
};

/* Finds the touch report in a HID report descriptor. 1 = found. */
int surface_touch_layout_find(const uint8_t *descriptor, uint32_t length, struct surface_touch_layout *out);
void surface_touch_report(struct surface_touch *t, const uint8_t *report, uint32_t length, uint64_t now_us);
/* Between reports: the right click of a resting finger, and letting go when the device falls silent. */
void surface_touch_tick(struct surface_touch *t, uint64_t now_us);

#ifdef __cplusplus
}
#endif
