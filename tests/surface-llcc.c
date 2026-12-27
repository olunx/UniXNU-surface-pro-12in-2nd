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

/*
 * A made-up controller for the writing (surface_llcc_start): a few instances, each with its own registers. A write reaches every
 * instance (but "deaf", which takes none, when there is one), a read through read_all is all instances and-ed, through read_any or-ed.
 * Asking for a slice with the trigger sets its state to in use and done, unless "stuck" names it.
 */
struct model {
    uint32_t word[3][0x100000 / 4 / 64];        /* register at offset o: word[.][slot(o)] */
    uint32_t state[3][32];
    int deaf, stuck_slice, never_done, refuse_after, elsewhere;
    unsigned calls, writes, waits;
    uint32_t log[96][2];
};

static unsigned
slot(uint32_t offset)
{
    assert(offset % 4 == 0 && offset >= 0x41000 && offset < 0x43000);
    return (offset - 0x41000) / 4;
}

static int
state_of(uint32_t offset, uint32_t *slice)
{
    if (offset >= 0x40000 || (offset & 0xfff) != 4) return 0;
    *slice = offset >> 12;
    return 1;
}

static int
model_read(struct model *m, uint32_t offset, uint32_t *value, int all)
{
    uint32_t n = 0, v = all ? 0xffffffffu : 0;
    if (m->refuse_after >= 0 && (int)m->calls++ >= m->refuse_after) return 1;
    if (offset == SURFACE_LLCC_HW_INFO) { *value = !all && m->elsewhere ? 0 : SURFACE_LLCC_VERSION_6 | 0x10; return 0; }
    if (offset == SURFACE_LLCC_STATUS0) { *value = 0x40000077; return 0; }       /* four banks */
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t one = state_of(offset, &n) ? m->state[i][n] : m->word[i][slot(offset)];
        v = all ? v & one : v | one;
    }
    *value = v;
    return 0;
}

static int read_all(void *context, uint32_t offset, uint32_t *value) { return model_read(context, offset, value, 1); }
static int read_any(void *context, uint32_t offset, uint32_t *value) { return model_read(context, offset, value, 0); }

static int
model_write(void *context, uint32_t offset, uint32_t value)
{
    struct model *m = context;
    if (m->refuse_after >= 0 && (int)m->calls++ >= m->refuse_after) return 1;
    assert(m->writes < 96);
    m->log[m->writes][0] = offset;
    m->log[m->writes++][1] = value;
    for (int i = 0; i < 3; ++i) {
        if (i == m->deaf) continue;
        if (offset < 0x40000) {
            const uint32_t n = offset >> 12;
            if ((offset & 0xfff) == 0 && (value & SURFACE_LLCC_ASK_TRIGGER) && (int)n != m->stuck_slice) {
                assert(value == (SURFACE_LLCC_ASK | SURFACE_LLCC_ASK_TRIGGER));
                m->state[i][n] = SURFACE_LLCC_ACTIVE | (m->never_done ? 0 : SURFACE_LLCC_ACT_COMPLETE);
            } else if ((offset & 0xfff) == 8) {
                assert(value == SURFACE_LLCC_ASK_CLEAR);
                m->state[i][n] &= ~SURFACE_LLCC_ACT_COMPLETE;
            } else {
                assert((offset & 0xfff) == 0);
            }
        } else {
            m->word[i][slot(offset)] = value;
        }
    }
    return 0;
}

static void model_wait(void *context, unsigned us) { struct model *m = context; assert(us == 10); m->waits++; }

static void
fresh(struct model *m)
{
    memset(m, 0, sizeof(*m));
    m->deaf = m->stuck_slice = m->refuse_after = -1;
    for (unsigned i = 0; i < 3; ++i) {
        for (unsigned n = 0; n < 32; ++n) m->state[i][n] = SURFACE_LLCC_INACTIVE;       /* as the device's look found both slices */
        m->word[i][slot(SURFACE_LLCC_WRS_EN)] = 1u << 3;                                /* another slice's bits stay as they are */
        m->word[i][slot(0x42040)] = 1u << 5 | 1u << 11;
    }
}

