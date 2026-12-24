/* SPDX-License-Identifier: GPL-2.0-only */
#include "surface_wsa884x.h"
#include "SurfaceWsa884xTables.h"

static unsigned place(unsigned mask) { unsigned n = 0; while (!(mask >> n & 1u)) ++n; return n; }

struct setup {
    const struct surface_swr_io *io;
    uint8_t *ids;
    unsigned device;
    struct surface_wsa_report *report;
};

/* One setting and what the amplifier says of it afterwards. */
static int set(struct setup *s, unsigned reg, uint8_t value)
{
    uint8_t back = 0;
    if (surface_swr_write(s->io, &s->ids[1], s->device, reg, value)) return SURFACE_WSA_FULL;
    ++s->report->settings;
    if (surface_swr_read(s->io, &s->ids[0], s->device, reg, &back)) { ++s->report->unread; return 0; }
    if (back != value && !s->report->differ++) { s->report->first_differ = (uint16_t)reg; s->report->first_value = back; s->report->first_wanted = value; }
    return 0;
}

static int change(struct setup *s, unsigned reg, unsigned mask, unsigned value)
{
    uint8_t now = 0;
    if (surface_swr_read(s->io, &s->ids[0], s->device, reg, &now)) return SURFACE_WSA_NO_ANSWER;
    return set(s, reg, (uint8_t)((now & ~mask) | (value << place(mask) & mask)));
}

int surface_wsa_setup(const struct surface_swr_io *io, uint8_t ids[2], unsigned device, struct surface_wsa_report *report)
{
    struct setup s = {io, ids, device, report};
    uint8_t kind = 0;
    int r;
    for (unsigned i = 0; i < sizeof *report; ++i) ((uint8_t *)report)[i] = 0;
    if (surface_swr_read(io, &ids[0], device, WSA884X_OTP_REG_0, &kind)) return SURFACE_WSA_NO_ANSWER;
    report->kind = kind & WSA884X_OTP_REG_0_ID_MASK;
    for (unsigned i = 0; i < sizeof surface_wsa_init / sizeof surface_wsa_init[0]; ++i)
        if ((r = set(&s, surface_wsa_init[i].reg, surface_wsa_init[i].value))) return r;
    /* The output stage's word: speaker mode's clamp, and the auxiliary gain by the kind of amplifier. */
    const unsigned aux = report->kind == WSA884X_OTP_ID_WSA8845H ? WSA884X_ANA_WO_CTL_0_PA_AUX_18_DB : WSA884X_ANA_WO_CTL_0_PA_AUX_0_DB;
    if ((r = set(&s, WSA884X_ANA_WO_CTL_0, (uint8_t)(0xc | WSA884X_ANA_WO_CTL_0_DAC_CM_CLAMP_EN_MODE_SPEAKER << place(WSA884X_ANA_WO_CTL_0_DAC_CM_CLAMP_EN_MASK) |
                                                      aux << place(WSA884X_ANA_WO_CTL_0_PA_AUX_GAIN_MASK))))) return r;
    /* A speaker's gains (wsa884x_set_gain_parameters), no compander data on the link yet: the gain comes from the registers. */
    if ((r = change(&s, WSA884X_ISENSE2, WSA884X_ISENSE2_ISENSE_GAIN_CTL_MASK, WSA884X_ISENSE_12_DB))) return r;
    if ((r = change(&s, WSA884X_VSENSE1, WSA884X_VSENSE1_GAIN_VSENSE_FE_MASK, WSA884X_VSENSE_M24_DB))) return r;
    if ((r = change(&s, WSA884X_GAIN_RAMPING_MIN, WSA884X_GAIN_RAMPING_MIN_MIN_GAIN_MASK, WSA884X_G_0_DB))) return r;
    if ((r = change(&s, WSA884X_DRE_CTL_1, WSA884X_DRE_CTL_1_CSR_GAIN_EN_MASK, 1))) return r;
    (void)surface_swr_read(io, &ids[0], device, WSA884X_PA_FSM_EN, &report->output);
    (void)surface_swr_read(io, &ids[0], device, WSA884X_PA_FSM_STA1, &report->state);
    return SURFACE_WSA_OK;
}

/* The output stage's own gain (DRE_CTL_1, bits 5:1): 0 is 21 dB, every step 1.5 dB less. Round 86: the machine heard itself (boot of
 * 2026-12-24, build bd6694d): with nothing playing, each stage coming on at its 18 dB gives a click larger than the test tone. So a
 * stage comes on and goes off at -9 dB, and is taken to its gain and back in steps of 3 dB. */
