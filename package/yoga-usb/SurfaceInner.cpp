// SPDX-License-Identifier: BSD-2-Clause-Patent
// The gate in front of the internal disk, and its blocks for surface_inner.c. See SurfaceInner.h. This is the only file that names ufs_allow, and
// the call is there only when SURFACE_INNER_WRITES is 1.
#include "SurfaceInner.h"
#include <string.h>

bool surface_inner_gate(ufs *u, const inner_place *place, const inner_store *store, surface_gate what)
{
    uint64_t first = 0, blocks = 0;
    if (what == SURFACE_GATE_LOADER) {
        first = place->loader_first;
        blocks = place->loader_blocks;
    } else if (what == SURFACE_GATE_STORE) {
        first = place->store_first;
        blocks = place->store_blocks;
    } else if (store && store->store_blocks == place->store_blocks) {
        const inner_region &logs = store->region[INNER_LOGS], &data = store->region[INNER_DATA];
        if (data.first < logs.first + logs.blocks) return false;
        first = place->store_first + logs.first;
        blocks = data.first + data.blocks - logs.first;
        if (logs.first + blocks > place->store_blocks) return false;
    }
    if (!first || !blocks || first + blocks > 0xffffffffu) return false;
#if SURFACE_INNER_WRITES
    ufs_allow(u, static_cast<uint32_t>(first), static_cast<uint32_t>(first + blocks));
    return true;
#else
    (void)u;
    return false;
#endif
}

inner_io surface_inner_io(ufs *u)
{
    inner_io io = {};
    io.ctx = u;
    io.read = [](void *c, uint64_t block, uint32_t count, uint8_t *out) {
        ufs *d = static_cast<ufs *>(c);
        if (block > 0xffffffffu || count > INNER_PIECE || ufs_read(d, 0, static_cast<uint32_t>(block), static_cast<uint16_t>(count), INNER_BLOCK)) return 1;
        memcpy(out, d->memory + UFS_DATA_AT, count * INNER_BLOCK);
        return 0;
    };
    io.write = [](void *c, uint64_t block, uint32_t count, const uint8_t *in) {
        ufs *d = static_cast<ufs *>(c);
        if (block > 0xffffffffu || count > INNER_PIECE) return 1;
        memcpy(d->memory + UFS_DATA_AT, in, count * INNER_BLOCK);
        return ufs_write(d, 0, static_cast<uint32_t>(block), static_cast<uint16_t>(count), INNER_BLOCK) ? 1 : 0;
    };
    io.flush = [](void *c) { return ufs_flush(static_cast<ufs *>(c)) ? 1 : 0; };
    return io;
}
