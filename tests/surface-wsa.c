/* SPDX-License-Identifier: GPL-2.0-only */
/* cc -Ipackage/yoga-usb tests/surface-wsa.c package/yoga-usb/surface_wsa884x.c package/yoga-usb/surface_swr.c: the amplifier's set-up
 * after its reset, on a model of the link's master with one amplifier behind it. */
#include "surface_wsa884x.h"
#include "SurfaceWsa884xTables.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t amp[0x10000], answer, gainAtSwitch; static unsigned slid;
static uint32_t pending, lastRead, writes, full, silent, stuck;      /* stuck: a register that keeps its own value */
static uint32_t rd(void *c, uint32_t at)
{
    (void)c;
    if (at == 0x000) return 0x03010000;
    if (at == 0x100) return 0x164040cb;                               /* the machine's word: room for 16 write commands */
    if (at == 0x5050) return (pending ? 1u << 16 : 0) | (full ? 16u << 8 : 0);
    if (at == 0x5040) { assert(pending); pending = 0; return answer | (lastRead >> 16 & 0xf) << 8; }
    return 0;
}
static void wr(void *c, uint32_t at, uint32_t v)
{
    (void)c;
    const unsigned device = v >> 20 & 0xf, reg = v & 0xffff;
    if (at == 0x5020) { assert(device == 2 && !full); ++writes; if (reg == WSA884X_PA_FSM_EN) { gainAtSwitch = amp[WSA884X_DRE_CTL_1] >> 1 & 0x1f; slid = 0; } if (reg == WSA884X_DRE_CTL_1) ++slid; if (reg != stuck) amp[reg] = (uint8_t)(v >> 24); }
    if (at == 0x5024) { assert(device == 2 && v >> 24 == 1); lastRead = v; if (!silent) { answer = amp[reg]; pending = 1; } }
}
static void nap(void *c, uint32_t ms) { (void)c; (void)ms; }
int main(void)
{
    const struct surface_swr_io io = {0, rd, wr, nap};
    struct surface_wsa_report r;
    uint8_t ids[2] = {0, 0};
    const unsigned listed = sizeof surface_wsa_init / sizeof surface_wsa_init[0];
    assert(listed == 49 && surface_wsa_init[0].reg == 0x3004 && surface_wsa_init[0].value == 0x66 && surface_wsa_init[listed - 1].reg == 0x38a8);
    amp[WSA884X_OTP_REG_0] = 0x35; amp[WSA884X_ISENSE2] = 0xc7; amp[WSA884X_VSENSE1] = 0x03; amp[WSA884X_GAIN_RAMPING_MIN] = 0xe0; amp[WSA884X_DRE_CTL_1] = 0x3e;
    amp[WSA884X_PA_FSM_STA1] = 0x40;
    assert(surface_wsa_setup(&io, ids, 2, &r) == SURFACE_WSA_OK && r.kind == 5 && r.settings == listed + 5 && !r.differ && !r.unread && writes == listed + 5);
    for (unsigned i = 0; i < listed; ++i) assert(amp[surface_wsa_init[i].reg] == surface_wsa_init[i].value);
    assert(amp[WSA884X_ANA_WO_CTL_0] == 0x1d && amp[WSA884X_ISENSE2] == 0x27 && amp[WSA884X_VSENSE1] == 0x83 && amp[WSA884X_GAIN_RAMPING_MIN] == 0xee);
    assert(amp[WSA884X_DRE_CTL_1] == 0x3f && r.output == 0 && r.state == 0x40 && !amp[WSA884X_PA_FSM_EN]);   /* the output stage is not switched on */
    amp[WSA884X_OTP_REG_0] = 0x0c;                                    /* the kind with haptics: the other auxiliary gain */
    assert(surface_wsa_setup(&io, ids, 2, &r) == SURFACE_WSA_OK && r.kind == 0xc && amp[WSA884X_ANA_WO_CTL_0] == 0x2d);
    stuck = 0x300b; amp[0x300b] = 0x11; amp[WSA884X_OTP_REG_0] = 5;   /* one register keeps its own value: said, and the rest goes on */
    assert(surface_wsa_setup(&io, ids, 2, &r) == SURFACE_WSA_OK && r.differ == 1 && r.first_differ == 0x300b && r.first_value == 0x11 && r.first_wanted == 0xd1);
    /* The output stage on: a speaker's delay and current limit, the watchdog, the gain from the registers, the switch; and off. */
    struct surface_wsa_stage o;
    stuck = 0; amp[WSA884X_DRE_CTL_1] = 0x05; amp[WSA884X_DRE_CTL_0] = 0x05; amp[WSA884X_CURRENT_LIMIT] = 0x02; amp[WSA884X_PDM_WD_CTL] = 0x10; amp[WSA884X_PA_STATUS0] = 0x80; amp[WSA884X_INTR_STATUS1] = 0x04;
    assert(surface_wsa_output(&io, ids, 2, 1, 50, &o) == SURFACE_WSA_OK && amp[WSA884X_DRE_CTL_0] == 0xf5 && amp[WSA884X_CURRENT_LIMIT] == (0x80 | 0x15 << 2 | 0x02));
    assert((amp[WSA884X_PDM_WD_CTL] & 0x11) == 0x11 && (amp[WSA884X_DRE_CTL_1] & 1) && (amp[WSA884X_PA_FSM_EN] & 1) && o.switch_word == amp[WSA884X_PA_FSM_EN]);
    assert(o.state == 0x40 && o.status == 0x80 && o.interrupts[1] == 0x04 && o.watchdog == amp[WSA884X_PDM_WD_CTL] && !o.unread);
    assert(gainAtSwitch == 20 && slid == 10 && amp[WSA884X_DRE_CTL_1] == 0x05);        /* on at -9 dB, then nine steps up to 18 dB */
    assert(surface_wsa_output(&io, ids, 2, 0, 0, &o) == SURFACE_WSA_OK && !(amp[WSA884X_PA_FSM_EN] & 1) && !(amp[WSA884X_DRE_CTL_1] & 1) && amp[WSA884X_PDM_WD_CTL] == 0x10 && !o.switch_word);
    assert(gainAtSwitch == 20 && amp[WSA884X_DRE_CTL_1] == 0x04);                      /* off at -9 dB, the gain as it was for the next time */
    stuck = 0; silent = 1; writes = 0;                                /* nobody answers: nothing is written */
    assert(surface_wsa_setup(&io, ids, 2, &r) == SURFACE_WSA_NO_ANSWER && !writes);
    silent = 0; full = 1;                                             /* the master's queue stays full */
    assert(surface_wsa_setup(&io, ids, 2, &r) == SURFACE_WSA_FULL && !writes && !r.settings);
    assert(surface_wsa_output(&io, ids, 2, 1, 0, &o) == SURFACE_WSA_FULL);
    full = 0; amp[WSA884X_DRE_CTL_1] = 0x29;                          /* left at the low gain by something that broke off: the usual one */
    assert(surface_wsa_output(&io, ids, 2, 1, 0, &o) == SURFACE_WSA_OK && amp[WSA884X_DRE_CTL_1] == 0x05);
    puts("PASS: amplifier set-up: the list and five words written and read back, both kinds, a register that differs, the output stage on and off, nobody there, a full queue");
    return 0;
}
