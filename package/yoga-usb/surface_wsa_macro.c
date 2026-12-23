/* SPDX-License-Identifier: GPL-2.0-only */
#include "surface_wsa_macro.h"
#include "SurfaceWsaMacroTables.h"

static unsigned place(uint32_t mask) { unsigned n = 0; while (!(mask >> n & 1u)) ++n; return n; }

struct run { const struct surface_macro_io *io; struct surface_macro_state *s; };

static void change(struct run *r, uint32_t reg, uint32_t mask, uint32_t value)
{
    struct surface_macro_state *s = r->s;
    const uint32_t now = r->io->read(r->io->ctx, reg), wanted = (now & ~mask) | (value << place(mask) & mask);
    unsigned i = 0;
    while (i < s->kept && s->reg[i] != reg) ++i;
    if (i == s->kept && s->kept < SURFACE_MACRO_KEPT) { s->reg[i] = (uint16_t)reg; s->was[i] = now; ++s->kept; }
    r->io->write(r->io->ctx, reg, wanted);
    ++s->changes;
    const uint32_t back = r->io->read(r->io->ctx, reg);
    if (back != wanted && !s->differ++) { s->first_differ = (uint16_t)reg; s->first_value = back; s->first_wanted = wanted; }
}

void surface_macro_speakers_on(const struct surface_macro_io *io, struct surface_macro_state *state)
{
    struct run r = {io, state};
    for (unsigned i = 0; i < sizeof *state; ++i) ((uint8_t *)state)[i] = 0;
    state->input_was[0] = io->read(io->ctx, CDC_WSA_RX_INP_MUX_RX_INT0_CFG0);
    state->input_was[1] = io->read(io->ctx, CDC_WSA_RX_INP_MUX_RX_INT1_CFG0);
    /* wsa_macro_component_probe: the speakers' rate, and speaker mode 1 (wsa_macro_set_spkr_mode). */
    for (unsigned n = 0; n < 2; ++n)
        change(&r, CDC_WSA_RX0_RX_PATH_CFG1 + n * WSA_MACRO_RX_PATH_OFFSET, CDC_WSA_RX_PATH_SPKR_RATE_MASK, CDC_WSA_RX_PATH_SPKR_RATE_FS_2P4_3P072 >> 3);
    change(&r, CDC_WSA_COMPANDER0_CTL3, 0x80, 0);
    change(&r, CDC_2_5_WSA_COMPANDER1_CTL3, 0x80, 0);
    change(&r, CDC_WSA_COMPANDER0_CTL7, 0x01, 0);
    change(&r, CDC_2_5_WSA_COMPANDER1_CTL7, 0x01, 0);
    change(&r, CDC_WSA_BOOST0_BOOST_CTL, 0x7c, 0x44 >> 2);
    change(&r, CDC_WSA_BOOST1_BOOST_CTL, 0x7c, 0x44 >> 2);
    /* Each path takes its first input from its own channel: the left speaker's from channel 0, the right one's from channel 1. */
    change(&r, CDC_WSA_RX_INP_MUX_RX_INT0_CFG0, SURFACE_WSA_INPUT0_MASK_2_5, SURFACE_WSA_INPUT_RX0);
    change(&r, CDC_WSA_RX_INP_MUX_RX_INT1_CFG0, SURFACE_WSA_INPUT0_MASK_2_5, SURFACE_WSA_INPUT_RX1);
    for (unsigned n = 0; n < 2; ++n) {
        const uint32_t path = CDC_WSA_RX0_RX_PATH_CTL + n * WSA_MACRO_RX_PATH_OFFSET, off = n * WSA_MACRO_RX_PATH_OFFSET;
        change(&r, path, WSA_MACRO_FS_RATE_MASK, SURFACE_WSA_RATE_48K);                                /* hw_params */
        change(&r, CDC_WSA_RX0_RX_PATH_CFG3 + off, CDC_WSA_RX_DC_DCOEFF_MASK, 3);                       /* before the path is powered */
        change(&r, path, CDC_WSA_RX_PATH_PGA_MUTE_EN_MASK, 1);
        change(&r, CDC_WSA_RX0_RX_PATH_SEC3 + off, CDC_WSA_RX_PATH_HD2_ALPHA_MASK, 0x10 >> 2);
        change(&r, CDC_WSA_RX0_RX_PATH_SEC3 + off, CDC_WSA_RX_PATH_HD2_SCALE_MASK, 1);
        change(&r, CDC_WSA_RX0_RX_PATH_CFG0 + off, CDC_WSA_RX_PATH_HD2_EN_MASK, 1);
        change(&r, CDC_WSA_RX0_RX_PATH_DSMDEM_CTL + off, CDC_WSA_RX_DSMDEM_CLK_EN_MASK, 1);
        change(&r, path, CDC_WSA_RX_PATH_CLK_EN_MASK, 1);                                              /* the path's clock */
        change(&r, CDC_WSA_RX0_RX_PATH_CFG1 + off, CDC_WSA_RX_PATH_SMART_BST_EN_MASK, 1);              /* the boost stage */
        change(&r, n ? CDC_WSA_BOOST1_BOOST_PATH_CTL : CDC_WSA_BOOST0_BOOST_PATH_CTL, CDC_WSA_BOOST_PATH_CLK_EN_MASK, 1);
        if (io->read(io->ctx, CDC_WSA_RX0_RX_PATH_MIX_CTL + off) & 0x10) change(&r, CDC_WSA_RX0_RX_PATH_MIX_CTL + off, 0x10, 0);
        change(&r, path, CDC_WSA_RX_PATH_PGA_MUTE_EN_MASK, 0);                                         /* the mute off */
        state->path[n] = io->read(io->ctx, path);
        state->volume[n] = io->read(io->ctx, CDC_WSA_RX0_RX_VOL_CTL + off);
    }
}

void surface_macro_put_back(const struct surface_macro_io *io, const struct surface_macro_state *state)
{
    for (unsigned i = state->kept; i--;) io->write(io->ctx, state->reg[i], state->was[i]);
}
