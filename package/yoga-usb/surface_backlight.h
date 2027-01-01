/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The panel's backlight on the Surface Pro 12-inch 2nd Edition: a pulse-width output of the PMK8850 power chip (chip 0 on SPMI bus 0,
 * block 0xe8; its pin is the chip's GPIO 5), reached through the SoC's SPMI arbiter. The device tree this machine runs Linux with names it
 * (pwm-backlight on pmk8850_pwm channel 0, period 5118750 ns). Nothing here depends on the kernel: SurfaceBacklight.cpp gives the register
 * windows, tests/surface-backlight.c a model of them.
 *
 * The firmware leaves the output running, and this code keeps what it finds: clock, divider, resolution and the output's switches are read
 * and never written. A brightness is one two-byte write of the pulse width and one of the sync bit, read back afterwards. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The arbiter's register windows (Linux glymur.dtsi, arbiter@c400000 and spmi@c426000): core, chnl_map, chnl_owner, obsrvr, chnls. */
enum { SURFACE_SPMI_CORE, SURFACE_SPMI_MAP, SURFACE_SPMI_OWNER, SURFACE_SPMI_OBSERVER, SURFACE_SPMI_CHANNELS, SURFACE_SPMI_WINDOWS };

struct surface_spmi_io {
    uint32_t (*read)(void *context, unsigned window, uint32_t offset);
    void (*write)(void *context, unsigned window, uint32_t offset, uint32_t value);
    uint64_t (*microseconds)(void *context);
    void *context;
};

struct surface_spmi {
    struct surface_spmi_io io;
    uint32_t version, count;      /* of bus 0 */
    uint32_t status;              /* the last transfer's, as the arbiter gave it */
};

enum {
    SURFACE_SPMI_OK = 0,
    SURFACE_SPMI_VERSION = -1,    /* not an arbiter of version 8, or it has no channels */
    SURFACE_SPMI_ABSENT = -2,     /* no channel for that block */
    SURFACE_SPMI_SILENT = -3,     /* no answer within a millisecond */
    SURFACE_SPMI_FAILED = -4,     /* the arbiter reported a failure, a refusal or a dropped transfer */
    SURFACE_SPMI_FOREIGN = -5,    /* the block's write channel belongs to another side */
    SURFACE_SPMI_ARGUMENT = -6,
};

int surface_spmi_open(struct surface_spmi *bus);
/* The channel of a block (chip << 8 | block) and the side that may write through it (0: this one). Linux's rule: the last channel this side
 * owns, or else the first there is. */
int surface_spmi_find(struct surface_spmi *bus, uint32_t block, int *channel, int *owner);
int surface_spmi_read(struct surface_spmi *bus, int channel, uint8_t address, uint8_t *bytes, unsigned count);        /* 1 to 4 bytes */
int surface_spmi_write(struct surface_spmi *bus, int channel, uint8_t address, const uint8_t *bytes, unsigned count);

enum {
    SURFACE_BACKLIGHT_OK = 0,
    SURFACE_BACKLIGHT_KIND = -10,     /* the block is not a pulse-width output this code knows */
    SURFACE_BACKLIGHT_IDLE = -11,     /* the firmware did not leave it running: no clock, output off, or fed from a ramp */
    SURFACE_BACKLIGHT_MISMATCH = -12, /* the pulse width read back is not the one written */
};

struct surface_backlight {
    struct surface_spmi *bus;
    int channel, owner, pin;          /* the output's channel and who may write it; the pin's channel or -1 */
    uint8_t kind, clock_select, divider, control, pin_mode, pin_source, bits, usable;
    uint16_t most, least, value, found;   /* the range a brightness is kept in; now; as the firmware left it */
    uint32_t clock_hz, period_ns;
    uint32_t sets, refused, failures;
    int error;                        /* why it is not usable, or the last failed transfer */
};

/* Reads the output as the firmware left it. Returns 0 if a brightness can be set. */
int surface_backlight_look(struct surface_backlight *light, struct surface_spmi *bus);
/* A pulse width, kept within least..most. */
int surface_backlight_set(struct surface_backlight *light, uint32_t value);
/* No pulse at all, for a display that sleeps; `value` stays what it was, and the next surface_backlight_set lights the panel again. */
int surface_backlight_out(struct surface_backlight *light);
/* 0 to 100 for the eye: the pulse width grows with the square. */
uint32_t surface_backlight_percent(const struct surface_backlight *light);
uint32_t surface_backlight_for_percent(const struct surface_backlight *light, uint32_t percent);
/* Luminance, as signed 16.16, taking `top` for the whole range; the light is linear in the pulse width. */
uint32_t surface_backlight_for_nits(const struct surface_backlight *light, int32_t nits, uint32_t top);
/* Whether a request for the whole width is left aside: one that comes within 1.5 s of a change of the display's size while less is set. macOS
 * then asks once for the top of the scale, whatever the slider says (Surface, boots 33 to 61: 0.03 to 0.35 s after 'macOS chose size'). The
 * size named during the start (its first minute) does not count. All in milliseconds since the start; changed 0: no change yet. */
int surface_backlight_stays(const struct surface_backlight *light, uint32_t wanted, uint32_t now_set, uint64_t changed, uint64_t now);
uint32_t surface_backlight_millinits(const struct surface_backlight *light, uint32_t value, uint32_t top);

#ifdef __cplusplus
}
#endif