#define GAIN_FIELD 0x3eu
#define GAIN_LOW 20u
#define GAIN_USUAL 2u
static int slide(struct setup *s, unsigned word, unsigned from, unsigned to)
{
    for (unsigned at = from; at != to;) {
        at = at < to ? (to - at < 2 ? to : at + 2) : (at - to < 2 ? to : at - 2);
        if (surface_swr_write(s->io, &s->ids[1], s->device, WSA884X_DRE_CTL_1, (uint8_t)((word & ~GAIN_FIELD) | at << 1))) return SURFACE_WSA_FULL;
        s->io->sleep(s->io->ctx, 1);
    }
    return change(s, WSA884X_DRE_CTL_1, GAIN_FIELD, to);        /* once more, read back */
}

int surface_wsa_output(const struct surface_swr_io *io, uint8_t ids[2], unsigned device, int on, unsigned settle_ms, struct surface_wsa_stage *report)
{
    struct surface_wsa_report unused;
    struct setup s = {io, ids, device, &unused};
    int r;
    for (unsigned i = 0; i < sizeof unused; ++i) ((uint8_t *)&unused)[i] = 0;
    for (unsigned i = 0; i < sizeof *report; ++i) ((uint8_t *)report)[i] = 0;
    uint8_t gain = 0;
    if (surface_swr_read(io, &ids[0], device, WSA884X_DRE_CTL_1, &gain)) return SURFACE_WSA_NO_ANSWER;
    const unsigned usual = (gain & GAIN_FIELD) >> 1 < GAIN_LOW ? (gain & GAIN_FIELD) >> 1 : GAIN_USUAL, word = gain | 1u;
    if (on) {
        if ((r = change(&s, WSA884X_DRE_CTL_0, WSA884X_DRE_CTL_0_PROG_DELAY_MASK, 0xf))) return r;
        if ((r = change(&s, WSA884X_CURRENT_LIMIT, WSA884X_CURRENT_LIMIT_CURRENT_LIMIT_OVRD_EN_MASK, 1))) return r;
        if ((r = change(&s, WSA884X_CURRENT_LIMIT, WSA884X_CURRENT_LIMIT_CURRENT_LIMIT_MASK, 0x15))) return r;
        if ((r = change(&s, WSA884X_PDM_WD_CTL, WSA884X_PDM_WD_CTL_PDM_WD_EN_MASK, 1))) return r;
        if ((r = change(&s, WSA884X_DRE_CTL_1, WSA884X_DRE_CTL_1_CSR_GAIN_EN_MASK, 1))) return r;
        if ((r = change(&s, WSA884X_DRE_CTL_1, GAIN_FIELD, GAIN_LOW))) return r;
        if ((r = change(&s, WSA884X_PA_FSM_EN, WSA884X_PA_FSM_EN_GLOBAL_PA_EN_MASK, 1))) { (void)change(&s, WSA884X_DRE_CTL_1, GAIN_FIELD, usual); return r; }
        io->sleep(io->ctx, settle_ms < 20 ? 20 : settle_ms);
        if ((r = slide(&s, word, GAIN_LOW, usual))) return r;
    } else {
        (void)slide(&s, word, usual, GAIN_LOW);             /* whatever comes of it, the stage goes off */
        if ((r = change(&s, WSA884X_DRE_CTL_1, WSA884X_DRE_CTL_1_CSR_GAIN_EN_MASK, 0))) return r;
        if ((r = change(&s, WSA884X_PA_FSM_EN, WSA884X_PA_FSM_EN_GLOBAL_PA_EN_MASK, 0))) return r;
        if ((r = change(&s, WSA884X_DRE_CTL_1, GAIN_FIELD, usual))) return r;
        if ((r = change(&s, WSA884X_PDM_WD_CTL, WSA884X_PDM_WD_CTL_PDM_WD_EN_MASK, 0))) return r;
    }
    const struct { unsigned reg; uint8_t *to; } words[] = {{WSA884X_PA_FSM_EN, &report->switch_word}, {WSA884X_PA_FSM_STA1, &report->state},
        {WSA884X_PA_STATUS0, &report->status}, {WSA884X_PA_FSM_ERR_COND0, &report->errors}, {WSA884X_INTR_STATUS0, &report->interrupts[0]},
        {WSA884X_INTR_STATUS1, &report->interrupts[1]}, {WSA884X_PDM_WD_CTL, &report->watchdog}};
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i) report->unread += surface_swr_read(io, &ids[0], device, words[i].reg, words[i].to) != 0;
    return SURFACE_WSA_OK;
}
