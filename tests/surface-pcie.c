/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-pcie.c package/yoga-usb/surface_pcie.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_pcie.h"

/* A port that insists on the order: an access to a block without power or clock, to the card without a link or window, ends the test. */
static uint32_t *m[PCIE_BLOCKS];
static const uint32_t size[PCIE_BLOCKS] = {0x1f0000, 0x1000, 0x94000, 0x2000, 0x3000, 0x1000, 0x4000, 0x1000, 0x1000};
static unsigned card, faulty, reads, mastered, phyGood, inbound = 1, stuck, opening;
#define M(b, o) m[b][(o) / 4]
static int domain(void) { return !(M(PCIE_GCC, 0x6214c) & 3u << 10); }
static int vote(unsigned bit) { return M(PCIE_GCC, 0x62030) >> bit & 1u; }
static int pinout(unsigned n) { return (M(PCIE_TLMM, n * 0x1000) & 0x23c) == 0x200 ? M(PCIE_TLMM, n * 0x1000 + 4) >> 1 & 1u : 0; }
static int linked(void) { return card && domain() && vote(18) && pinout(117) && pinout(146) && M(PCIE_PARF, 0x1b0) >> 8 & 1u && M(PCIE_PARF, 0x1000) == 4; }
static void clocked(unsigned b)
{
    if (b == PCIE_PHY || b == PCIE_PARF) assert(domain() && vote(16) && vote(17) && vote(21));
    if (b == PCIE_DBI || b == PCIE_ATU) assert(domain() && vote(14) && vote(13) && vote(18) && !(M(PCIE_GCC, 0x88000) & 1u));
    if (b == PCIE_CONFIG) assert(linked() && M(PCIE_ATU, 4) >> 31 && M(PCIE_ATU, 0) == 4 && M(PCIE_ATU, 0x14) == 1u << 24 && M(PCIE_ATU, 8) == 0x78005000u);
}
static int rd(void *c, unsigned b, uint32_t o, uint32_t *v)
{
    (void)c;
    assert(b < PCIE_BLOCKS && o + 4 <= size[b] && !(o & 3));
    clocked(b);
    if (faulty && ++reads == faulty) return 1;
    *v = M(b, o);
    if (b == PCIE_GCC && (o == 0x88004 || o == 0xd3004)) *v = domain() ? 1u << 31 : 0;
    if (b == PCIE_GCC && o == 0x88050) *v = vote(18) ? 0 : 1u << 31;
    if (b == PCIE_DBI && o == 0x80) *v = linked() ? 1u << 29 | 0x210000 : 0;
    if (b == PCIE_TLMM && (o & 0xfff) == 4) *v = (*v & 2u) | (*v >> 1 & 1u);
    if (b == PCIE_PHY && !phyGood && o >= 0x1440) *v = 0;
    return 0;
}
static void wr(void *c, unsigned b, uint32_t o, uint32_t v)
{
    (void)c;
    assert(b < PCIE_BLOCKS && (b != PCIE_CONFIG || opening) && b != PCIE_PHY && o + 4 <= size[b] && !(o & 3));       /* neither is ever written */
    if (b == PCIE_TLMM) assert(o / 0x1000 == 117 || o / 0x1000 == 146);
    clocked(b);
    if ((b == PCIE_DBI || b == PCIE_CONFIG) && o == 4 && v & 4u) {
        assert(opening && !(M(PCIE_SMMU, 0x24) & 1u) && !(M(PCIE_SMMU, 0x44) & 1u << 20) && M(PCIE_ATU, 0x204) >> 31);
        mastered = 1;
    }
    if (b == PCIE_SMMU && o == 0x20 && !stuck) M(b, 0x24) = v;
    if (b == PCIE_SMMU && o == 0x44) { assert(v >> 31); if (!stuck) M(b, o) = v & ~(1u << 31); return; }
    if (b == PCIE_ATU && !inbound && o >= 0x100 && o < 0x200) return;
    if (b == PCIE_CONFIG && o == 0x10 && v == ~0u) v = 0xffe00004u;
    M(b, o) = v;
}
static void nap(void *c, uint32_t us) { (void)c; (void)us; }
static void say(void *c, const char *w, uint32_t a, uint32_t b, uint32_t d, uint32_t e) { (void)c; (void)w; (void)a; (void)b; (void)d; (void)e; }
static void reset(unsigned pins)
{
    for (unsigned b = 0; b < PCIE_BLOCKS; ++b) { if (!m[b]) m[b] = malloc(size[b]); memset(m[b], 0, size[b]); }
    M(PCIE_GCC, 0x6214c) = 3u << 10 | 1;
    M(PCIE_PHY, 0x1444) = 3; M(PCIE_PHY, 0x1440) = 3;
    M(PCIE_DBI, 4) = 0x100000; M(PCIE_DBI, 0x34) = 0x40; M(PCIE_DBI, 0x40) = 0x7001; M(PCIE_DBI, 0x70) = 0x10;
    if (pins) M(PCIE_TLMM, 117 * 0x1000) = M(PCIE_TLMM, 146 * 0x1000) = 0x200;
    M(PCIE_ATU, 0x14) = 0x1234;
    M(PCIE_CONFIG, 0) = 0x110717cb; M(PCIE_CONFIG, 4) = 0x100000; M(PCIE_CONFIG, 0x34) = 0x40; M(PCIE_CONFIG, 0x40) = 0x5001; M(PCIE_CONFIG, 0x50) = 0x01847005; M(PCIE_CONFIG, 0x70) = 0x10;
    card = phyGood = 1; faulty = reads = 0;
}
int main(void)
{
    struct pcie_port p = {.rd = rd, .wr = wr, .wait_us = nap, .say = say};
    struct pcie_card c;
    reset(1);
    assert(pcie_card_find(&p, &c) == PCIE_OK && c.id == 0x110717cb && c.pcie_cap == 0x70 && c.msi_cap == 0x50 && c.msi_control == 0x184);
    assert(M(PCIE_ATU, 0x14) == 0x1234 && !M(PCIE_ATU, 4) && M(PCIE_GCC, 0x6214c) == 1);
    const uint32_t resets = M(PCIE_GCC, 0x88000);
    M(PCIE_PARF, 0x40) = 0x55;                              /* a second call finds the link and leaves the port alone */
    assert(pcie_card_find(&p, &c) == PCIE_OK && M(PCIE_PARF, 0x40) == 0x55 && !resets);
    reset(0);
    assert(pcie_card_find(&p, &c) == PCIE_PINS && !M(PCIE_TLMM, 146 * 0x1000) && !M(PCIE_GCC, 0x88000));
    p.drive_pins = 1;
    assert(pcie_card_find(&p, &c) == PCIE_OK);
    p.drive_pins = 0;
    reset(1); card = 0;
    assert(pcie_card_find(&p, &c) == PCIE_NO_LINK && !c.id);
    reset(1); phyGood = 0;
    assert(pcie_card_find(&p, &c) == PCIE_NO_PHY_SETUP && !M(PCIE_TLMM, 146 * 0x1000 + 4));
    reset(1); M(PCIE_CONFIG, 0) = ~0u;
    assert(pcie_card_find(&p, &c) == PCIE_NO_CARD);
    unsigned total;
    reset(1); faulty = ~0u; pcie_card_find(&p, &c); total = reads;
    for (unsigned n = 1; n <= total; ++n) { reset(1); faulty = n; assert(pcie_card_find(&p, &c) == PCIE_FAULT); }
    assert(!mastered);
    struct pcie_window win;
    for (unsigned n = 0; n < 4; ++n) {                      /* SMMU on, refusing, open; without an inbound window */
        reset(1);
        inbound = n != 3;
        M(PCIE_SMMU, 0x20) = M(PCIE_SMMU, 0x24) = n == 0 ? 0xd : 0;
        M(PCIE_SMMU, 0x44) = n == 1 ? 1u << 20 | 0x1000 : 0x1000;
        opening = 0;
        assert(pcie_card_find(&p, &c) == PCIE_OK);
        opening = 1;
        mastered = 0;
        assert(pcie_card_open(&p, &c, 0x8c0010000ull, 0x800000, &win) == PCIE_OK && mastered && win.registers == 0x78400000 && win.bytes == 0x200000);
        assert(win.memory == (inbound ? 0xa0000000ull : 0x8c0010000ull) && M(PCIE_CONFIG, 0x10) == 0x78400000 && M(PCIE_CONFIG, 4) == 0x100006);
        if (inbound) assert(M(PCIE_ATU, 0x114) == 0xc0010000 && M(PCIE_ATU, 0x118) == 8 && M(PCIE_ATU, 0x108) == 0xa0000000 && M(PCIE_ATU, 0x110) == 0xa07fffff);
        assert(M(PCIE_DBI, 0x20) == 0x78707840 && M(PCIE_SMMU, 0x44) == 0x1000);
    }
    inbound = 1;
    reset(1); opening = 0; pcie_card_find(&p, &c); opening = 1; stuck = 1; mastered = 0;
    M(PCIE_SMMU, 0x24) = M(PCIE_SMMU, 0x20) = 1;
    assert(pcie_card_open(&p, &c, 0x8c0010000ull, 0x800000, &win) == PCIE_SMMU_STAYS && !mastered);
    assert(pcie_card_open(&p, &c, 0x8c0011000ull, 0x800000, &win) == PCIE_NO_ROOM);
    stuck = 0;
    printf("PASS: PCIe card found, link kept, pins, no link, no settings, no card, a fault at each of %u reads\n", total);
    return 0;
}