static void
writing(void)
{
    const struct surface_llcc_io io = { read_all, read_any, model_write, model_wait, NULL };
    struct surface_llcc_io use = io;
    struct surface_llcc_done done;
    struct model m;

    /* All well: both shares as Linux's table has them, four banks; both slices in use; other slices' bits untouched. */
    fresh(&m); use.context = &m;
    assert(surface_llcc_start(&use, &done) == 0 && done.step == 0 && done.asked == 2 && done.banks == 4);
    for (unsigned i = 0; i < 3; ++i) {
        assert(m.word[i][slot(SURFACE_LLCC_ATTR0(9))] == 0 && m.word[i][slot(SURFACE_LLCC_ATTR1(9))] == 0xfff && m.word[i][slot(SURFACE_LLCC_ATTR2(9))] == 0x1000);
        assert(m.word[i][slot(SURFACE_LLCC_ATTR3(9))] == 7680u * 1024u / 4u / 64u && m.word[i][slot(SURFACE_LLCC_ATTR3(11))] == 512u * 1024u / 4u / 64u);
        assert(m.word[i][slot(SURFACE_LLCC_ATTR2(11))] == 0x1100 && m.word[i][slot(SURFACE_LLCC_ATTR1(11))] == 0xfff);
        assert(m.word[i][slot(SURFACE_LLCC_WRS_EN)] == (1u << 3 | 1u << 9) && m.word[i][slot(SURFACE_LLCC_WRS_CACHEABLE)] == 1u << 9);
        assert(m.word[i][slot(SURFACE_LLCC_STALE_EN)] == 1u << 9 && m.word[i][slot(0x42040)] == (1u << 5 | 1u << 9 | 1u << 11));
        assert(m.word[i][slot(0x42010)] == 0 && m.word[i][slot(0x42018)] == 0 && m.word[i][slot(0x42028)] == 0);
        assert(m.state[i][9] == SURFACE_LLCC_ACTIVE && m.state[i][11] == SURFACE_LLCC_ACTIVE && m.state[i][3] == SURFACE_LLCC_INACTIVE);
    }
    /* Linux's order: a slice's four words, its bits, then the next slice; only then the requests, the data slice first, each as
     * request with trigger, request alone, and the clearing. Slice 11's page-table bit was set already: not written again. */
    assert(m.writes == done.writes && m.writes == 4 + 4 + 4 + 0 + 3 + 3);
    assert(m.log[0][0] == SURFACE_LLCC_ATTR0(9) && m.log[3][0] == SURFACE_LLCC_ATTR3(9) && m.log[4][0] == SURFACE_LLCC_WRS_EN && m.log[7][0] == 0x42040);
    assert(m.log[8][0] == SURFACE_LLCC_ATTR0(11) && m.log[11][0] == SURFACE_LLCC_ATTR3(11));
    assert(m.log[12][0] == SURFACE_LLCC_ACT_CTRL(9) && m.log[12][1] == 3 && m.log[13][0] == SURFACE_LLCC_ACT_CTRL(9) && m.log[13][1] == 2 &&
           m.log[14][0] == SURFACE_LLCC_ACT_CLEAR(9) && m.log[14][1] == 1 && m.log[15][0] == SURFACE_LLCC_ACT_CTRL(11) && m.log[17][0] == SURFACE_LLCC_ACT_CLEAR(11));
    /* A second time: nothing is asked again, the bits are not rewritten. */
    const unsigned before = m.writes;
    assert(surface_llcc_start(&use, &done) == 0 && done.asked == 2 && m.writes == before + 8);

    /* The region for writes does not answer with the controller's generation: nothing is written at all. */
    fresh(&m); m.elsewhere = 1; use.context = &m;
    assert(surface_llcc_start(&use, &done) == 1 && m.writes == 0 && done.wanted == (SURFACE_LLCC_VERSION_6 | 0x10) && done.got == 0);

    /* One instance takes no write: the words read back and-ed differ, and no slice is asked for. */
    fresh(&m); m.deaf = 1; use.context = &m;
    assert(surface_llcc_start(&use, &done) == 3 && done.slice == 9 && done.at == SURFACE_LLCC_ATTR1(9) && done.wanted == 0xfff && done.got == 0 && done.asked == 0);
    for (unsigned k = 0; k < m.writes; ++k) assert(m.log[k][0] >= 0x40000);
    for (unsigned i = 0; i < 3; ++i) assert(m.state[i][9] == SURFACE_LLCC_INACTIVE && m.state[i][11] == SURFACE_LLCC_INACTIVE);

    /* The request is never done, or the slice stays out of use: it stops there and says which slice; the first slice stays as it got. */
    fresh(&m); m.never_done = 1; use.context = &m;
    assert(surface_llcc_start(&use, &done) == 4 && done.slice == 9 && done.asked == 0 && m.waits == 100 && done.polls == 100);
    fresh(&m); m.stuck_slice = 11; use.context = &m;
    assert(surface_llcc_start(&use, &done) == 4 && done.slice == 11 && done.asked == 1);
    for (unsigned i = 0; i < 3; ++i) m.state[i][11] = SURFACE_LLCC_INACTIVE | SURFACE_LLCC_ACT_COMPLETE;
    assert(surface_llcc_start(&use, &done) == 5 && done.slice == 11 && done.asked == 1 && done.got == (SURFACE_LLCC_INACTIVE | SURFACE_LLCC_ACT_COMPLETE));

    /* An unanswered read or write anywhere ends it with step 2, and never with a slice asked for whose share was not read back. */
    for (int after = 0; after < 80; ++after) {
        fresh(&m); m.refuse_after = after; use.context = &m;
        const int step = surface_llcc_start(&use, &done);
        assert(step == 2 || (step == 0 && after > 60));
        if (step == 2) for (unsigned k = 0; k + 1 < m.writes; ++k) assert(m.log[k][0] >= 0x40000 || k >= 12);
        if (after < 2) assert(step == 2 && m.writes == 0);
    }
}

int
main(void)
{
    writing();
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
