/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-inner.c package/yoga-usb/surface_inner.c */
/* surface_inner.c on a disk in memory that is laid out as the Surface's is after the owner has made room: a Windows boot partition, a
 * reserved one, the Windows volume, the store and loader of this port, the recovery partition. The table is found or refused (each
 * way a table can be wrong), the store is laid out, three sources are copied and read back, and through all of it not one block
 * outside the store changes. Failures of the disk, of a source and of the comparison leave the region marked unfinished. */
#include "surface_inner.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DISK 16384u                                         /* blocks: 64 MiB */
static uint8_t *disk, *before;
static unsigned reads, writes, flushes, fail_read_at, fail_write_at, spoil_at, outside;
static uint64_t allowed_first, allowed_end;

static int rd(void *c, uint64_t block, uint32_t count, uint8_t *out)
{
    (void)c;
    assert(count && count <= INNER_PIECE);
    if (block + count > DISK) return 1;                     /* past the end: the drive says no */
    if (fail_read_at && ++reads == fail_read_at) return 1;
    memcpy(out, disk + block * INNER_BLOCK, (size_t)count * INNER_BLOCK);
    return 0;
}
static int wr(void *c, uint64_t block, uint32_t count, const uint8_t *in)
{
    (void)c;
    assert(count && count <= INNER_PIECE && block + count <= DISK);
    if (block < allowed_first || block + count > allowed_end) { ++outside; return 1; }      /* what the driver below would do */
    if (fail_write_at && ++writes == fail_write_at) return 1;
    memcpy(disk + block * INNER_BLOCK, in, (size_t)count * INNER_BLOCK);
    if (spoil_at && block <= spoil_at && spoil_at < block + count) disk[spoil_at * INNER_BLOCK + 17] ^= 4;       /* a bit that did not stick */
    return 0;
}
static int fl(void *c) { (void)c; ++flushes; return 0; }
static const struct inner_io io = {0, rd, wr, fl};

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static const uint8_t kStore[16] = {0x1e, 0xa7, 0xb3, 0xc7, 0x7d, 0x1d, 0xe0, 0x4e, 0xb6, 0xdc, 0x84, 0xeb, 0xfc, 0x3e, 0x15, 0x63};
static const uint8_t kLoader[16] = {0x42, 0x4a, 0x66, 0x2e, 0x93, 0xac, 0x0c, 0x49, 0xa5, 0xe1, 0x48, 0x9e, 0xd2, 0x2f, 0x39, 0x03};
static const uint8_t kOther[16] = {0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44, 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7};

struct part { const uint8_t *type; uint64_t first, last; };
/* Both copies of the table, as Windows keeps them: entries behind the first header and before the second. */
static void table(const struct part *parts, unsigned count)
{
    uint8_t entries[128 * 128] = {0}, h[INNER_BLOCK];
    for (unsigned n = 0; n < count; ++n) {
        memcpy(entries + 128 * n, parts[n].type, 16);
        entries[128 * n + 16] = (uint8_t)(n + 1);
        put64(entries + 128 * n + 32, parts[n].first);
        put64(entries + 128 * n + 40, parts[n].last);
    }
    for (unsigned copy = 0; copy < 2; ++copy) {
        const uint64_t own = copy ? DISK - 1 : 1, other = copy ? 1 : DISK - 1, at = copy ? DISK - 5 : 2;
        memset(h, 0, sizeof h);
        memcpy(h, "EFI PART", 8);
        put32(h + 8, 0x00010000); put32(h + 12, 92);
        put64(h + 24, own); put64(h + 32, other); put64(h + 40, 6); put64(h + 48, DISK - 6);
        memset(h + 56, 0x77, 16);
        put64(h + 72, at); put32(h + 80, 128); put32(h + 84, 128);
        put32(h + 88, inner_crc32(entries, sizeof entries, 0));
        put32(h + 16, inner_crc32(h, 92, 0));
        memcpy(disk + own * INNER_BLOCK, h, INNER_BLOCK);
        memcpy(disk + at * INNER_BLOCK, entries, sizeof entries);
    }
}
static void resign(uint64_t at)                             /* a header changed by the test gets its checksum again */
{
    uint8_t *h = disk + at * INNER_BLOCK;
    put32(h + 16, 0);
    put32(h + 16, inner_crc32(h, 92, 0));
}
static const struct part kSurface[] = {{kOther, 256, 511}, {kOther, 512, 543}, {kOther, 544, 6143}, {kStore, 6144, 14335}, {kLoader, 14336, 14847}, {kOther, 14848, DISK - 262}};
static void fresh(void)
{
    for (size_t n = 0; n < (size_t)DISK * INNER_BLOCK; ++n) disk[n] = (uint8_t)(n * 2654435761u >> 13);      /* Windows' bytes */
    table(kSurface, 6);
    memcpy(before, disk, (size_t)DISK * INNER_BLOCK);
    reads = writes = flushes = fail_read_at = fail_write_at = spoil_at = outside = 0;
    allowed_first = 6144; allowed_end = 14336;
}
/* Nothing outside the store differs from the fresh disk. */
static int untouched(void)
{
    return !memcmp(disk, before, (size_t)6144 * INNER_BLOCK) && !memcmp(disk + (size_t)14336 * INNER_BLOCK, before + (size_t)14336 * INNER_BLOCK, (size_t)(DISK - 14336) * INNER_BLOCK);
}

