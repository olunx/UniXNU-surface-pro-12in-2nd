/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See surface_dp_aux.h. */
#include "surface_dp_aux.h"

enum {
    kSoftReset = 0x10, kPhyControl = 0x14, kStatus = 0x20,
    kControl = 0x230, kData = 0x234, kTransfer = 0x238, kTimeout = 0x23c, kLimits = 0x240, kPhyClear = 0x24c, kPhyStatus = 0x2bc,
    kEnable = 1, kReset = 2,
    kI2c = 1 << 8, kGo = 1 << 9, kNoAddress = 1 << 10, kNoStop = 1 << 11,
};
#define kIndexWrite 0x80000000u
#define kEvery (SURFACE_DP_AUX_DONE | SURFACE_DP_AUX_WRONG_ADDRESS | SURFACE_DP_AUX_TIMEOUT | SURFACE_DP_AUX_REFUSED_OR_LATER | \
                SURFACE_DP_AUX_WRONG_COUNT | SURFACE_DP_AUX_I2C_REFUSED | SURFACE_DP_AUX_I2C_LATER | SURFACE_DP_AUX_FAULT)
#define kAgain (SURFACE_DP_AUX_TIMEOUT | SURFACE_DP_AUX_REFUSED_OR_LATER | SURFACE_DP_AUX_I2C_LATER | SURFACE_DP_AUX_FAULT | SURFACE_DP_AUX_SILENT)

static uint32_t rd(const struct surface_dp_aux_io *io, uint32_t at) { return io->read(io->ctx, at); }
static void wr(const struct surface_dp_aux_io *io, uint32_t at, uint32_t value) { io->write(io->ctx, at, value); }

/* Each status bit has its acknowledge bit one above and its enable bit two above, ten such triples in the word. Only the channel's
 * own bits are acknowledged; every enable bit, ours or not, is written back as found, and none is ever set here. */
#define kEnables 0x24924924u
static void acknowledge(const struct surface_dp_aux_io *io, uint32_t word)
{
    wr(io, kStatus, (word & kEvery) << 1 | (word & kEnables));
}
static void clear_line(const struct surface_dp_aux_io *io)
{
    (void)rd(io, kPhyStatus);
    wr(io, kPhyClear, 0x1f);
    wr(io, kPhyClear, 0x9f);
    wr(io, kPhyClear, 0);
}
static void channel_reset(const struct surface_dp_aux_io *io, struct surface_dp_aux_count *count)
{
    const uint32_t control = rd(io, kControl);
    wr(io, kControl, control | kReset);
    io->wait_us(io->ctx, 1000);
    wr(io, kControl, control & ~(uint32_t)kReset);
    if (count) ++count->resets;
}

void surface_dp_aux_phy_reset(const struct surface_dp_aux_io *io)
{
    wr(io, kPhyControl, 5);                                 /* the PHY and its PLL */
    io->wait_us(io->ctx, 1000);
    wr(io, kPhyControl, 0);
}

void surface_dp_aux_start(const struct surface_dp_aux_io *io)
{
    wr(io, kSoftReset, 1);
    io->wait_us(io->ctx, 1000);
    wr(io, kSoftReset, 0);
    wr(io, kTimeout, 0xffff);
    wr(io, kLimits, 0xffff);
    wr(io, kControl, (rd(io, kControl) & ~(uint32_t)kReset) | kEnable);
}

