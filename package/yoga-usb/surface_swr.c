/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_swr.h"

enum {
    kVersion = 0x000, kComponent = 0x004, kReset = 0x008, kOldState = 0x014, kOwner = 0x018, kParameters = 0x100, kFlush = 0x308,
    kCommands = 0x314, kEnumerate = 0x500, kIdentity = 0x530, kFrame = 0x101c, kMaster = 0x1048, kDevices = 0x1090, kInterruptsClear = 0x5008,
    kWriteCommand = 0x5020, kReadCommand = 0x5024, kReadData = 0x5040, kFifo = 0x5050, kClock = 0x5060, kLink = 0x5064, kBank = 0x104c,
    kEnable = 1u << 0, kPulse = 1u << 1,
    kRows50Columns16 = 1u << 3 | 7u,                        /* row index 1 (50 rows), column index 7 (16 columns): the default shape */
    kNoPings = 0x1fu << 17, kRetries = 7u, kGoOnWhenIgnored = 1u << 31,
    kThisSide = 1,                                          /* the execution environment Linux uses for the processor */
};

int surface_swr_look(const struct surface_swr_io *io, struct surface_swr_found *found)
{
    for (unsigned i = 0; i < sizeof *found; ++i) ((uint8_t *)found)[i] = 0;
    found->version = io->read(io->ctx, kVersion);
    found->parameters = io->read(io->ctx, kParameters);
    if (found->version >> 24 < 2 || found->version == 0xffffffffu) return SURFACE_SWR_OLD;
    io->write(io->ctx, kReset, 1);                          /* clears itself; what an earlier owner left is gone */
    io->sleep(io->ctx, 1);
    io->write(io->ctx, kFrame, kRows50Columns16);
    io->write(io->ctx, kEnumerate, 1);
    io->write(io->ctx, kMaster, io->read(io->ctx, kMaster) | kNoPings);
    io->write(io->ctx, kOwner, kThisSide);
    io->write(io->ctx, kClock, 1);
    io->write(io->ctx, kCommands, kRetries | kGoOnWhenIgnored);
    io->write(io->ctx, kComponent, kEnable);
    io->write(io->ctx, kComponent, kPulse);
    io->write(io->ctx, kInterruptsClear, 0xffffffffu);      /* its interrupts stay off: this look polls */
    io->write(io->ctx, kComponent, kPulse | kEnable);
    for (unsigned n = 0; n < 20 && !found->frames; ++n) {
        found->frames = io->read(io->ctx, kLink) & 1u;
        if (!found->frames) io->sleep(io->ctx, 5);
    }
    found->old_state = io->read(io->ctx, kOldState);
    for (found->waited_ms = 0;; found->waited_ms += 10) {
        found->status = io->read(io->ctx, kDevices);
        found->attached = 0;
        for (unsigned n = 1; n < 12; ++n) found->attached += (found->status >> (2 * n) & 3u) == 1u || (found->status >> (2 * n) & 3u) == 2u;
        if (found->attached >= 2 || found->waited_ms >= 1000 || !found->frames) break;
        io->sleep(io->ctx, 10);
    }
    for (unsigned n = 0; n < 4; ++n) {
        found->id1[n] = io->read(io->ctx, kIdentity + 8 * n);
        found->id2[n] = io->read(io->ctx, kIdentity + 4 + 8 * n);
    }
    return found->frames ? SURFACE_SWR_OK : SURFACE_SWR_NO_FRAMES;
}

void surface_swr_stop(const struct surface_swr_io *io)
{
    io->write(io->ctx, kComponent, 0);
    io->write(io->ctx, kClock, 0);
    io->write(io->ctx, kEnumerate, 0);
}

int surface_swr_read(const struct surface_swr_io *io, uint8_t *id, unsigned device, unsigned reg, uint8_t *value)
{
    *id = *id < 14 ? *id + 1 : 0;                           /* 15 is the broadcast's */
    const uint32_t command = (reg & 0xffffu) | (uint32_t)*id << 16 | (device & 0xfu) << 20 | 1u << 24;
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        if (attempt) io->write(io->ctx, kFlush, 1);
        io->sleep(io->ctx, 1);
        io->write(io->ctx, kReadCommand, command);
        unsigned waited = 0;
        do io->sleep(io->ctx, 1); while (!(io->read(io->ctx, kFifo) >> 16 & 0x1fu) && ++waited < 16);
        if (waited >= 16) continue;
        const uint32_t word = io->read(io->ctx, kReadData);
        if ((word >> 8 & 0xfu) != *id) continue;
        *value = (uint8_t)word;
        return 0;
    }
    return -1;
}

