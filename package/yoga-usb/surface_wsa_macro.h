/* SPDX-License-Identifier: GPL-2.0-only */
#pragma once
/* The speaker part of the audio block ("WSA macro", 0x06c90000): the path from its two input channels to the SoundWire link, switched
 * on for two speakers at 48 kHz in the order Linux's sound/soc/codecs/lpass-wsa-macro.c does it for a playback (the settings of its
 * probe, each path's first input, its rate, what wsa_macro_enable_prim_interpolator, the path's clock and wsa_macro_spk_boost_event
 * do, then the mute taken off), each word read back, and put back as it was found. No compander, no soft clip, no sensing.
 * The registers are for blocks of version 2.5 and later, which this chip's is taken to be; what the two input words said before is
 * in the report so that a wrong guess shows.
 * The constants are that file's (SurfaceWsaMacroTables.h, generated); so this file carries its licence.
 * cc -Ipackage/yoga-usb tests/surface-wsa-macro.c package/yoga-usb/surface_wsa_macro.c */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct surface_macro_io {
    void *ctx;
    uint32_t (*read)(void *ctx, uint32_t reg);
    void (*write)(void *ctx, uint32_t reg, uint32_t value);
};
enum { SURFACE_MACRO_KEPT = 40 };
struct surface_macro_state {
    uint16_t reg[SURFACE_MACRO_KEPT];   /* every register changed, in the order of the first change, and what it said before */
    uint32_t was[SURFACE_MACRO_KEPT];
    unsigned kept;
    unsigned changes, differ;           /* words written; how many read back otherwise */
    uint16_t first_differ;
    uint32_t first_value, first_wanted;
    uint32_t input_was[2];              /* the two paths' input words as found */
    uint32_t path[2], volume[2];        /* each path's control word and volume afterwards */
};
void surface_macro_speakers_on(const struct surface_macro_io *io, struct surface_macro_state *state);
/* Every changed register back to what it said, the last changed first. */
void surface_macro_put_back(const struct surface_macro_io *io, const struct surface_macro_state *state);
#ifdef __cplusplus
}
#endif
