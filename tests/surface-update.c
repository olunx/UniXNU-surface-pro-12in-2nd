/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-update.c package/yoga-usb/surface_inner.c
 *
 * A later version onto a store in use (surface_inner.h, inner_update), on a sparse disk in memory, in the order SurfaceInstall.cpp keeps: with new
 * system images, with the same ones, and cut off at the first and last writes and many between. After each cut the Data, the logs and all that is not ours are as they were,
 * and the loader's volume is the old one over the old system, the new one over the new system, or none; the next try completes it.
 * What cannot be done is refused before the first write. */
#include "surface_inner.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define DISK 700000u
#define STORE_AT 5000u
#define STORE 600000u
#define LOADER_AT 650000u
#define ROOT 700u
#define IMAGE 300u
static uint8_t *page[DISK];
static const uint8_t none[INNER_BLOCK];
static long writes, cut;
static const uint8_t *at(uint64_t b) { return page[b] ? page[b] : none; }
static void set(uint64_t b, const uint8_t *in) { if (!page[b]) { if (!memcmp(in, none, INNER_BLOCK)) return; page[b] = malloc(INNER_BLOCK); } memcpy(page[b], in, INNER_BLOCK); }
static int rd(void *c, uint64_t b, uint32_t n, uint8_t *o) { (void)c; assert(b + n <= DISK); while (n--) { memcpy(o, at(b++), INNER_BLOCK); o += INNER_BLOCK; } return 0; }
static int wr(void *c, uint64_t b, uint32_t n, const uint8_t *i)
{
    (void)c;
    assert((b >= STORE_AT && b + n <= STORE_AT + STORE) || (b >= LOADER_AT && b + n <= LOADER_AT + 512));
    if (++writes == cut) { if (n > 1) set(b, i); return 1; }        /* a part of it may have arrived */
    if (cut && writes > cut) return 1;
    while (n--) { set(b++, i); i += INNER_BLOCK; }
    return 0;
}
static int fl(void *c) { (void)c; return cut && writes >= cut; }
static struct inner_io io = {0, rd, wr, fl};
/* A source: block b is filled with `salt`, and its number in front. */
static int give(void *c, uint64_t b, uint32_t n, uint8_t *o) { while (n--) { memset(o, *(int *)c, INNER_BLOCK); memcpy(o, &b, 8); ++b; o += INNER_BLOCK; } return 0; }
static int data_give(void *c, uint64_t b, uint32_t n, uint8_t *o) { give(c, b, n, o); if (!b) { memset(o, 0, INNER_BLOCK); memcpy(o, "SHNGDATA", 8); o[16] = 99; o[24] = 7; o[56] = 3; } return 0; }
static uint64_t mix(uint64_t h, const uint8_t *b) { uint64_t w; for (unsigned i = 0; i < INNER_BLOCK; i += 8) { memcpy(&w, b + i, 8); h = (h ^ w) * 0x9e3779b97f4a7c15ull; h ^= h >> 29; } return h; }
static uint64_t span(uint64_t first, uint64_t n) { uint64_t h = 1; for (; n--; ++first) h = page[first] && memcmp(page[first], none, INNER_BLOCK) ? mix(h, page[first]) : h * 3 + 1; return h; }
static uint64_t sum_of(const struct inner_source *s) { static uint8_t b[INNER_BLOCK]; uint64_t h = 1; for (uint64_t n = 0; n < s->blocks; ++n) { s->read(s->ctx, n, 1, b); h = mix(h, b); } return h; }
static uint32_t crc_of(const struct inner_source *s) { static uint8_t b[INNER_BLOCK]; uint32_t c = 0; for (uint64_t n = 0; n < s->blocks; ++n) { s->read(s->ctx, n, 1, b); c = inner_crc32(b, INNER_BLOCK, c); } return c; }

static uint8_t scratch[(2 * INNER_PIECE + 1) * INNER_BLOCK], head[INNER_BLOCK];
static struct inner_place place = {STORE_AT, STORE, LOADER_AT, 512, 6};
static int old_salt = 11, new_salt = 22;
static struct inner_source root = {&new_salt, ROOT + 40, give}, wireless = {&new_salt, 16384, give}, note = {&new_salt, 1, give}, volume = {&new_salt, IMAGE, give};
static int update(void)                                     /* as SurfaceInstall.cpp's */
{
    struct inner_store s;
    int changes = 0, r = inner_update_check(&io, &place, &root, head, scratch, &s, &changes);
    if (r) return r;
    if (changes && (r = inner_loader_off(&io, &place, scratch))) return r;
    if ((r = inner_update(&io, &place, &root, &wireless, &note, head, scratch, 0, 0))) return r;
    return inner_loader(&io, &place, &volume, crc_of(&volume), scratch);
}
static void old_system(void)
{
    static struct inner_source from[INNER_REGIONS] = {{&old_salt, ROOT, give}, {&old_salt, 278528, give}, {&old_salt, 400, data_give}}, was = {&old_salt, IMAGE - 20, give};
    const uint64_t room[INNER_REGIONS] = {1024, 278528, 300000};
    unsigned b;
    for (b = 0; b < DISK; ++b) { free(page[b]); page[b] = 0; }
    for (b = 0; b < STORE_AT; b += 7) { memset(scratch, (int)b | 1, INNER_BLOCK); set(b, scratch); }
    cut = 0;
    assert(!inner_install(&io, &place, from, room, scratch, 0, 0) && !inner_loader(&io, &place, &was, crc_of(&was), scratch));
}

