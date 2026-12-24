/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See surface_inner.h. The partition table's layout is the UEFI specification's (GUID partition table, revision 1.0). */
#include "surface_inner.h"

static const uint8_t kLoader[16] = {0x42, 0x4a, 0x66, 0x2e, 0x93, 0xac, 0x0c, 0x49, 0xa5, 0xe1, 0x48, 0x9e, 0xd2, 0x2f, 0x39, 0x03};
static const uint8_t kStore[16] = {0x1e, 0xa7, 0xb3, 0xc7, 0x7d, 0x1d, 0xe0, 0x4e, 0xb6, 0xdc, 0x84, 0xeb, 0xfc, 0x3e, 0x15, 0x63};
static const uint8_t kMark[8] = {'S', 'U', 'R', 'F', 'M', 'A', 'C', '1'};
enum { kEntries = 128, kEntryBytes = 128, kMiB = 256 };     /* blocks in a MiB */

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static int same(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) if (a[i] != b[i]) return 0;
    return 1;
}
static int empty(const uint8_t *a, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; ++i) if (a[i]) return 0;
    return 1;
}

uint32_t inner_crc32(const uint8_t *bytes, uint32_t length, uint32_t seed)
{
    uint32_t crc = ~seed, i;
    unsigned k;
    for (i = 0; i < length; ++i) {
        crc ^= bytes[i];
        for (k = 0; k < 8; ++k) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0);
    }
    return ~crc;
}

struct table { uint64_t own, other, first_usable, last_usable, entries_at; uint32_t count, entries_crc; uint8_t disk[16]; };

/* One header, checked for itself. block: the 4096 bytes read from where it is supposed to be. */
static int header(const uint8_t *block, uint64_t at, uint64_t disk_blocks, struct table *t)
{
    static const uint8_t signature[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};
    uint8_t copy[92];
    uint32_t i;
    if (!same(block, signature, 8)) return INNER_NO_TABLE;
    if (get32(block + 12) != 92 || get32(block + 8) != 0x00010000u) return INNER_BAD_TABLE;
    for (i = 0; i < 92; ++i) copy[i] = block[i];
    put32(copy + 16, 0);
    if (inner_crc32(copy, 92, 0) != get32(block + 16)) return INNER_BAD_TABLE;
    t->own = get64(block + 24);
    t->other = get64(block + 32);
    t->first_usable = get64(block + 40);
    t->last_usable = get64(block + 48);
    for (i = 0; i < 16; ++i) t->disk[i] = block[56 + i];
    t->entries_at = get64(block + 72);
    t->count = get32(block + 80);
    t->entries_crc = get32(block + 88);
    if (t->own != at || get32(block + 84) != kEntryBytes || !t->count || t->count > kEntries) return INNER_BAD_TABLE;
    if (t->first_usable > t->last_usable || t->last_usable >= disk_blocks - 1 || t->first_usable < 2) return INNER_BAD_TABLE;
    return INNER_OK;
}

