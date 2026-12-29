// SPDX-License-Identifier: MIT
// c++ -std=c++20 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I package/yoga-usb tests/surface-read-proof.cpp -o /tmp/surface-read-proof && /tmp/surface-read-proof
// SurfaceReadProof.h: the comparison of the system disk's new ways of reading with the old one, before any of them is used.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "SurfaceReadProof.h"

static const uint32_t kBytes = kSurfaceProofBlocks * 4096;
static uint8_t old[kBytes], got[kBytes];
// The disk: every block its own content, or all alike. The ways of reading: right, or wrong in one byte of one place at one level,
// or (a cache line left standing) giving back what the read before brought, or failing.
static bool alike, stale[3], fails[3];
static int wrongLevel = -1, wrongPlace = -1;
static unsigned reads[3], placeNow;
static uint8_t last[3][kBytes];
static std::vector<uint64_t> places;

static uint8_t content(uint64_t block, uint32_t at) { return alike ? 0 : uint8_t(block * 31 + at * 7 + (block >> 8) * 3); }
static bool read(unsigned level, uint64_t block, uint8_t *out)
{
    assert(level <= 2);
    if (!level) { placeNow = unsigned(places.size()) % kSurfaceProofPlaces; places.push_back(block); }
    ++reads[level];
    if (fails[level]) return false;
    for (uint32_t i = 0; i < kBytes; ++i) out[i] = content(block + i / 4096, i % 4096);
    if (level && stale[level] && reads[level] > 1) memcpy(out, last[level], 64);          // one line of the read before
    if (int(level) == wrongLevel && int(placeNow) == wrongPlace) out[kBytes - 1] ^= 1;
    for (uint32_t i = 0; i < kBytes; ++i) last[level][i] = content(block + i / 4096, i % 4096);
    return true;
}
static SurfaceReadProof prove(unsigned asked, uint64_t first = 1000, uint64_t end = 900000)
{
    memset(reads, 0, sizeof reads);
    memset(got, 0, sizeof got);
    places.clear();
    return surfaceReadProve(asked, first, end, old, got, read);
}

int main()
{
    // All right: the level asked for, eight places from one end of the extent to the other, seven of them telling.
    SurfaceReadProof p = prove(2);
    assert(p.level == 2 && p.places == 8 && p.told == 7 && !p.differed && !p.failed && reads[0] == 8 && reads[2] == 8 && !reads[1]);
    assert(places.front() == 1000 && places.back() + kSurfaceProofBlocks == 900000);
    for (size_t i = 1; i < places.size(); ++i) assert(places[i] > places[i - 1] + kSurfaceProofBlocks);
    p = prove(1);
    assert(p.level == 1 && p.told == 7 && reads[1] == 8 && !reads[2]);
    p = prove(7);
    assert(p.level == 2);                                           // more than there is: the most there is
    // Not asked, or an extent too small for it: nothing is read.
    p = prove(0);
    assert(!p.level && !reads[0]);
    p = prove(2, 1000, 1000 + 8 * kSurfaceProofBlocks - 1);
    assert(!p.level && !reads[0] && !p.failed);
    // One byte wrong at the long commands, in any place: one level down, which is right.
    for (wrongPlace = 0; wrongPlace < 8; ++wrongPlace) {
        wrongLevel = 2;
        p = prove(2);
        assert(p.level == 1 && p.differed == 1 && !p.failed && reads[1] == 8);
        wrongLevel = 1;
        p = prove(2);
        assert(p.level == 2 && !p.differed);
        p = prove(1);
        assert(p.level == 0 && p.differed == 1 && !p.failed);
    }
    wrongLevel = wrongPlace = -1;
    // A cache line left standing is seen at the second place, since the places differ.
    stale[2] = true;
    p = prove(2);
    assert(p.level == 1 && p.differed == 1 && reads[2] == 2);
    stale[1] = true;
    p = prove(2);
    assert(p.level == 0 && p.differed == 2);
    // On a disk whose places are all alike it would not be: the comparison passes and says that no place told anything.
    alike = true;
    p = prove(2);
    assert(p.level == 2 && p.told == 0);
    alike = false;
    stale[1] = stale[2] = false;
    // A command that fails: no level, and the caller is told, at whichever level it was; nothing more is asked of the disk.
    fails[2] = true;
    p = prove(2);
    assert(!p.level && p.failed && reads[2] == 1 && !reads[1] && reads[0] == 1);
    fails[2] = false; fails[0] = true;
    p = prove(2);
    assert(!p.level && p.failed && reads[0] == 1 && !reads[2]);
    puts("The comparison of the disk's ways of reading: passed");
    return 0;
}