static unsigned source_fail;
static int give(void *c, uint64_t block, uint32_t count, uint8_t *out)
{
    const unsigned salt = *(const unsigned *)c;
    if (source_fail && block + count > source_fail) return 1;
    for (uint64_t n = 0; n < (uint64_t)count * INNER_BLOCK; ++n) out[n] = (uint8_t)((block * INNER_BLOCK + n) * 31 + salt);
    return 0;
}
static int holds(const struct inner_store *s, unsigned region, unsigned salt, uint64_t blocks)
{
    const uint8_t *p = disk + (6144 + s->region[region].first) * INNER_BLOCK;
    for (uint64_t n = 0; n < blocks * INNER_BLOCK; ++n) if (p[n] != (uint8_t)(n * 31 + salt)) return 0;
    return 1;
}
static unsigned calls;
static uint64_t last_done[INNER_REGIONS];
static void progress(void *c, unsigned region, uint64_t done) { (void)c; ++calls; assert(done > last_done[region]); last_done[region] = done; }

/* A source that changes under the copy. */
#define LIVE 3000u
static struct { uint8_t *bytes, *then, dirty[LIVE], present[LIVE]; unsigned held, holds, every, stop, writes, burst, refuse, skipped, fail_held, seed; } live;
static void live_write(void)
{
    unsigned n, many = live.burst ? live.burst : 3;
    for (n = 0; n < many; ++n) {
        const unsigned b = live.burst ? n : (live.seed = live.seed * 1664525u + 1013904223u) >> 8 & 2047;
        memset(live.bytes + b * INNER_BLOCK, (int)(live.writes * 7 + n), INNER_BLOCK);
        live.dirty[b] = live.present[b] = 1;
    }
    ++live.writes;
}
static void live_start(void)
{
    if (!live.bytes) { live.bytes = malloc(LIVE * INNER_BLOCK); live.then = malloc(LIVE * INNER_BLOCK); }
    live.held = live.holds = live.every = live.stop = live.writes = live.burst = live.refuse = live.skipped = 0;
    live.seed = 5;
    for (unsigned b = 0; b < LIVE; ++b) { memset(live.bytes + b * INNER_BLOCK, (int)b, INNER_BLOCK); live.dirty[b] = 0; live.present[b] = b < 1500 || b == 2999; }
}
static int live_read(void *c, uint64_t block, uint32_t count, uint8_t *out)
{
    (void)c;
    assert(block + count <= LIVE);
    if (!live.held && live.every && live.writes < live.stop) live_write();          /* just before: what is read may be new, and is marked changed all the same */
    memcpy(out, live.bytes + block * INNER_BLOCK, count * INNER_BLOCK);
    if (!live.held && live.every && live.writes < live.stop) live_write();          /* just after: the copy is old, and must be made again */
    if (live.held && live.fail_held) { reads = 0; fail_read_at = 1; }
    return 0;
}
static int live_run(const uint8_t *set, uint64_t from, uint64_t *block, uint32_t *count)
{
    while (from < LIVE && !set[from]) ++from;
    if (from >= LIVE) return 0;
    *block = from;
    for (*count = 0; *count < INNER_PIECE && from < LIVE && set[from]; ++from) ++*count;
    return 1;
}
static int live_next(void *c, uint64_t *block, uint32_t *count) { (void)c; const uint64_t from = *block; const int r = live_run(live.present, from, block, count); live.skipped += r && *block > from; return r; }
static int live_changed(void *c, uint64_t *block, uint32_t *count)
{
    (void)c;
    if (!live_run(live.dirty, 0, block, count)) return 0;
    memset(live.dirty + *block, 0, *count);                 /* before it is read */
    return 1;
}
static uint64_t live_left(void *c) { (void)c; uint64_t n = 0; for (unsigned b = 0; b < LIVE; ++b) n += live.dirty[b]; return n; }
static int live_hold(void *c, int on)
{
    (void)c;
    if (on && live.refuse) return 1;
    assert(live.held == !on);
    live.held = (unsigned)on;
    if (on) { ++live.holds; memcpy(live.then, live.bytes, LIVE * INNER_BLOCK); }
    return 0;
}

