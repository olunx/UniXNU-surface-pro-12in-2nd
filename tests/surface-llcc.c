// SPDX-License-Identifier: GPL-2.0-only
// The system cache's look (package/yoga-usb/surface_llcc.c) against a made-up controller: what it reads, what it says, and that an
// unanswered read or another generation ends it.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "surface_llcc.h"
#include "SurfaceLlccTables.h"

struct chip {
    uint32_t version;
    uint32_t state[2], attr[2][4], write_en, write_cacheable, stale;
    unsigned reads, refuse_from;                /* refuse_from: the first read that is not answered (0: all are) */
    uint32_t asked[64];
};

static int
answer(void *context, uint32_t offset, uint32_t *value)
{
    struct chip *chip = context;
    assert(chip->reads < 64 && offset % 4 == 0 && offset < 0x100000);
    chip->asked[chip->reads++] = offset;
    if (chip->refuse_from && chip->reads >= chip->refuse_from) return 1;
    if (offset == SURFACE_LLCC_HW_INFO) { *value = chip->version; return 0; }
    if (offset == SURFACE_LLCC_STATUS0) { *value = 0x77; return 0; }
    if (offset == SURFACE_LLCC_WRS_EN) { *value = chip->write_en; return 0; }
    if (offset == SURFACE_LLCC_WRS_CACHEABLE) { *value = chip->write_cacheable; return 0; }
    if (offset == SURFACE_LLCC_STALE_EN) { *value = chip->stale; return 0; }
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t n = surface_llcc_gpu[i].slice;
        if (offset == SURFACE_LLCC_ACT_STATUS(n)) { *value = chip->state[i]; return 0; }
        const uint32_t at[4] = { SURFACE_LLCC_ATTR0(n), SURFACE_LLCC_ATTR1(n), SURFACE_LLCC_ATTR2(n), SURFACE_LLCC_ATTR3(n) };
        for (unsigned k = 0; k < 4; ++k) if (offset == at[k]) { *value = chip->attr[i][k]; return 0; }
    }
    assert(!"a register the look has no business reading");
    return 1;
}

static unsigned
rows(const struct surface_llcc_seen *seen, char text[4][400])
{
    unsigned count = 0;
    for (unsigned index = 0;;) {
        assert(count < 4);
        const unsigned next = surface_llcc_row(seen, index, text[count], 400);
        assert(strlen(text[count]) < 380);
        ++count;
        if (!next) return count;
        index = next;
    }
}

int
main(void)
{
    /* The table is Linux's for this chip family: slices 9 and 11, the share's words, the registers a slice apart. */
    assert(surface_llcc_gpu[0].slice == 9 && surface_llcc_gpu[1].slice == 11 && surface_llcc_gpu[0].max_kib == 7680 && surface_llcc_gpu[1].max_kib == 512);
    assert(SURFACE_LLCC_ACT_STATUS(9) == 0x9004 && SURFACE_LLCC_ATTR0(9) == 0x41240 && SURFACE_LLCC_ATTR2(11) == 0x412d0 && SURFACE_LLCC_READ_REGION == 0x20600000u);

    struct surface_llcc_seen seen;
    char text[4][400];

    /* A controller as Linux would leave it, both slices in use. */
    struct chip set = { .version = 0x06010000, .state = { 0x11, 0x11 }, .write_en = 1u << 9, .write_cacheable = 1u << 9, .stale = 1u << 9 };
    for (unsigned i = 0; i < 2; ++i) {
        set.attr[i][0] = surface_llcc_gpu[i].attr0, set.attr[i][1] = surface_llcc_gpu[i].attr1, set.attr[i][2] = surface_llcc_gpu[i].attr2;
    }
    surface_llcc_look(answer, &set, &seen);
    assert(seen.fits && !seen.faults && set.reads == 18 && set.asked[0] == SURFACE_LLCC_HW_INFO);
    assert(rows(&seen, text) == 3 && strstr(text[0], "fits") && strstr(text[1], "slice 9 (GPU): state 11, in use") && strstr(text[1], ": the same;") &&
           strstr(text[1], "as Linux") && !strstr(text[1], "not as Linux") && strstr(text[2], "slice 11 (GPU page table walks)") && strstr(text[2], "the same"));

    /* A controller the firmware left alone: nothing in use, no share. */
    struct chip bare = { .version = 0x06000000 };
    surface_llcc_look(answer, &bare, &seen);
    assert(seen.fits && rows(&seen, text) == 3 && strstr(text[1], "not in use") && strstr(text[1], "not the same") && strstr(text[1], "not as Linux"));
    assert(strstr(text[2], "not in use") && strstr(text[2], "not the same") && strstr(text[2], ": as Linux"));     /* the walks' slice has no bits to set */

    /* An older generation, or nothing there: one read and no more. */
    struct chip old = { .version = 0x04010000 };
    surface_llcc_look(answer, &old, &seen);
    assert(!seen.fits && old.reads == 1 && rows(&seen, text) == 1 && strstr(text[0], "not the layout"));
    struct chip none = { .version = 0xffffffff };
    surface_llcc_look(answer, &none, &seen);
    assert(!seen.fits && none.reads == 1);
    struct chip silent = { .version = 0x06000000, .refuse_from = 1 };
    surface_llcc_look(answer, &silent, &seen);
    assert(!seen.fits && seen.faults == 1 && silent.reads == 1 && rows(&seen, text) == 1 && strstr(text[0], "did not answer"));

    /* A read that is not answered part of the way: the look stops with that slice and says so. */
    struct chip half = set;
    half.reads = 0, half.refuse_from = 5;
    surface_llcc_look(answer, &half, &seen);
    assert(seen.fits && seen.faults >= 1 && half.reads <= 10 && rows(&seen, text) == 2 && strstr(text[1], "not answered"));

    printf("PASS: the system cache's look: 18 reads of the controller's read region, the two GPU slices against Linux's table, an end at another generation or an unanswered read\n");
    return 0;
}