int surface_swr_write(const struct surface_swr_io *io, uint8_t *id, unsigned device, unsigned reg, uint8_t value)
{
    const uint32_t parameters = io->read(io->ctx, kParameters), version = io->read(io->ctx, kVersion);
    const uint32_t depth = version >= 0x03010000u ? parameters >> 10 & 0xffu : parameters >> 10 & 0x1fu;
    unsigned waited = 0;
    while ((io->read(io->ctx, kFifo) >> 8 & 0x1fu) >= depth && depth) {
        if (++waited > 16) return -1;
        io->sleep(io->ctx, 1);
    }
    *id = *id < 14 ? *id + 1 : 0;
    io->write(io->ctx, kWriteCommand, (reg & 0xffffu) | (uint32_t)*id << 16 | (device & 0xfu) << 20 | (uint32_t)value << 24);
    return 0;
}

/* ---- data ports ---- */
/* The master's port words lie 0x100 a port and 0x40 a bank apart; from version 3 the first is at 0x1224, before at 0x1124
 * (qcom.c swrm_v3_0_reg_layout). A device's port n has its words at 0x100 * n, the second bank's 0x10 further (the SoundWire
 * specification's DPn registers); its frame word is at 0x60 and 0x70. */
static uint32_t master_port(const struct surface_swr_io *io, unsigned port, unsigned bank, unsigned word)
{
    return (io->read(io->ctx, kVersion) >= 0x03000000u ? 0x1224u : 0x1124u) + 0x100u * (port - 1) + 0x40u * bank + word;
}

static int place_ports(const struct surface_swr_io *io, uint8_t ids[2], const struct surface_swr_port *ports, unsigned count, unsigned bank, int channels)
{
    for (unsigned i = 0; i < count; ++i) {
        const struct surface_swr_port *p = &ports[i];
        const uint32_t mask = channels ? p->channels : 0;
        uint8_t control = 0;
        io->write(io->ctx, master_port(io, p->master_port, bank, 0), mask << 24 | (uint32_t)p->offset2 << 16 | (uint32_t)p->offset1 << 8 | p->interval);
        io->write(io->ctx, master_port(io, p->master_port, bank, 0x10), 0xf0);     /* the whole row: hstop 15, hstart 0 */
        io->write(io->ctx, master_port(io, p->master_port, bank, 0x14), p->pack);
        io->write(io->ctx, master_port(io, p->master_port, 0, 0x08), 0);           /* one bit a sample */
        const unsigned at = 0x100u * p->device_port, b = 0x10u * bank;
        if (!surface_swr_read(io, &ids[0], p->device, at + 2, &control) && (control & 0xf) &&
            surface_swr_write(io, &ids[1], p->device, at + 2, control & 0xf0)) return SURFACE_SWR_QUEUE;
        if (surface_swr_write(io, &ids[1], p->device, at + 0x22 + b, p->interval) || surface_swr_write(io, &ids[1], p->device, at + 0x24 + b, p->offset1) ||
            surface_swr_write(io, &ids[1], p->device, at + 0x25 + b, p->offset2) || surface_swr_write(io, &ids[1], p->device, at + 0x27 + b, p->pack) ||
            surface_swr_write(io, &ids[1], p->device, at + 0x20 + b, (uint8_t)mask)) return SURFACE_SWR_QUEUE;
    }
    return 0;
}

static int switch_bank(const struct surface_swr_io *io, unsigned bank)
{
    io->write(io->ctx, kFrame + 0x40u * bank, (io->read(io->ctx, kFrame + 0x40u * bank) & ~0xffu) | kRows50Columns16);
    /* The devices' frame word for that bank, to all of them at once: device 15 with command number 15. */
    io->write(io->ctx, kWriteCommand, (0x60u + 0x10u * bank) | 15u << 16 | 15u << 20 | (uint32_t)kRows50Columns16 << 24);
    for (unsigned waited = 0; waited < 100; ++waited) {
        io->sleep(io->ctx, 1);
        if ((io->read(io->ctx, kBank) & 1u) == bank) return 0;
    }
    return SURFACE_SWR_BANK;
}

int surface_swr_streams(const struct surface_swr_io *io, uint8_t ids[2], const struct surface_swr_port *ports, unsigned count, int on,
                        struct surface_swr_ports_report *report)
{
    int r;
    for (unsigned i = 0; i < sizeof *report; ++i) ((uint8_t *)report)[i] = 0;
    if (count > 4) count = 4;
    unsigned bank = io->read(io->ctx, kBank) & 1u;
    report->bank_before = bank;
    for (unsigned step = 0; step < 2; ++step) {
        bank ^= 1u;
        if ((r = place_ports(io, ids, ports, count, bank, on && step)) || (r = switch_bank(io, bank))) { report->bank_after = io->read(io->ctx, kBank) & 1u; return r; }
    }
    report->bank_after = io->read(io->ctx, kBank) & 1u;
    for (unsigned i = 0; i < count; ++i) {
        report->master_word[i] = io->read(io->ctx, master_port(io, ports[i].master_port, bank, 0));
        if (surface_swr_read(io, &ids[0], ports[i].device, 0x100u * ports[i].device_port + 0x20 + 0x10u * bank, &report->device_channels[i])) ++report->unread;
    }
    return 0;
}