int main(void)
{
    disk = malloc((size_t)DISK * INNER_BLOCK);
    before = malloc((size_t)DISK * INNER_BLOCK);
    uint8_t *scratch = malloc((2 * INNER_PIECE + 1) * INNER_BLOCK);
    struct inner_place place;
    struct inner_store store;
    assert(inner_crc32((const uint8_t *)"123456789", 9, 0) == 0xcbf43926u);

    /* The table as it will be. */
    fresh();
    assert(inner_find(&io, DISK, scratch, &place) == INNER_OK && place.store_first == 6144 && place.store_blocks == 8192 && place.loader_first == 14336 &&
           place.loader_blocks == 512 && place.partitions == 6);
    /* As it is today: nothing of ours. And with the loader's partition alone. */
    fresh(); table(kSurface, 3);
    assert(inner_find(&io, DISK, scratch, &place) == INNER_NONE);
    { const struct part p[] = {{kOther, 256, 511}, {kLoader, 600, 700}}; fresh(); table(p, 2); assert(inner_find(&io, DISK, scratch, &place) == INNER_NONE); }
    /* The store without a loader. */
    { const struct part p[] = {{kOther, 256, 511}, {kStore, 6144, 14335}}; fresh(); table(p, 2);
      assert(inner_find(&io, DISK, scratch, &place) == INNER_OK && !place.loader_blocks && place.store_blocks == 8192); }
    /* Each way a table can be wrong. */
    fresh(); disk[INNER_BLOCK] = 'X'; assert(inner_find(&io, DISK, scratch, &place) == INNER_NO_TABLE);
    fresh(); disk[INNER_BLOCK + 40] ^= 1; assert(inner_find(&io, DISK, scratch, &place) == INNER_BAD_TABLE);                 /* a header's sum */
    fresh(); disk[2 * INNER_BLOCK + 3 * 128 + 32] ^= 1; assert(inner_find(&io, DISK, scratch, &place) == INNER_BAD_TABLE);   /* the entries' sum: the store moved by a block */
    fresh(); disk[(size_t)(DISK - 1) * INNER_BLOCK] = 'X'; assert(inner_find(&io, DISK, scratch, &place) == INNER_TABLES_DIFFER);    /* no second copy */
    fresh(); disk[(size_t)(DISK - 1) * INNER_BLOCK + 88] ^= 1; resign(DISK - 1); assert(inner_find(&io, DISK, scratch, &place) == INNER_TABLES_DIFFER);
    fresh(); disk[(size_t)(DISK - 1) * INNER_BLOCK + 60] ^= 1; resign(DISK - 1); assert(inner_find(&io, DISK, scratch, &place) == INNER_TABLES_DIFFER);  /* another disk's */
    fresh(); put32(disk + INNER_BLOCK + 84, 256); resign(1); assert(inner_find(&io, DISK, scratch, &place) == INNER_BAD_TABLE);
    fresh(); put64(disk + INNER_BLOCK + 24, 2); resign(1); assert(inner_find(&io, DISK, scratch, &place) == INNER_BAD_TABLE);
    fresh(); assert(inner_find(&io, DISK + 8, scratch, &place) != INNER_OK && inner_find(&io, 32, scratch, &place) == INNER_BAD_TABLE);  /* a disk of another size */
    { const struct part p[] = {{kOther, 256, 511}, {kStore, 6144, 8000}, {kStore, 9000, 9999}}; fresh(); table(p, 3); assert(inner_find(&io, DISK, scratch, &place) == INNER_TWICE); }
    { const struct part p[] = {{kStore, 6144, 8000}, {kLoader, 9000, 9100}, {kLoader, 9200, 9300}}; fresh(); table(p, 3); assert(inner_find(&io, DISK, scratch, &place) == INNER_TWICE); }
    { const struct part p[] = {{kOther, 544, 6144}, {kStore, 6144, 14335}}; fresh(); table(p, 2); assert(inner_find(&io, DISK, scratch, &place) == INNER_OUTSIDE); }    /* one block shared */
    { const struct part p[] = {{kStore, 6144, 14335}, {kOther, 14335, 15000}}; fresh(); table(p, 2); assert(inner_find(&io, DISK, scratch, &place) == INNER_OUTSIDE); }
    { const struct part p[] = {{kStore, 6144, 14335}, {kOther, 7000, 7001}}; fresh(); table(p, 2); assert(inner_find(&io, DISK, scratch, &place) == INNER_OUTSIDE); }
    { const struct part p[] = {{kStore, 6144, 14335}, {kLoader, 14000, 14400}}; fresh(); table(p, 2); assert(inner_find(&io, DISK, scratch, &place) == INNER_OUTSIDE); }
    { const struct part p[] = {{kStore, 6144, DISK - 5}}; fresh(); table(p, 1); assert(inner_find(&io, DISK, scratch, &place) == INNER_BAD_TABLE); }      /* into the second copy */
    { const struct part p[] = {{kStore, 4, 14335}}; fresh(); table(p, 1); assert(inner_find(&io, DISK, scratch, &place) == INNER_BAD_TABLE); }            /* into the first */
    { const struct part p[] = {{kStore, 9000, 8000}}; fresh(); table(p, 1); assert(inner_find(&io, DISK, scratch, &place) == INNER_BAD_TABLE); }
    for (unsigned n = 1; n <= 3; ++n) { fresh(); fail_read_at = n; assert(inner_find(&io, DISK, scratch, &place) == INNER_IO); }
    assert(!writes && !flushes && untouched());             /* finding never writes */

    /* Laying out. */
    const uint64_t room[INNER_REGIONS] = {4000, 300, 2000};
    assert(inner_layout(8192, room, &store) == INNER_OK && store.region[0].first == 256 && store.region[0].blocks == 4096 && store.region[1].first == 4352 &&
           store.region[1].blocks == 512 && store.region[2].first == 4864 && store.region[2].blocks == 2048);
    { const uint64_t much[INNER_REGIONS] = {4000, 300, 3329}; assert(inner_layout(8192, much, &store) == INNER_SMALL); }
    { const uint64_t huge[INNER_REGIONS] = {~0ull, 1, 1}; assert(inner_layout(8192, huge, &store) == INNER_SMALL); }
    { const uint64_t none[INNER_REGIONS] = {4000, 0, 2000}; assert(inner_layout(8192, none, &store) == INNER_OK && !store.region[1].blocks && store.region[2].first == 4352); }
    uint8_t block[INNER_BLOCK];
    struct inner_store again;
    assert(inner_layout(8192, room, &store) == INNER_OK);
    store.region[0].state = INNER_COMPLETE; store.region[0].used = 3999;
    inner_pack(&store, block);
    { uint8_t twice[INNER_BLOCK]; assert(inner_unpack(block, 8192, &again) == INNER_OK); inner_pack(&again, twice); assert(!memcmp(block, twice, INNER_BLOCK)); }
    assert(inner_unpack(block, 8191, &again) == INNER_NO_STORE);                         /* the partition is not the size it was made for */
    block[40] ^= 1; assert(inner_unpack(block, 8192, &again) == INNER_NO_STORE); block[40] ^= 1;
    { struct inner_store bad = store; bad.region[2].blocks = 4000; inner_pack(&bad, block); assert(inner_unpack(block, 8192, &again) == INNER_NO_STORE); }  /* past the end */
    { struct inner_store bad = store; bad.region[0].first = 0; inner_pack(&bad, block); assert(inner_unpack(block, 8192, &again) == INNER_NO_STORE); }      /* over the first block */
    { struct inner_store bad = store; bad.region[1].first = 4000; inner_pack(&bad, block); assert(inner_unpack(block, 8192, &again) == INNER_NO_STORE); }   /* into the one before */
    { struct inner_store bad = store; bad.region[0].used = 5000; inner_pack(&bad, block); assert(inner_unpack(block, 8192, &again) == INNER_NO_STORE); }
    { struct inner_store bad = store; bad.region[0].state = 3; inner_pack(&bad, block); assert(inner_unpack(block, 8192, &again) == INNER_NO_STORE); }

    /* A store partition as Windows leaves it is not a store yet. */
    fresh();
    assert(inner_find(&io, DISK, scratch, &place) == INNER_OK && inner_open(&io, &place, scratch, &store) == INNER_NO_STORE);

    /* The copy. Three sources of 3999, 257 and 1 blocks. */
    unsigned salt[INNER_REGIONS] = {3, 50, 111};
    struct inner_source source[INNER_REGIONS] = {{&salt[0], 3999, give}, {&salt[1], 257, give}, {&salt[2], 1, give}};
    assert(inner_install(&io, &place, source, room, scratch, progress, 0) == INNER_OK);
    assert(untouched() && !outside && calls == 63 + 5 + 1 && last_done[0] == 3999 && last_done[1] == 257 && last_done[2] == 1 && flushes >= 7);
    assert(inner_open(&io, &place, scratch, &store) == INNER_OK);
    for (unsigned n = 0; n < INNER_REGIONS; ++n) assert(store.region[n].state == INNER_COMPLETE && store.region[n].used == source[n].blocks && holds(&store, n, salt[n], source[n].blocks));
    /* Blocks of a region behind what was copied keep what was there. */
    assert(!memcmp(disk + (size_t)(6144 + 256 + 3999) * INNER_BLOCK, before + (size_t)(6144 + 256 + 3999) * INNER_BLOCK, INNER_BLOCK));

    /* Again over a complete store, with a source that fails in the second region: the first is complete again, the second and third
     * are marked unfinished, and nothing says "complete" for what is half old. */
    source_fail = 200;
    source[0].blocks = 100;
    assert(inner_install(&io, &place, source, room, scratch, 0, 0) == INNER_SOURCE && untouched());
    assert(inner_open(&io, &place, scratch, &store) == INNER_OK && store.region[0].state == INNER_COMPLETE && store.region[0].used == 100 &&
           store.region[1].state == INNER_WRITING && store.region[2].state == INNER_WRITING);
    source_fail = 0;
    /* A source without blocks leaves its region empty. */
    source[1].blocks = 0;
    assert(inner_install(&io, &place, source, room, scratch, 0, 0) == INNER_OK && inner_open(&io, &place, scratch, &store) == INNER_OK &&
           store.region[1].state == INNER_EMPTY && store.region[2].state == INNER_COMPLETE);
    source[1].blocks = 257; source[0].blocks = 3999;

    /* A block that does not hold what was written: found at once, the region stays unfinished. */
    fresh(); assert(inner_find(&io, DISK, scratch, &place) == INNER_OK);
    spoil_at = 6144 + 256 + 70;
    assert(inner_install(&io, &place, source, room, scratch, 0, 0) == INNER_VERIFY && untouched());
    spoil_at = 0;
    assert(inner_open(&io, &place, scratch, &store) == INNER_OK && store.region[0].state == INNER_WRITING);
    /* The first block itself does not hold. */
    fresh(); spoil_at = 6144;
    assert(inner_install(&io, &place, source, room, scratch, 0, 0) == INNER_VERIFY && untouched());
    /* The disk refuses a write, early and late. */
    for (unsigned at = 1; at < 70; at += 13) {
        fresh(); fail_write_at = at;
        assert(inner_install(&io, &place, source, room, scratch, 0, 0) == INNER_IO && untouched());
        fail_write_at = 0;
        const int opened = inner_open(&io, &place, scratch, &store);
        assert(opened == INNER_NO_STORE || (opened == INNER_OK && store.region[2].state != INNER_COMPLETE));
    }
    /* More than there is room for: refused before the first write. */
    fresh();
    { struct inner_source big[INNER_REGIONS] = {{&salt[0], 4001, give}, {&salt[1], 1, give}, {&salt[2], 1, give}};
      assert(inner_install(&io, &place, big, room, scratch, 0, 0) == INNER_SMALL && !writes && !memcmp(disk, before, (size_t)DISK * INNER_BLOCK)); }
    { const uint64_t much[INNER_REGIONS] = {4000, 300, 4000};
      assert(inner_install(&io, &place, source, much, scratch, 0, 0) == INNER_SMALL && !writes); }
    /* A place that is not the table's: this file's own check, and behind it the driver's. Windows' blocks stay as they were. */
    fresh();
    { struct inner_place wrong = place; wrong.store_first = 544; wrong.store_blocks = 5600;
      const uint64_t little[INNER_REGIONS] = {300, 300, 300};
      struct inner_source one[INNER_REGIONS] = {{&salt[2], 1, give}, {&salt[2], 1, give}, {&salt[2], 1, give}};
      assert(inner_install(&io, &wrong, one, little, scratch, 0, 0) != INNER_OK && outside == 1 && !memcmp(disk, before, (size_t)DISK * INNER_BLOCK)); }
    /* How a store is divided: 8 GiB more for the system when there is room, the rest to the Data; too small says by how much. */
    { const uint64_t need[INNER_REGIONS] = {5000001, 278528, 17000000}; uint64_t got[INNER_REGIONS], miss;
      assert(inner_rooms(30000000, need, got, &miss) == INNER_OK && !miss && got[0] == 5000192 + 2097152 && got[1] == 278528 && got[2] >= 17000000 + 5000000 && got[2] % 256 == 0);
      struct inner_store s; assert(inner_layout(30000000, got, &s) == INNER_OK && s.region[2].first + s.region[2].blocks <= 30000000);
      assert(inner_rooms(22279424 + 256, need, got, &miss) == INNER_OK && got[0] >= 5000192 && got[2] >= 17000000 && inner_layout(22279424 + 256, got, &s) == INNER_OK);
      assert(inner_rooms(22000000, need, got, &miss) == INNER_SMALL && miss > 278000 && miss < 281000); }

    /* A Data store in use. It is written to while it is copied, by the test's own reads; a page that was never written is skipped. */
    fresh(); assert(inner_find(&io, DISK, scratch, &place) == INNER_OK);
    live_start();
    { struct inner_source used[INNER_REGIONS] = {{&salt[0], 300, give}, {&salt[1], 10, give}, {&live, LIVE, live_read, live_next, live_changed, live_left, live_hold}};
      const uint64_t space[INNER_REGIONS] = {300, 300, LIVE};
      live.every = 1; live.stop = 60000;
      assert(inner_install(&io, &place, used, space, scratch, 0, 0) == INNER_OK && untouched());
      assert(inner_open(&io, &place, scratch, &store) == INNER_OK && store.region[2].state == INNER_COMPLETE && live.held == 0 && live.holds == 1 && live.writes > 100);
      const uint8_t *copy = disk + (6144 + store.region[2].first) * INNER_BLOCK;
      for (unsigned b = 0; b < LIVE; ++b) if (live.present[b]) assert(!memcmp(copy + b * INNER_BLOCK, live.then + b * INNER_BLOCK, INNER_BLOCK));      /* the instant it was held */
      assert(live.skipped);
      /* One that never comes to rest is given up, and not marked complete; so is one that cannot be held. */
      fresh(); live_start(); live.every = 1; live.stop = ~0u; live.burst = 2500;
      assert(inner_install(&io, &place, used, space, scratch, 0, 0) == INNER_BUSY && untouched() && inner_open(&io, &place, scratch, &store) == INNER_OK && store.region[2].state == INNER_WRITING);
      fresh(); live_start(); live.refuse = 1;
      assert(inner_install(&io, &place, used, space, scratch, 0, 0) == INNER_SOURCE && !live.held && inner_open(&io, &place, scratch, &store) == INNER_OK && store.region[2].state == INNER_WRITING);
      /* The disk fails while the source is held: it is let go again. */
      fresh(); live_start(); live.every = 1; live.stop = 100; live.fail_held = 1;
      assert(inner_install(&io, &place, used, space, scratch, 0, 0) == INNER_IO && !live.held && live.holds == 1); live.fail_held = 0; }

    /* The loader's volume: whole, or no volume at all. */
    { struct inner_source image = {&salt[1], 300, give}; uint8_t *want = malloc(300 * INNER_BLOCK); give(&salt[1], 0, 300, want);
      const uint32_t crc = inner_crc32(want, 300 * INNER_BLOCK, 0);
      uint8_t *at = disk + (size_t)14336 * INNER_BLOCK, *was = before + (size_t)14336 * INNER_BLOCK;
      const uint8_t none[INNER_BLOCK] = {0};
      fresh(); allowed_first = 14336; allowed_end = 14848;
      assert(inner_find(&io, DISK, scratch, &place) == INNER_OK && inner_loader(&io, &place, &image, crc, scratch) == INNER_OK && !memcmp(at, want, 300 * INNER_BLOCK));
      assert(!outside && !memcmp(at + 300 * INNER_BLOCK, was + 300 * INNER_BLOCK, 212 * INNER_BLOCK) && !memcmp(disk, before, (size_t)14336 * INNER_BLOCK) &&
             !memcmp(disk + (size_t)14848 * INNER_BLOCK, before + (size_t)14848 * INNER_BLOCK, (size_t)(DISK - 14848) * INNER_BLOCK));
      assert(inner_loader(&io, &place, &image, crc ^ 1, scratch) == INNER_VERIFY && !memcmp(at, none, INNER_BLOCK));
      source_fail = 200; assert(inner_loader(&io, &place, &image, crc, scratch) == INNER_SOURCE && !memcmp(at, none, INNER_BLOCK)); source_fail = 0;
      fresh(); allowed_first = 14336; allowed_end = 14848; spoil_at = 14336 + 130;
      assert(inner_loader(&io, &place, &image, crc, scratch) == INNER_VERIFY && !memcmp(at, none, INNER_BLOCK)); spoil_at = 0;
      fresh(); image.blocks = 513; assert(inner_loader(&io, &place, &image, crc, scratch) == INNER_SMALL && !memcmp(disk, before, (size_t)DISK * INNER_BLOCK));
      place.loader_blocks = 0; image.blocks = 1; assert(inner_loader(&io, &place, &image, crc, scratch) == INNER_SMALL);
      free(want); }
    free(live.bytes); free(live.then);
    free(scratch); free(disk); free(before);
    puts("PASS: internal disk places: the table found and each wrong table refused, the store laid out, three sources copied and read back, a source, the disk and a block failing, and no block outside the store changed; a source in use copied as it was at one instant; the loader's volume whole or not at all");
    return 0;
}