int inner_find(const struct inner_io *io, uint64_t disk_blocks, uint8_t *scratch, struct inner_place *out)
{
    struct table first, second;
    struct inner_place place = {0, 0, 0, 0, 0};
    uint8_t *entries = scratch + INNER_BLOCK;
    const uint32_t entry_blocks = kEntries * kEntryBytes / INNER_BLOCK;
    uint32_t n, m, stores = 0, loaders = 0;
    int r;
    if (disk_blocks < 64 || disk_blocks > 0xffffffffu) return INNER_BAD_TABLE;     /* the driver below addresses blocks with 32 bits */
    if (io->read(io->ctx, disk_blocks - 1, 1, scratch)) return INNER_IO;
    r = header(scratch, disk_blocks - 1, disk_blocks, &second);
    if (r) return r == INNER_NO_TABLE ? INNER_TABLES_DIFFER : r;
    if (io->read(io->ctx, 1, 1, scratch)) return INNER_IO;
    r = header(scratch, 1, disk_blocks, &first);
    if (r) return r;
    if (first.other != disk_blocks - 1 || second.other != 1 || first.first_usable != second.first_usable || first.last_usable != second.last_usable ||
        first.count != second.count || first.entries_crc != second.entries_crc || !same(first.disk, second.disk, 16)) return INNER_TABLES_DIFFER;
    if (first.entries_at < 2 || first.entries_at + entry_blocks > first.first_usable) return INNER_BAD_TABLE;
    if (io->read(io->ctx, first.entries_at, entry_blocks, entries)) return INNER_IO;
    if (inner_crc32(entries, first.count * kEntryBytes, 0) != first.entries_crc) return INNER_BAD_TABLE;

    for (n = 0; n < first.count; ++n) {
        const uint8_t *e = entries + n * kEntryBytes;
        const uint64_t from = get64(e + 32), to = get64(e + 40);
        if (empty(e, 16)) continue;
        ++place.partitions;
        if (from > to || from < first.first_usable || to > first.last_usable) return INNER_BAD_TABLE;
        if (same(e, kStore, 16)) {
            ++stores;
            place.store_first = from;
            place.store_blocks = to - from + 1;
        } else if (same(e, kLoader, 16)) {
            ++loaders;
            place.loader_first = from;
            place.loader_blocks = to - from + 1;
        } else continue;
        for (m = 0; m < first.count; ++m) {                 /* a partition of ours and any other one have no block in common */
            const uint8_t *o = entries + m * kEntryBytes;
            if (m == n || empty(o, 16)) continue;
            if (get64(o + 32) <= to && get64(o + 40) >= from) return INNER_OUTSIDE;
        }
    }
    if (stores > 1 || loaders > 1) return INNER_TWICE;
    if (!stores) return INNER_NONE;
    *out = place;
    return INNER_OK;
}

int inner_layout(uint64_t store_blocks, const uint64_t need[INNER_REGIONS], struct inner_store *out)
{
    struct inner_store s;
    uint64_t at = kMiB;
    unsigned n;
    s.store_blocks = store_blocks;
    for (n = 0; n < INNER_REGIONS; ++n) {
        const uint64_t blocks = (need[n] + kMiB - 1) / kMiB * kMiB;
        if (need[n] > store_blocks || at + blocks > store_blocks) return INNER_SMALL;
        s.region[n].first = at;
        s.region[n].blocks = blocks;
        s.region[n].used = 0;
        s.region[n].state = INNER_EMPTY;
        at += blocks;
    }
    *out = s;
    return INNER_OK;
}

/* The first block: mark, version 1, the store's size, then for each region first, blocks, used (8 bytes each) and state (4), and at
 * the block's end the checksum of all before it. */
void inner_pack(const struct inner_store *store, uint8_t block[INNER_BLOCK])
{
    uint32_t i;
    unsigned n;
    for (i = 0; i < INNER_BLOCK; ++i) block[i] = 0;
    for (i = 0; i < 8; ++i) block[i] = kMark[i];
    put32(block + 8, 1);
    put32(block + 12, INNER_REGIONS);
    put64(block + 16, store->store_blocks);
    for (n = 0; n < INNER_REGIONS; ++n) {
        uint8_t *r = block + 32 + 32 * n;
        put64(r, store->region[n].first);
        put64(r + 8, store->region[n].blocks);
        put64(r + 16, store->region[n].used);
        put32(r + 24, store->region[n].state);
    }
    put32(block + INNER_BLOCK - 4, inner_crc32(block, INNER_BLOCK - 4, 0));
}

int inner_unpack(const uint8_t block[INNER_BLOCK], uint64_t store_blocks, struct inner_store *out)
{
    struct inner_store s;
    uint64_t at = kMiB;
    unsigned n;
    if (!same(block, kMark, 8) || get32(block + 8) != 1 || get32(block + 12) != INNER_REGIONS) return INNER_NO_STORE;
    if (inner_crc32(block, INNER_BLOCK - 4, 0) != get32(block + INNER_BLOCK - 4)) return INNER_NO_STORE;
    s.store_blocks = get64(block + 16);
    if (s.store_blocks != store_blocks) return INNER_NO_STORE;
    for (n = 0; n < INNER_REGIONS; ++n) {
        const uint8_t *r = block + 32 + 32 * n;
        s.region[n].first = get64(r);
        s.region[n].blocks = get64(r + 8);
        s.region[n].used = get64(r + 16);
        s.region[n].state = get32(r + 24);
        if (s.region[n].first < at || s.region[n].blocks > store_blocks || s.region[n].first > store_blocks - s.region[n].blocks ||
            s.region[n].used > s.region[n].blocks || s.region[n].state > INNER_COMPLETE) return INNER_NO_STORE;
        at = s.region[n].first + s.region[n].blocks;
    }
    *out = s;
    return INNER_OK;
}

