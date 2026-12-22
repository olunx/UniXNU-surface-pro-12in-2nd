// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

// surface-logs=<first sector>,<count>,<identity>: room for the logs of `count` boots, one behind the other, each laid out as the single log region
// (header, two snapshots). A boot takes the one after the newest, so nothing has to be exported between two boots; the numbers of the
// snapshots go on over all of them, which is how the newest is found. `open` selects a region, `newest` gives the highest sequence in it (0: none).
struct SurfaceLogArchive {
    unsigned count = 0;             // regions that carry the disk's identity
    unsigned chosen = 0;
    uint64_t sequence = 1;          // of this boot's first snapshot
    template <typename Open, typename Newest>
    bool choose(uint64_t first, unsigned wanted, unsigned sectors, Open open, Newest newest)
    {
        if (!first || !wanted || wanted > 256) return false;
        uint64_t best = 0;
        for (count = 0; count < wanted && open(first + uint64_t(count) * sectors); ++count) {
            uint64_t found = 0;
            if (!newest(&found)) break;
            if (found > best) { best = found; chosen = count; }
        }
        if (!count) return false;
        if (best) chosen = (chosen + 1) % count;
        sequence = best + 1;
        return open(first + uint64_t(chosen) * sectors);
    }
};