uint32_t surface_dp_aux_once(const struct surface_dp_aux_io *io, struct surface_dp_aux_count *count, int display_register, int reading,
                             uint32_t address, uint8_t *bytes, uint32_t length)
{
    uint8_t head[4];
    uint32_t n, word = 0, how = 0, flags = kGo;
    const uint32_t out = 4 + (reading ? 0 : length);
    if (!length || length > 16) return SURFACE_DP_AUX_WRONG_COUNT;
    if (count) ++count->requests;

    word = rd(io, kStatus);                                 /* what an earlier request left */
    if (word & kEvery) acknowledge(io, word);

    head[0] = (uint8_t)((address >> 16 & 0x0f) | (reading ? 0x10 : 0));
    head[1] = (uint8_t)(address >> 8);
    head[2] = (uint8_t)address;
    head[3] = (uint8_t)(length - 1);
    for (n = 0; n < out; ++n) wr(io, kData, (uint32_t)(n < 4 ? head[n] : bytes[n - 4]) << 8 | (n ? 0 : kIndexWrite));
    wr(io, kTransfer, 0);
    clear_line(io);
    if (!display_register) flags |= kI2c | kNoAddress | (reading ? 0 : kNoStop);
    wr(io, kTransfer, flags);

    for (n = 0; n < 5000; ++n) {                            /* the controller's own timeout comes first: 100 ms is for a dead one */
        word = rd(io, kStatus);
        how = word & kEvery;
        if (how) break;
        io->wait_us(io->ctx, 20);
    }
    if (how) acknowledge(io, word);
    if (how & SURFACE_DP_AUX_FAULT) clear_line(io);
    if (how != SURFACE_DP_AUX_DONE) {
        if (!how) how = SURFACE_DP_AUX_SILENT;
        if (count) {
            if (how & SURFACE_DP_AUX_SILENT) ++count->silent;
            else if (how & SURFACE_DP_AUX_FAULT) ++count->faults;
            else if (how & SURFACE_DP_AUX_TIMEOUT) ++count->timeouts;
            else if (how & (SURFACE_DP_AUX_REFUSED_OR_LATER | SURFACE_DP_AUX_I2C_LATER)) ++count->deferred;
            else ++count->refused;
        }
        if (how & (SURFACE_DP_AUX_TIMEOUT | SURFACE_DP_AUX_FAULT | SURFACE_DP_AUX_SILENT)) channel_reset(io, count);
        return how & ~(uint32_t)SURFACE_DP_AUX_DONE ? how & ~(uint32_t)SURFACE_DP_AUX_DONE : how;
    }
    if (reading) {
        wr(io, kTransfer, rd(io, kTransfer) & ~(uint32_t)kGo);
        wr(io, kData, kIndexWrite | 1);
        (void)rd(io, kData);                                /* the answer's first byte: its kind, already in the status */
        for (n = 0; n < length; ++n) {
            word = rd(io, kData);
            if ((word >> 16 & 0xff) != n) {
                if (count) ++count->short_answers;
                return SURFACE_DP_AUX_SHORT;
            }
            bytes[n] = (uint8_t)(word >> 8);
        }
    }
    if (count) ++count->done;
    return 0;
}

uint32_t surface_dp_aux(const struct surface_dp_aux_io *io, struct surface_dp_aux_count *count, int display_register, int reading,
                        uint32_t address, uint8_t *bytes, uint32_t length, unsigned tries)
{
    uint32_t how = SURFACE_DP_AUX_SILENT;
    unsigned n;
    for (n = 0; n < tries; ++n) {
        how = surface_dp_aux_once(io, count, display_register, reading, address, bytes, length);
        if (!how || !(how & (kAgain | SURFACE_DP_AUX_SHORT))) return how;
        io->wait_us(io->ctx, 600);
    }
    return how;
}

uint32_t surface_dp_aux_identity(const struct surface_dp_aux_io *io, struct surface_dp_aux_count *count, unsigned block, uint8_t out[128])
{
    unsigned piece;
    if (block > 1) return SURFACE_DP_AUX_WRONG_ADDRESS;
    for (piece = 0; piece < 8; ++piece) {
        uint8_t from = (uint8_t)(block * 128 + piece * 16);
        uint32_t how = surface_dp_aux(io, count, 0, 0, 0x50, &from, 1, 8);
        if (!how) how = surface_dp_aux(io, count, 0, 1, 0x50, out + piece * 16, 16, 8);
        if (how) return how;
    }
    return 0;
}
