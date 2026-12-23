/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* The WSA884x speaker amplifier after its reset, over the SoundWire link (surface_swr.h): what Linux's sound/soc/codecs/wsa884x.c
 * does in wsa884x_init for a speaker (the list of settings, the output stage's word, the sensing and ramp gains, the gain taken from
 * the registers as long as no compander data comes), each setting read back. The amplifier's output stage stays off.
 * The settings are that file's (SurfaceWsa884xTables.h, generated); so this file carries its licence.
 * cc -Ipackage/yoga-usb tests/surface-wsa.c package/yoga-usb/surface_wsa884x.c package/yoga-usb/surface_swr.c */
#include "surface_swr.h"
#ifdef __cplusplus
extern "C" {
#endif
struct surface_wsa_report {
    uint8_t kind;                       /* 0 WSA8840, 5 WSA8845, 0xc WSA8845H */
    uint16_t settings, differ, unread;  /* of the list and the five words after it: how many read back otherwise, how many not at all */
    uint16_t first_differ;              /* the first register that read back otherwise, and what it said */
    uint8_t first_value, first_wanted;
    uint8_t output, state;              /* the output stage's switch and its state machine's word afterwards */
};
enum { SURFACE_WSA_OK = 0, SURFACE_WSA_NO_ANSWER = -1, SURFACE_WSA_FULL = -2 };
/* ids: the caller's two counters of commands (read, write). */
int surface_wsa_setup(const struct surface_swr_io *io, uint8_t ids[2], unsigned device, struct surface_wsa_report *report);

/* The output stage (round 73), what Linux does when a playback starts and ends (wsa884x_spkr_post_pmu, wsa884x_spkr_event,
 * wsa884x_mute_stream): on: the delay and the current limit of a speaker, the watchdog that switches the stage off when the link's
 * data stops, the gain from the registers, the stage's switch; off: the reverse. What the amplifier says of itself is read after
 * `settle_ms` (on) or at once (off). */
struct surface_wsa_stage {
    uint8_t switch_word, state, status, errors, interrupts[2], watchdog;
    uint8_t unread;
};
int surface_wsa_output(const struct surface_swr_io *io, uint8_t ids[2], unsigned device, int on, unsigned settle_ms, struct surface_wsa_stage *report);
#ifdef __cplusplus
}
#endif
