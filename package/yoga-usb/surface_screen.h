/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The touchscreen as a touch screen (branch optim, 2026-12-24): fingers as fingers, so that macOS 27 itself makes taps, drags,
 * scrolling with momentum, pinching and its gestures of them, instead of the one pointer surface_touch.c makes of a frame.
 *
 * macOS 27.3 takes a plain HID touch screen (Digitizer page, Touch Screen) as a display one can touch when the device says it is
 * built in and part of a display, and names the display by its "displayUUID" (SurfaceUsbInput.cpp publishes it so). The report
 * here is that of lenzhang/UniXNU-xiaomipad8pro's TouchScreenHid.h and TouchNative.h as carried in yzddmr6/onepluspad-2pro-macos
 * (Copyright (c) 2026, Leo Zhang. All rights reserved. BSD-2-Clause-Patent), which macOS 27.3 is known to take on two tablets:
 * eight fingers of six bytes each: bit 0 tip, bit 1 in range, bit 2 valid, bit 3 untouch (with tip: cancelled); the finger's
 * number, 0 for none, here the place in the report plus one; x and y, 0 to 32767. A finger that leaves is told once more with
 * only "valid", at its last place; its place in the report is free from the frame after that.
 * Hardware independent: tests/surface-screen.c */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SURFACE_SCREEN_FINGERS 8u
#define SURFACE_SCREEN_REPORT (1u + 6u * SURFACE_SCREEN_FINGERS)   /* 49 bytes, the first the report's number (1) */
#define SURFACE_SCREEN_MAX 32767

struct surface_screen {
    struct { uint8_t state; uint32_t id; uint16_t x, y; } finger[SURFACE_SCREEN_FINGERS];   /* state: 0 free, 1 down, 2 leaving */
    uint32_t reports, downs, ups, cancels, crowded, most;
};

/* The report descriptor for a panel of that size in tenths of a millimetre. Returns its length, 0 if `capacity` is too small. */
uint32_t surface_screen_descriptor(uint8_t *out, uint32_t capacity, int32_t width, int32_t height);
/* One frame: `n` fingers down, each with the device's own number and its place 0..32767. Returns 1 with the report to send, 0 when
 * there is nothing to tell (no finger down before or now). */
int surface_screen_frame(struct surface_screen *s, uint32_t n, const uint32_t *id, const int32_t *x, const int32_t *y, uint8_t report[SURFACE_SCREEN_REPORT]);
/* Every finger given up (the device fell silent, the machine goes to sleep): the number of reports written, 0 or 2. */
uint32_t surface_screen_cancel(struct surface_screen *s, uint8_t reports[2][SURFACE_SCREEN_REPORT]);

#ifdef __cplusplus
}
#endif
