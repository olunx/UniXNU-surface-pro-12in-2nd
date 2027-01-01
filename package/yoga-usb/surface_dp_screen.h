/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The external display as a screen of macOS (stage 5 of the switch dp): what SurfaceDp.cpp, which owns the hardware, and
 * SurfaceExternalDisplay.cpp, which is the screen macOS sees, ask of each other. */
#ifndef SURFACE_DP_SCREEN_H
#define SURFACE_DP_SCREEN_H
#include <stdint.h>
#include "surface_dp_sink.h"
#ifdef __cplusplus
extern "C" {
#endif

struct surface_dp_screen {
    struct surface_dp_picture picture;  /* what the display is being sent */
    char maker[4];                      /* three letters */
    uint16_t product;
    char name[14];                      /* the display's own name, or empty */
    uint8_t width_cm, height_cm;
    uint32_t stride;                    /* bytes a line of a buffer: blue, green, red, one unused, a pixel */
    uint32_t buffers;                   /* 1: the one the display processor reads; 2: two, to change between */
    uint32_t edid_bytes;                /* 0, 128 or 256 */
    uint8_t edid[256];                  /* the display's identity blocks as it gave them */
};

/* Told of a display that has come (1: its picture is running from buffer 0, which is black) and of one that is going (0: before
 * anything of its picture is taken down). Called on the driver's own thread; it may call the functions below. One watcher. */
typedef void (*surface_dp_screen_watcher)(int there, void *ctx);

/* SurfaceDp.cpp */
void surface_dp_screen_watch(surface_dp_screen_watcher watcher, void *ctx);
int surface_dp_screen_get(struct surface_dp_screen *out);       /* 1: a screen is there, and *out is it */
void *surface_dp_screen_buffer(unsigned which);                 /* its memory (write-combining), or null */
int surface_dp_screen_show(unsigned which);                     /* the display processor reads this buffer from its next frame on; 0: no screen */
int surface_dp_screen_taken(void);                              /* 1: the last change of buffer has been taken (or there is no screen) */
uint32_t surface_dp_screen_frames(void);                        /* the frames the interface has ended */
/* macOS switches the screen off (0) or on again (1). Off: the picture and the link are taken down within a tenth of a second, so
 * that the display goes to sleep; it stays macOS's display, buffers can still be written and named, and none is waited for. On:
 * the picture is lit again from the buffer named last. A display that does not light again is reported as gone. */
void surface_dp_screen_power(int on);

/* SurfaceExternalDisplay.cpp */
int surface_screen_attach(void);                /* 0: the screen's service is there (without a display yet); 1: this build has none; below 0: where it stopped */
void surface_screen_stats(uint32_t out[24]);

#ifdef __cplusplus
}
#endif
#endif
