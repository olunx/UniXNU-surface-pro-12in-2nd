/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A sensor's raw picture as a colour picture (surface_colour.c): for the cameras, on the way to a camera macOS can use. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Which colour the sensor's first two pixels of its first row see; the second row has the other two. */
enum surface_colour_pattern {
    SURFACE_COLOUR_GRBG = 0,                    /* green red / blue green */
    SURFACE_COLOUR_RGGB,                        /* red green / green blue */
    SURFACE_COLOUR_BGGR,                        /* blue green / green red */
    SURFACE_COLOUR_GBRG,                        /* green blue / red green */
};

/* A raw picture as it comes over the link: ten bits a pixel, four pixels in five bytes, rows `stride` bytes apart. */
struct surface_colour_raw {
    const volatile uint8_t *bytes;
    uint32_t width, height, stride;
    enum surface_colour_pattern pattern;
};

struct surface_colour {
    uint16_t black;                             /* the sensor's level for no light, of 1023 */
    uint16_t gain[3];                           /* red, green, blue; 256 is one */
    uint16_t lift;                              /* all three once more, where the sensor's longest exposure and highest gain are not enough; 256 is one */
    int16_t mix[9];                             /* red, green, blue out of red, green, blue in; 256 is one, and each row's sum is 256, so grey stays grey */
    uint8_t curve[1024];                        /* light as the sensor counts it to a display's 0..255 */
};

/* The means of the pattern's four places (row 0: [0] [1]; row 1: [2] [3]), of 1023, over every `step`th pair of rows and columns. */
void surface_colour_sites(const struct surface_colour_raw *raw, uint32_t step, uint32_t mean[4]);

void surface_colour_begin(struct surface_colour *colour, uint16_t black);
/* Gains that make the picture's mean grey, from the four places' means; each change goes a quarter of the way, so that a
 * moving picture does not flicker, and no gain leaves one half to four. */
void surface_colour_balance(struct surface_colour *colour, enum surface_colour_pattern pattern, const uint32_t mean[4]);

/* `width` x `height` pixels of blue, green, red, 255, from the raw picture's part that begins at (left, top); `left` and `top`
 * even, and the part inside the picture. Returns 0, or 1 when the part does not fit (nothing is written then). */
int surface_colour_bgra(const struct surface_colour *colour, const struct surface_colour_raw *raw, uint32_t left, uint32_t top,
                        uint32_t width, uint32_t height, uint8_t *out, uint32_t out_stride);

/* Fuller colours: each colour less what of the two others its filter lets through. Not measured on these sensors; the numbers are those the
 * OnePlus Pad 2 Pro port uses for both of its cameras (surface_colour.c says where from). */
void surface_colour_rich(struct surface_colour *colour);

/* How long the sensor gathers light and how much it amplifies, from the picture before. */
struct surface_exposure {
    uint32_t permille;                          /* of the time a picture has: 1 to 900 */
    uint32_t gain16;                            /* 16 is one, 248 the most */
    uint32_t lift;                              /* for surface_colour.lift */
    uint32_t wait;                              /* pictures still to pass: the last change is not in them yet */
};
void surface_exposure_begin(struct surface_exposure *light);
/* `mean`: the four places' means, `black` as above. 1: permille or gain16 is new and is to be told to the sensor. */
int surface_exposure_next(struct surface_exposure *light, const uint32_t mean[4], uint16_t black);

#ifndef KERNEL
/* The same picture as two planes, brightness and colour (BT.709, 16 to 235: what macOS calls 420v). `width` x `height`: of the picture
 * that comes out, from the raw one's part that begins at (left, top). `thirds` 0: pixel for pixel. 1: three pixels of the raw picture
 * become two, across and down (1920x1080 to 1280x720), each a third of the way mixed with its neighbour. Rows `from` to `to` alone are made, both
 * even, so that several threads can share a picture. `turn`: 1 left and right change places, 2 up and down, 3 both (half a turn); `from` and `to` stay the raw picture's.
 * 0, or 1 when something does not fit (nothing is written then). */
int surface_colour_420(const struct surface_colour *colour, const struct surface_colour_raw *raw, uint32_t left, uint32_t top, uint32_t width,
                       uint32_t height, int thirds, int turn, uint32_t from, uint32_t to, uint8_t *light, uint32_t light_stride, uint8_t *tint, uint32_t tint_stride);
#endif

#ifdef __cplusplus
}
#endif