int inner_open(const struct inner_io *io, const struct inner_place *place, uint8_t *scratch, struct inner_store *out)
{
    if (io->read(io->ctx, place->store_first, 1, scratch)) return INNER_IO;
    return inner_unpack(scratch, place->store_blocks, out);
}

int inner_rooms(uint64_t store_blocks, const uint64_t need[INNER_REGIONS], uint64_t room[INNER_REGIONS], uint64_t *short_of)
{
    const uint64_t spare = 8ull * 1024 * kMiB;
    uint64_t whole[INNER_REGIONS], sum = kMiB, rest;
    unsigned n;
    if (short_of) *short_of = 0;
    for (n = 0; n < INNER_REGIONS; ++n) {
        if (need[n] > 0xffffffffu) return INNER_SMALL;
        whole[n] = (need[n] + kMiB - 1) / kMiB * kMiB;
        sum += whole[n];
    }
    if (sum > store_blocks) {
        if (short_of) *short_of = sum - store_blocks;
        return INNER_SMALL;
    }
    rest = (store_blocks - sum) / kMiB * kMiB;
    room[INNER_SYSTEM] = whole[INNER_SYSTEM] + (rest < spare ? rest : spare);
    rest -= rest < spare ? rest : spare;
    room[INNER_LOGS] = whole[INNER_LOGS];
    room[INNER_DATA] = whole[INNER_DATA] + rest;
    return INNER_OK;
}

/* The one way this file writes: blocks counted from the start of one of the two partitions, and never past its end. */
struct span { uint64_t first, blocks; };
static struct span store_of(const struct inner_place *place) { struct span s = {place->store_first, place->store_blocks}; return s; }
static int put(const struct inner_io *io, struct span at, uint64_t block, uint32_t count, const uint8_t *bytes)
{
    if (!count || count > INNER_PIECE || block >= at.blocks || count > at.blocks - block) return INNER_RANGE;
    return io->write(io->ctx, at.first + block, count, bytes) ? INNER_IO : INNER_OK;
}
/* One piece from a source to `to` blocks behind the partition's start, read back and compared. */
static int carry(const struct inner_io *io, struct span at, uint64_t to, const struct inner_source *source, uint64_t block, uint32_t count, uint8_t *scratch)
{
    uint8_t *back = scratch + INNER_PIECE * INNER_BLOCK;
    int r;
    if (!count || count > INNER_PIECE || block >= source->blocks || count > source->blocks - block) return INNER_SOURCE;
    if (source->read(source->ctx, block, count, scratch)) return INNER_SOURCE;
    r = put(io, at, to + block, count, scratch);
    if (r) return r;
    if (io->read(io->ctx, at.first + to + block, count, back)) return INNER_IO;
    return same(scratch, back, count * INNER_BLOCK) ? INNER_OK : INNER_VERIFY;
}

/* The first block written, on the flash, and read back. */
static int mark(const struct inner_io *io, const struct inner_place *place, const struct inner_store *store, uint8_t *scratch)
{
    uint8_t *back = scratch + INNER_BLOCK;
    int r;
    inner_pack(store, scratch);
    r = put(io, store_of(place), 0, 1, scratch);
    if (r) return r;
    if (io->flush(io->ctx) || io->read(io->ctx, place->store_first, 1, back)) return INNER_IO;
    return same(scratch, back, INNER_BLOCK) ? INNER_OK : INNER_VERIFY;
}

/* What changed in a source since it was copied, up to `most` blocks of it. */
static int follow(const struct inner_io *io, struct span at, uint64_t to, const struct inner_source *source, uint64_t most, uint8_t *scratch, uint64_t *done)
{
    uint64_t block = 0, sum = 0;
    uint32_t count = 0;
    int r;
    while (sum < most && source->changed(source->ctx, &block, &count)) {
        r = carry(io, at, to, source, block, count, scratch);
        if (r) return r;
        sum += count;
    }
    *done += sum;
    return INNER_OK;
}

