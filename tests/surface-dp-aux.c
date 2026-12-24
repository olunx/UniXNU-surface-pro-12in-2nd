/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-dp-aux.c package/yoga-usb/surface_dp_aux.c */
/* surface_dp_aux.c against a model of the controller with a display behind it: register reads and writes, the identity over I2C in
 * sixteen-byte pieces, "later" and timeouts answered by trying again, a fault on the line, a controller that says nothing, a short
 * answer, a refusal; what an earlier request left in the status word; the interrupt enables left as found. */
#include "surface_dp_aux.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct {
    uint32_t status, enables, control, transfer, timeout, limits, soft, phy;
    uint8_t out[20], in[20];
    uint32_t out_n, in_n, in_at;
    int in_first;
    uint8_t dpcd[0x300], edid[256];
    uint32_t edid_at;
    /* what to do with the next requests */
    unsigned later, timeouts, faults, silent, shorten, refuse;
    /* what was seen */
    unsigned transfers, stale, bad_flags, line_clears, resets, waited_us, wrong_clear, i2c_writes, i2c_reads;
    uint32_t clear_step;
} m;

static void go(uint32_t flags)
{
    const int reading = m.out[0] >> 4 & 1;
    const uint32_t address = (uint32_t)(m.out[0] & 15) << 16 | (uint32_t)m.out[1] << 8 | m.out[2], length = (uint32_t)m.out[3] + 1;
    const int i2c = flags >> 8 & 1;
    ++m.transfers;
    if (m.status & 0x09249249u & ~1u) ++m.stale;            /* a request while the last one's status is still there */
    if (m.clear_step != 3) ++m.wrong_clear;                 /* the line's interrupts are cleared before every request */
    m.clear_step = 0;
    m.in_n = 0;
    if (m.silent) { --m.silent; return; }
    if (m.timeouts) { --m.timeouts; m.status |= SURFACE_DP_AUX_TIMEOUT; return; }
    if (m.faults) { --m.faults; m.status |= SURFACE_DP_AUX_FAULT; return; }
    if (m.later) { --m.later; m.status |= i2c ? SURFACE_DP_AUX_DONE | SURFACE_DP_AUX_I2C_LATER : SURFACE_DP_AUX_REFUSED_OR_LATER; return; }
    if (m.refuse) { --m.refuse; m.status |= i2c ? SURFACE_DP_AUX_DONE | SURFACE_DP_AUX_I2C_REFUSED : SURFACE_DP_AUX_WRONG_ADDRESS; return; }
    if (!i2c) {
        if (flags & ~(1u << 9)) ++m.bad_flags;
        assert(address + length <= sizeof(m.dpcd));
        if (reading) { memcpy(m.in, m.dpcd + address, length); m.in_n = length; }
        else { assert(m.out_n == 4 + length); memcpy(m.dpcd + address, m.out + 4, length); }
    } else {
        assert(address == 0x50);
        if (reading) {
            if (flags != (1u << 8 | 1u << 9 | 1u << 10)) ++m.bad_flags;          /* I2C, go, no address of its own; it ends with a stop */
            for (uint32_t n = 0; n < length; ++n) m.in[n] = m.edid[(m.edid_at + n) % 256];
            m.edid_at += length;
            m.in_n = length;
            ++m.i2c_reads;
        } else {
            if (flags != (1u << 8 | 1u << 9 | 1u << 10 | 1u << 11)) ++m.bad_flags;  /* and no stop: the read follows */
            assert(length == 1 && m.out_n == 5);
            m.edid_at = m.out[4];
            ++m.i2c_writes;
        }
    }
    if (m.shorten && m.in_n) { --m.shorten; m.in_n -= 3; }
    m.status |= SURFACE_DP_AUX_DONE;
}
static uint32_t rd(void *c, uint32_t at)
{
    (void)c;
    switch (at) {
    case 0x20: return m.status | m.enables;
    case 0x230: return m.control;
    case 0x238: return m.transfer;
    case 0x2bc: return 0;
    case 0x234:
        if (m.in_first) { m.in_first = 0; return 0; }
        if (m.in_at < m.in_n) { const uint32_t n = m.in_at++; return n << 16 | (uint32_t)m.in[n] << 8; }
        return 0xffu << 16;
    }
    assert(!"a register the model does not have was read");
    return 0;
}
static void wr(void *c, uint32_t at, uint32_t v)
{
    (void)c;
    switch (at) {
    case 0x10: m.soft = v; return;
    case 0x14: m.phy = v; return;
    case 0x20: m.status &= ~(v >> 1 & 0x09249249u); m.enables = v & 0x24924924u; return;
    case 0x230: if ((m.control & 2) && !(v & 2)) ++m.resets; m.control = v; return;
    case 0x23c: m.timeout = v; return;
    case 0x240: m.limits = v; return;
    case 0x24c: m.clear_step = v == 0x1f ? 1 : (v == 0x9f && m.clear_step == 1) || (v == 0 && m.clear_step == 2) ? m.clear_step + 1 : 9;
        if (m.clear_step == 3) ++m.line_clears;
        return;
    case 0x234:
        if (v & 0x80000000u) {
            if (v & 1) { m.in_at = 0; m.in_first = 1; return; }
            m.out_n = 0;
        }
        assert(m.out_n < sizeof(m.out));
        m.out[m.out_n++] = (uint8_t)(v >> 8);
        return;
    case 0x238: m.transfer = v; if (v & 1u << 9) go(v); return;
    }
    assert(!"a register the model does not have was written");
}
static void wait(void *c, uint32_t us) { (void)c; m.waited_us += us; }
static const struct surface_dp_aux_io io = {0, rd, wr, wait};

