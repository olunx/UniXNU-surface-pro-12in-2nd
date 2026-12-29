// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

// The system disk's reads by another way (YogaUsbTransport.cpp: the data in memory the processor caches, and commands of up to 128 KiB)
// are compared on the disk itself with the way that has run since the first build, before any of the system is read that way.
//   level 0  as before: the data comes into the controller's arena, which the processor does not cache, 64 KiB a command
//   level 1  the data comes into cached memory, whose cache lines are dropped after every command; 64 KiB a command
//   level 2  and a command reads up to 128 KiB, as one chain of two transfer blocks
// Eight places of the system's own extent, 128 KiB each, are read the old way and the new way; one byte of difference, or a command
// that fails, and that level is not used: the next one down is tried, and level 0 needs no proof. A place tells something only when
// what was in the memory before differs from what the disk holds there (a cache line left standing would then show): `told` counts
// those. `failed` says that a command did not go through at some level, after which the caller starts the disk anew.
struct SurfaceReadProof {
    unsigned level, places, told, differed, failed;
};

constexpr unsigned kSurfaceProofPlaces = 8, kSurfaceProofBlocks = 32;

// read(level, block, out): the 32 blocks of 4 KiB at `block` by the way of `level` into out; false when a command failed.
// first, end: the extent, in 4 KiB blocks. old, got: 128 KiB each.
template <class Read>
SurfaceReadProof surfaceReadProve(unsigned asked, uint64_t first, uint64_t end, uint8_t *old, uint8_t *got, Read read)
{
    SurfaceReadProof p = {0, 0, 0, 0, 0};
    const uint64_t bytes = kSurfaceProofBlocks * 4096ull;
    if (!asked || end <= first || end - first < kSurfaceProofBlocks * kSurfaceProofPlaces) return p;
    if (asked > 2) asked = 2;
    const uint64_t step = (end - first - kSurfaceProofBlocks) / (kSurfaceProofPlaces - 1);
    for (unsigned level = asked; level; --level) {
        bool good = true;
        unsigned told = 0;
        for (unsigned n = 0; n < kSurfaceProofPlaces && good; ++n) {
            const uint64_t at = first + step * n;
            // `got` still holds the place before, which is what the new way's memory holds as well.
            if (!read(0, at, old)) { p.failed = 1; return p; }
            bool news = !n;
            for (uint64_t i = 0; i < bytes && !news; ++i) news = old[i] != got[i];
            if (!read(level, at, got)) { p.failed = 1; good = false; break; }
            for (uint64_t i = 0; i < bytes; ++i) if (old[i] != got[i]) { good = false; break; }
            if (!good) ++p.differed;
            else if (n && news) ++told;
        }
        if (good) {
            p.level = level;
            p.places = kSurfaceProofPlaces;
            p.told = told;
            return p;
        }
        if (p.failed) return p;         // the disk is to be started anew before anything else is asked of it
    }
    return p;
}