int inner_install(const struct inner_io *io, const struct inner_place *place, const struct inner_source source[INNER_REGIONS], const uint64_t room[INNER_REGIONS],
                  uint8_t *scratch, void (*progress)(void *ctx, unsigned region, uint64_t done), void *progress_ctx)
{
    struct inner_store store;
    const struct span at = store_of(place);
    uint8_t *head = scratch + INNER_PIECE * INNER_BLOCK;    /* the head's two blocks are used between pieces only */
    unsigned n;
    int r;
    for (n = 0; n < INNER_REGIONS; ++n) if (source[n].blocks > room[n]) return INNER_SMALL;
    r = inner_layout(place->store_blocks, room, &store);
    if (r) return r;
    /* Everything is marked "being written" before the first block of any region changes: a store that was complete is not taken for
     * complete while it is half old and half new. */
    for (n = 0; n < INNER_REGIONS; ++n) store.region[n].state = source[n].blocks ? INNER_WRITING : INNER_EMPTY;
    r = mark(io, place, &store, head);
    if (r) return r;
    for (n = 0; n < INNER_REGIONS; ++n) {
        const struct inner_source *from = &source[n];
        const uint64_t to = store.region[n].first;
        uint64_t block = 0, done = 0;
        const int moving = from->changed && from->left && from->hold;
        if (!from->blocks) continue;
        for (;;) {
            const uint64_t left = from->blocks - block;
            uint32_t count = left < INNER_PIECE ? (uint32_t)left : INNER_PIECE;
            if (from->next ? !from->next(from->ctx, &block, &count) : !left) break;
            r = carry(io, at, to, from, block, count, scratch);
            if (r) return r;
            block += count;
            done += count;
            if (progress) progress(progress_ctx, n, done);
        }
        if (moving) {
            unsigned round;
            for (round = 0; round < 64; ++round) {
                const uint64_t left = from->left(from->ctx);
                if (left <= INNER_STILL) break;
                r = follow(io, at, to, from, left, scratch, &done);
                if (r) return r;
                if (progress) progress(progress_ctx, n, done);
            }
            if (round == 64) return INNER_BUSY;
            if (from->hold(from->ctx, 1)) return INNER_SOURCE;
            r = follow(io, at, to, from, ~0ull, scratch, &done);
            if (from->hold(from->ctx, 0) && !r) r = INNER_SOURCE;
            if (r) return r;
        }
        if (io->flush(io->ctx)) return INNER_IO;
        store.region[n].used = from->blocks;
        store.region[n].state = INNER_COMPLETE;
        r = mark(io, place, &store, head);
        if (r) return r;
    }
    return INNER_OK;
}

int inner_loader(const struct inner_io *io, const struct inner_place *place, const struct inner_source *image, uint32_t crc, uint8_t *scratch)
{
    const struct span at = {place->loader_first, place->loader_blocks};
    uint64_t block;
    uint32_t sum = 0, i;
    int r;
    if (!image->blocks || image->blocks > at.blocks) return INNER_SMALL;
    for (i = 0; i < INNER_BLOCK; ++i) scratch[i] = 0;
    r = put(io, at, 0, 1, scratch);
    if (r) return r;
    for (block = 1; block < image->blocks;) {
        const uint64_t left = image->blocks - block;
        const uint32_t count = left < INNER_PIECE ? (uint32_t)left : INNER_PIECE;
        r = carry(io, at, 0, image, block, count, scratch);
        if (r) return r;
        block += count;
    }
    if (io->flush(io->ctx)) return INNER_IO;
    r = carry(io, at, 0, image, 0, 1, scratch);
    if (r) return r;
    if (io->flush(io->ctx)) return INNER_IO;
    for (block = 0; block < image->blocks;) {
        const uint64_t left = image->blocks - block;
        const uint32_t count = left < INNER_PIECE ? (uint32_t)left : INNER_PIECE;
        if (io->read(io->ctx, at.first + block, count, scratch)) return INNER_IO;
        sum = inner_crc32(scratch, count * INNER_BLOCK, sum);
        block += count;
    }
    if (sum == crc) return INNER_OK;
    /* The image itself was not what its maker wrote: leave no volume behind. */
    for (i = 0; i < INNER_BLOCK; ++i) scratch[i] = 0;
    r = put(io, at, 0, 1, scratch);
    if (r) return r;
    return io->flush(io->ctx) ? INNER_IO : INNER_VERIFY;
}