int main(void)
{
    struct surface_dp_aux_count n = {0};
    uint8_t b[16], id[128];
    for (unsigned k = 0; k < 256; ++k) m.edid[k] = (uint8_t)(k * 7 + 3);
    for (unsigned k = 0; k < 16; ++k) m.dpcd[k] = (uint8_t)(0x14 + k);
    m.enables = 1u << 5 | 1u << 2;                          /* somebody's enables: to be left alone */
    m.control = 0;

    surface_dp_aux_phy_reset(&io);
    assert(m.phy == 0);
    surface_dp_aux_start(&io);
    assert(m.soft == 0 && m.timeout == 0xffff && m.limits == 0xffff && m.control == 1);

    assert(surface_dp_aux(&io, &n, 1, 1, 0, b, 16, 8) == 0 && !memcmp(b, m.dpcd, 16) && n.requests == 1 && n.done == 1);
    b[0] = 0x0a; b[1] = 0x84;                               /* a write: the link's rate and lane count */
    assert(surface_dp_aux(&io, &n, 1, 0, 0x100, b, 2, 8) == 0 && m.dpcd[0x100] == 0x0a && m.dpcd[0x101] == 0x84);
    assert(surface_dp_aux(&io, &n, 1, 1, 0x202, b, 3, 8) == 0);
    assert(m.status == 0 && m.enables == (1u << 5 | 1u << 2) && !m.stale && !m.bad_flags && !m.wrong_clear);

    assert(surface_dp_aux_identity(&io, &n, 0, id) == 0 && !memcmp(id, m.edid, 128) && m.i2c_writes == 8 && m.i2c_reads == 8);
    assert(surface_dp_aux_identity(&io, &n, 1, id) == 0 && !memcmp(id, m.edid + 128, 128) && !m.bad_flags);
    assert(surface_dp_aux_identity(&io, &n, 2, id) == SURFACE_DP_AUX_WRONG_ADDRESS);

    m.later = 3;                                            /* "later" three times, then the answer */
    assert(surface_dp_aux(&io, &n, 1, 1, 0, b, 16, 8) == 0 && n.deferred == 3 && m.waited_us >= 3 * 600);
    m.later = 2;                                            /* the same on I2C, in the middle of the identity */
    assert(surface_dp_aux_identity(&io, &n, 0, id) == 0 && !memcmp(id, m.edid, 128) && n.deferred == 5);
    m.timeouts = 2;                                         /* nobody answers twice: the channel is reset each time */
    {
        const unsigned resets = m.resets;
        assert(surface_dp_aux(&io, &n, 1, 1, 0, b, 1, 8) == 0 && n.timeouts == 2 && m.resets == resets + 2 && n.resets == 2);
    }
    m.timeouts = 9;                                         /* nobody ever answers */
    assert(surface_dp_aux(&io, &n, 1, 1, 0, b, 1, 4) == SURFACE_DP_AUX_TIMEOUT && m.timeouts == 5);
    m.timeouts = 0;
    m.faults = 1;                                           /* a malformed answer: the line's interrupts are cleared again, and it is tried again */
    {
        const unsigned clears = m.line_clears;
        assert(surface_dp_aux(&io, &n, 1, 1, 0, b, 1, 8) == 0 && n.faults == 1 && m.line_clears == clears + 3);
    }
    m.silent = 1;                                           /* the controller says nothing: 100 ms, then again */
    {
        const unsigned waited = m.waited_us;
        assert(surface_dp_aux(&io, &n, 1, 1, 0, b, 1, 8) == 0 && n.silent == 1 && m.waited_us - waited >= 100000);
    }
    m.shorten = 1;                                          /* fewer bytes than asked for: again */
    assert(surface_dp_aux(&io, &n, 1, 1, 0, b, 16, 8) == 0 && n.short_answers == 1 && !memcmp(b, m.dpcd, 16));
    m.refuse = 1;                                           /* refused: not tried again */
    {
        const unsigned requests = n.requests;
        assert(surface_dp_aux(&io, &n, 1, 1, 0, b, 1, 8) == SURFACE_DP_AUX_WRONG_ADDRESS && n.requests == requests + 1 && n.refused == 1);
    }
    m.refuse = 1;                                           /* no such I2C device */
    assert(surface_dp_aux_identity(&io, &n, 0, id) == SURFACE_DP_AUX_I2C_REFUSED);
    m.status = SURFACE_DP_AUX_TIMEOUT;                      /* left over from somebody else: acknowledged first, not taken for the answer */
    assert(surface_dp_aux(&io, &n, 1, 1, 0, b, 16, 1) == 0 && !m.stale && m.status == 0);
    assert(surface_dp_aux(&io, &n, 1, 1, 0, b, 0, 1) == SURFACE_DP_AUX_WRONG_COUNT && surface_dp_aux(&io, &n, 1, 1, 0, b, 17, 1) == SURFACE_DP_AUX_WRONG_COUNT);
    assert(m.enables == (1u << 5 | 1u << 2) && !m.bad_flags && !m.wrong_clear && !m.stale);
    puts("PASS: side channel: registers read and written, the identity in pieces, later, timeouts, a fault, silence, a short answer, refusals, a stale status, enables untouched");
    return 0;
}