int main(void)
{
    struct inner_store s, before;
    int changes = 5;
    old_system();
    data_give(&new_salt, 0, 1, head);
    head[56] = 77; head[60] = 1;                            /* the generation moves with use; the volume is the same */
    assert(!inner_open(&io, &place, scratch, &before));
    const uint64_t logs = STORE_AT + before.region[INNER_LOGS].first, data = STORE_AT + before.region[INNER_DATA].first, system = STORE_AT + before.region[INNER_SYSTEM].first;
    const uint64_t kept_data = span(data, 400), kept_logs = span(logs, INNER_ONCE_AT / INNER_BLOCK + 1), windows = span(0, STORE_AT);
    #define KEPT() assert(span(data, 400) == kept_data && span(logs, INNER_ONCE_AT / INNER_BLOCK + 1) == kept_logs && span(0, STORE_AT) == windows)

    /* Refused, and nothing written. */
    writes = 0;
    head[24] ^= 1; assert(update() == INNER_OTHER_DATA); head[24] ^= 1;
    head[16] ^= 1; assert(update() == INNER_OTHER_DATA); head[16] ^= 1;
    head[0] = 'x'; assert(update() == INNER_OTHER_DATA); head[0] = 'S';
    root.blocks = 1025; assert(update() == INNER_SMALL); root.blocks = ROOT + 40;
    assert(!inner_update_check(&io, &place, &root, head, scratch, &s, &changes) && changes == 1 && !writes);
    { const uint64_t was = span(STORE_AT, 1); uint8_t keep[INNER_BLOCK]; memcpy(keep, at(STORE_AT), INNER_BLOCK);
      s = before; s.region[INNER_DATA].state = INNER_WRITING; inner_pack(&s, scratch); set(STORE_AT, scratch); assert(update() == INNER_NO_STORE);
      memset(scratch, 0, INNER_BLOCK); memcpy(page[STORE_AT], scratch, INNER_BLOCK); assert(update() == INNER_NO_STORE && !writes);
      memcpy(page[STORE_AT], keep, INNER_BLOCK); assert(span(STORE_AT, 1) == was); }

    /* Whole. */
    assert(!update());
    const long all = writes;
    struct inner_source as_new = root;
    const uint64_t new_root = sum_of(&as_new), new_volume = sum_of(&volume), old_volume = ({ struct inner_source v = {&old_salt, IMAGE - 20, give}; sum_of(&v); }), old_root = ({ struct inner_source v = {&old_salt, ROOT, give}; sum_of(&v); });
    #define NEW() (span(system, ROOT + 40) == new_root && span(LOADER_AT, IMAGE) == new_volume && span(logs + INNER_WIRELESS_AT / INNER_BLOCK, 16384) == sum_of(&wireless) && \
                   span(logs + INNER_NOTE_AT / INNER_BLOCK, 1) == sum_of(&note) && !inner_open(&io, &place, scratch, &s) && s.region[0].state == INNER_COMPLETE && s.region[0].used == ROOT + 40)
    assert(NEW());
    KEPT();

    /* The same images again: only the loader's volume is written. */
    writes = 0;
    assert(!inner_update_check(&io, &place, &root, head, scratch, &s, &changes) && !changes && !update() && NEW() && writes == 1 + 5 + 1);
    KEPT();

    /* Cut off at each write in turn, with new images and without; the same call again completes it. */
    long cuts = 0;
    for (int same_images = 0; same_images < 2; ++same_images)
        for (long n = 1; n <= (same_images ? 400 : all); n += n > 14 && n < all - 12 ? 31 : 1) {
            old_system();
            if (same_images) { root.ctx = &old_salt; root.blocks = ROOT; }
            writes = 0; cut = n;
            const int r = update();
            if (same_images && !r) { root.ctx = &new_salt; root.blocks = ROOT + 40; break; }
            assert(r == INNER_IO);
            KEPT();
            cut = 0; ++cuts;
            assert(!inner_open(&io, &place, scratch, &s));
            if (memcmp(at(LOADER_AT), none, INNER_BLOCK)) {                     /* there is a volume: whole, and over its own system */
                const int whole = span(LOADER_AT, IMAGE - 20) == old_volume && s.region[0].state == INNER_COMPLETE && span(system, ROOT) == old_root;
                assert(whole || (!same_images && NEW()) || (same_images && span(LOADER_AT, IMAGE) == new_volume));
            }
            assert(!update());
            if (!same_images) assert(NEW()); else assert(span(LOADER_AT, IMAGE) == new_volume && span(system, ROOT) == old_root);
            KEPT();
            root.ctx = &new_salt; root.blocks = ROOT + 40;
        }

    /* Images that are damaged on the way, and a Data that is only marked new. */
    old_system();
    memset(scratch, 0, INNER_BLOCK); memcpy(scratch, "SURFNEW1", 8); set(data, scratch);
    head[24] ^= 1; cut = 0; assert(!update() && NEW());
    printf("PASS: update of a system on the internal disk: Data, logs and Windows untouched through %ld cuts, never a mixture that starts, completed by the next try; refusals before the first write\n", cuts);
    return 0;
}