void inner_once_pack(uint64_t number, uint32_t windows, uint8_t block[INNER_BLOCK])
{
    static const uint8_t mark_[8] = {'S', 'U', 'R', 'F', 'O', 'N', 'C', 'E'};
    uint32_t i;
    for (i = 0; i < INNER_BLOCK; ++i) block[i] = 0;
    for (i = 0; i < 8; ++i) block[i] = mark_[i];
    put32(block + 8, 1);
    put32(block + 12, windows);
    put64(block + 16, number);
    put32(block + 28, inner_crc32(block, 28, 0));
}

int inner_image(const uint8_t block[INNER_BLOCK], uint32_t *blocks, uint32_t *crc)
{
    static const uint8_t mark_[8] = {'S', 'U', 'R', 'F', 'L', 'D', 'R', '1'};
    if (!same(block, mark_, 8) || get32(block + 8) != 1 || inner_crc32(block, 28, 0) != get32(block + 28)) return INNER_NO_STORE;
    *blocks = get32(block + 12);
    *crc = get32(block + 16);
    return *blocks && *blocks <= (uint32_t)((INNER_IMAGE_AT >> 12) - 1) ? INNER_OK : INNER_NO_STORE;       /* partition 4 is 4 GiB */
}

static void clear(uint8_t *at, uint32_t bytes) { while (bytes--) *at++ = 0; }

int inner_loader_off(const struct inner_io *io, const struct inner_place *place, uint8_t *scratch)
{
    const struct span at = {place->loader_first, place->loader_blocks};
    int r;
    clear(scratch, INNER_BLOCK);
    r = put(io, at, 0, 1, scratch);
    if (r) return r;
    return io->flush(io->ctx) ? INNER_IO : INNER_OK;
}

int inner_update_check(const struct inner_io *io, const struct inner_place *place, const struct inner_source *root, const uint8_t data_head[INNER_BLOCK],
                       uint8_t *scratch, struct inner_store *store, int *changes)
{
    static const uint8_t used[8] = {'S', 'H', 'N', 'G', 'D', 'A', 'T', 'A'}, fresh[8] = {'S', 'U', 'R', 'F', 'N', 'E', 'W', '1'};
    const struct inner_region *part = store->region;
    uint8_t *other = scratch + INNER_BLOCK;
    int r = inner_open(io, place, scratch, store);
    if (r) return r;
    if (part[INNER_DATA].state != INNER_COMPLETE || part[INNER_LOGS].state != INNER_COMPLETE || part[INNER_SYSTEM].state == INNER_EMPTY ||
        part[INNER_LOGS].blocks < (INNER_WIRELESS_AT + (64u << 20)) / INNER_BLOCK) return INNER_NO_STORE;
    /* The store's header: how many pages, and the 32 bytes that name the first-install volume its pages belong to (PersistOverlay.h). Another one
     * under these pages would be a damaged volume. */
    if (io->read(io->ctx, place->store_first + part[INNER_DATA].first, 1, scratch)) return INNER_IO;
    if (!same(scratch, fresh, 8) && (!same(scratch, used, 8) || !same(data_head, used, 8) || !same(scratch + 16, data_head + 16, 40))) return INNER_OTHER_DATA;
    if (!root->blocks || root->blocks > part[INNER_SYSTEM].blocks) return INNER_SMALL;
    if (root->read(root->ctx, 0, 1, other)) return INNER_SOURCE;
    if (io->read(io->ctx, place->store_first + part[INNER_SYSTEM].first, 1, scratch)) return INNER_IO;
    *changes = part[INNER_SYSTEM].state != INNER_COMPLETE || part[INNER_SYSTEM].used != root->blocks || !same(scratch, other, INNER_BLOCK);
    return INNER_OK;
}

/* A piece of the logs' region that others read by its first block: nothing is written if it is the same already; otherwise it has no first block until all
 * the rest is there. */
