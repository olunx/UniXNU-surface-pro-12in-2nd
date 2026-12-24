// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Data store of the running system as a source for inner_install (surface_inner.h), while macOS goes on writing to it.
//
// The store (UniXNU RamBlock, PersistOverlay.h): block 0 a header, then a bitmap with a bit for each page of the Data volume, then the
// pages. A page counts only once its bit is on the disk, and the bits follow at the next flush. So this copies the header, the bitmap and the pages
// whose bit is set, then what the transport saw being written since (surfaceDataTake), and a bitmap block that comes back with new bits brings
// their pages with it: such a page can have been written before the copy began, when nobody was watching yet.
// What is copied while the disk is held still is the store at one instant, which is what a power cut leaves, and what the store is made for.
// Hardware independent: tests/surface-install.cpp runs it against the framework's own store.
#pragma once
#include "SurfaceInner.h"
#include <string.h>

struct SurfaceDataSource {
    uint64_t base, blocks;                                  // on the source disk; the window
    uint64_t pages, maps;                                   // of the store; 0: none yet (the partition is marked new), only block 0 counts
    uint8_t *present;                                       // maps * 4096 bytes, the caller's: the bitmap as far as it has been read
    uint64_t wanted;                                        // blocks the first pass copies

    static uint64_t le64(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; --i) v = v << 8 | p[i]; return v; }
    static uint64_t mapsFor(uint64_t pages) { return (pages + 32767) / 32768; }
    bool has(uint64_t page) const { return present[page >> 3] >> (page & 7) & 1; }

    // head: block 0 of the window. false: it is no store of that size.
    bool look(uint64_t first, uint64_t window, const uint8_t *head)
    {
        base = first;
        blocks = window;
        pages = maps = 0;
        wanted = 1;
        present = nullptr;
        if (!window) return false;
        if (!memcmp(head, "SURFNEW1", 8)) return true;
        if (memcmp(head, "SHNGDATA", 8)) return false;
        pages = le64(head + 16);
        if (!pages || pages > 0xffffffffu) return false;
        maps = mapsFor(pages);
        return 1 + maps + pages == window;
    }
    // After the watch has begun. bits: maps * 4096 bytes.
    bool begin(uint8_t *bits)
    {
        present = bits;
        for (uint64_t at = 0; at < maps;) {
            const uint32_t n = maps - at < INNER_PIECE ? static_cast<uint32_t>(maps - at) : INNER_PIECE;
            if (!surfaceCopyRead(base + 1 + at, n, present + at * INNER_BLOCK)) return false;
            at += n;
        }
        wanted = 1 + maps;
        for (uint64_t page = 0; page < pages; ++page) wanted += has(page);
        return true;
    }
    static int read(void *c, uint64_t block, uint32_t count, uint8_t *out)
    {
        SurfaceDataSource &s = *static_cast<SurfaceDataSource *>(c);
        if (!surfaceCopyRead(s.base + block, count, out)) return 1;
        for (uint32_t n = 0; n < count; ++n) {
            const uint64_t at = block + n;
            if (at < 1 || at > s.maps) continue;
            uint8_t *known = s.present + (at - 1) * INNER_BLOCK;
            const uint8_t *now = out + n * INNER_BLOCK;
            for (uint32_t i = 0; i < INNER_BLOCK; ++i) {
                uint8_t gained = static_cast<uint8_t>(now[i] & ~known[i]);
                known[i] = now[i];
                for (unsigned bit = 0; gained; ++bit, gained = static_cast<uint8_t>(gained >> 1)) {
                    const uint64_t page = ((at - 1) * INNER_BLOCK + i) * 8 + bit;
                    if (gained & 1 && page < s.pages) surfaceDataMark(1 + s.maps + page);
                }
            }
        }
        return 0;
    }
    static int next(void *c, uint64_t *block, uint32_t *count)
    {
        SurfaceDataSource &s = *static_cast<SurfaceDataSource *>(c);
        const uint64_t head = 1 + s.maps;
        uint64_t at = *block;
        if (at < head) {
            *count = head - at < INNER_PIECE ? static_cast<uint32_t>(head - at) : INNER_PIECE;
            return 1;
        }
        uint64_t page = at - head;
        while (page < s.pages && !s.has(page)) page += page % 8 || s.present[page >> 3] ? 1 : 8;
        if (page >= s.pages) return 0;
        *block = head + page;
        for (*count = 0; *count < INNER_PIECE && page < s.pages && s.has(page); ++page) ++*count;
        return 1;
    }
    static int changed(void *, uint64_t *block, uint32_t *count) { return surfaceDataTake(block, count, INNER_PIECE); }
    static uint64_t left(void *) { return surfaceDataTouchedCount(); }
    static int hold(void *, int on) { return surfaceCopyHold(on != 0) ? 0 : 1; }
    inner_source source() { return {this, blocks, read, next, changed, left, hold}; }
};
