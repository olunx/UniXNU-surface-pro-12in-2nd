/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_swr.h"

enum {
    kVersion = 0x000, kComponent = 0x004, kState = 0x014, kOwner = 0x018, kParameters = 0x100, kCommands = 0x314, kEnumerate = 0x500,
    kIdentity = 0x530, kFrame = 0x101c, kMaster = 0x1048, kDevices = 0x1090, kInterruptsClear = 0x5008, kClock = 0x5060,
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
        found->frames = io->read(io->ctx, kState) & 1u;
        if (!found->frames) io->sleep(io->ctx, 5);
    }
    for (found->waited_ms = 0;; found->waited_ms += 10) {
        found->status = io->read(io->ctx, kDevices);
        found->attached = 0;
        for (unsigned n = 1; n < 12; ++n) found->attached += (found->status >> (2 * n) & 3u) == 1u;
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