static int renew(const struct inner_io *io, struct span at, uint64_t to, const struct inner_source *source, uint8_t *scratch)
{
    uint8_t *back = scratch + INNER_PIECE * INNER_BLOCK;
    uint64_t block;
    int r, differs = 0;
    for (block = 0; block < source->blocks && !differs;) {
        const uint64_t left = source->blocks - block;
        const uint32_t count = left < INNER_PIECE ? (uint32_t)left : INNER_PIECE;
        if (source->read(source->ctx, block, count, scratch)) return INNER_SOURCE;
        if (io->read(io->ctx, at.first + to + block, count, back)) return INNER_IO;
        differs = !same(scratch, back, count * INNER_BLOCK);
        block += count;
    }
    if (!differs) return INNER_OK;
    if (source->blocks > 1) {
        clear(scratch, INNER_BLOCK);
        r = put(io, at, to, 1, scratch);
        if (r) return r;
        if (io->flush(io->ctx)) return INNER_IO;
    }
    for (block = 1; block < source->blocks;) {
        const uint64_t left = source->blocks - block;
        const uint32_t count = left < INNER_PIECE ? (uint32_t)left : INNER_PIECE;
        r = carry(io, at, to, source, block, count, scratch);
        if (r) return r;
        block += count;
    }
    if (io->flush(io->ctx)) return INNER_IO;
    r = carry(io, at, to, source, 0, 1, scratch);
    if (r) return r;
    return io->flush(io->ctx) ? INNER_IO : INNER_OK;
}

int inner_update(const struct inner_io *io, const struct inner_place *place, const struct inner_source *root, const struct inner_source *wireless, const struct inner_source *note,
                 const uint8_t data_head[INNER_BLOCK], uint8_t *scratch, void (*progress)(void *ctx, unsigned region, uint64_t done), void *progress_ctx)
{
    struct inner_store store;
    const struct span at = store_of(place);
    uint8_t *head = scratch + INNER_PIECE * INNER_BLOCK;
    int changes = 0, r = inner_update_check(io, place, root, data_head, scratch, &store, &changes);
    if (r) return r;
    if (wireless->blocks > (64u << 20) / INNER_BLOCK || note->blocks > 1) return INNER_SMALL;
    if (changes) {
        struct inner_region *system = &store.region[INNER_SYSTEM];
        uint64_t block;
        system->state = INNER_WRITING;
        r = mark(io, place, &store, head);
        if (r) return r;
        for (block = 0; block < root->blocks;) {
            const uint64_t left = root->blocks - block;
            const uint32_t count = left < INNER_PIECE ? (uint32_t)left : INNER_PIECE;
            r = carry(io, at, system->first, root, block, count, scratch);
            if (r) return r;
            block += count;
            if (progress) progress(progress_ctx, INNER_SYSTEM, block);
        }
        if (io->flush(io->ctx)) return INNER_IO;
        system->used = root->blocks;
        system->state = INNER_COMPLETE;
        r = mark(io, place, &store, head);
        if (r) return r;
    }
    r = renew(io, at, store.region[INNER_LOGS].first + INNER_WIRELESS_AT / INNER_BLOCK, wireless, scratch);
    return r ? r : renew(io, at, store.region[INNER_LOGS].first + INNER_NOTE_AT / INNER_BLOCK, note, scratch);
}

struct logs_source { const struct inner_io *io; uint64_t logs; };
static int logs_read(void *ctx, uint64_t block, uint32_t count, uint8_t *out)       /* block 1: the note, from 2 on the regions */
{
    const struct logs_source *s = ctx;
    if (block == 1) {
        if (s->io->read(s->io->ctx, s->logs + INNER_NOTE_AT / INNER_BLOCK, 1, out)) return 1;
        return count > 1 ? s->io->read(s->io->ctx, s->logs, count - 1, out + INNER_BLOCK) : 0;
    }
    return s->io->read(s->io->ctx, s->logs + block - 2, count, out);
}

int inner_take_logs(const struct inner_io *from, uint64_t logs, const struct inner_io *to, uint64_t window, uint64_t now, uint8_t *scratch,
                    void (*progress)(void *ctx, unsigned region, uint64_t done), void *progress_ctx)
{
    static const uint8_t mark_[8] = {'S', 'U', 'R', 'F', 'L', 'O', 'G', 'X'};
    struct logs_source where;
    struct inner_source source = {0};
    const struct span at = {window, INNER_TAKEN_BLOCKS};
    uint8_t *back = scratch + INNER_PIECE * INNER_BLOCK;
    uint32_t crc = 0, i;
    uint64_t block;
    int r;
    where.io = from;
    where.logs = logs;
    source.ctx = &where;
    source.blocks = INNER_TAKEN_BLOCKS;
    source.read = logs_read;
    clear(scratch, INNER_BLOCK);
    r = put(to, at, 0, 1, scratch);
    if (r) return r;
    if (to->flush(to->ctx)) return INNER_IO;
    for (block = 1; block < INNER_TAKEN_BLOCKS;) {
        const uint64_t left = INNER_TAKEN_BLOCKS - block;
        const uint32_t count = left < INNER_PIECE ? (uint32_t)left : INNER_PIECE;
        r = carry(to, at, 0, &source, block, count, scratch);
        if (r) return r;
        crc = inner_crc32(scratch, count * INNER_BLOCK, crc);
        block += count;
        if (progress) progress(progress_ctx, INNER_LOGS, block);
    }
    if (to->flush(to->ctx)) return INNER_IO;
    clear(scratch, INNER_BLOCK);
    for (i = 0; i < 8; ++i) scratch[i] = mark_[i];
    put32(scratch + 8, 1);
    put32(scratch + 12, INNER_TAKEN_BLOCKS - 1);
    put32(scratch + 16, crc);
    put64(scratch + 24, now);
    put32(scratch + 32, inner_crc32(scratch, 32, 0));
    r = put(to, at, 0, 1, scratch);
    if (r) return r;
    if (to->flush(to->ctx) || to->read(to->ctx, window, 1, back)) return INNER_IO;
    return same(scratch, back, INNER_BLOCK) ? INNER_OK : INNER_VERIFY;
}

int inner_usb_find(const struct inner_io *io, uint64_t sectors, uint8_t *scratch, uint64_t *logs)
{
    /* 8DA63339-0007-60C0-C436-083AC8230908, TYPE_RAW in the tool */
    static const uint8_t table_[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'}, log_[8] = {'Y', 'O', 'G', 'A', 'L', 'O', 'G', '1'},
        raw[16] = {0x39, 0x33, 0xa6, 0x8d, 0x07, 0x00, 0xc0, 0x60, 0xc4, 0x36, 0x08, 0x3a, 0xc8, 0x23, 0x09, 0x08};
    static const uint64_t size[2] = {(8u << 20) / 512, (4ull << 30) / 512};         /* partitions 3 and 4 */
    uint8_t head[92];
    uint64_t first[2];
    uint32_t i, crc;
    unsigned n;
    if (io->read(io->ctx, 0, 5, scratch)) return INNER_NO_USB;
    for (i = 0; i < 92; ++i) head[i] = i >= 16 && i < 20 ? 0 : scratch[512 + i];
    crc = get32(scratch + 512 + 16);
    if (!same(head, table_, 8) || get32(head + 12) != 92 || inner_crc32(head, 92, 0) != crc || get64(head + 24) != 1 || get64(head + 72) != 2 ||
        get32(head + 80) != 128 || get32(head + 84) != 128 || inner_crc32(scratch + 1024, 16384, 0) != get32(head + 88)) return INNER_NO_USB;
    for (n = 0; n < 2; ++n) {
        const uint8_t *entry = scratch + 1024 + (2 + n) * 128;
        const uint64_t last = get64(entry + 40);
        first[n] = get64(entry + 32);
        if (!same(entry, raw, 16) || !first[n] || first[n] % 8 || last < first[n] || last - first[n] + 1 != size[n] || last >= sectors) return INNER_NO_USB;
    }
    if (io->read(io->ctx, first[0] / 8, 1, scratch) || io->read(io->ctx, first[1] / 8, 1, scratch + INNER_BLOCK) || !same(scratch, log_, 8) ||
        !same(scratch, scratch + INNER_BLOCK, INNER_BLOCK)) return INNER_NO_USB;
    *logs = first[1] / 8;
    return INNER_OK;
}
