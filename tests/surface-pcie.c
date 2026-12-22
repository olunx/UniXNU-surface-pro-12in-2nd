/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-pcie.c package/yoga-usb/surface_pcie.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_pcie.h"

/* A port that insists on the order: an access to a block without power or clock, to the card without a link or window, ends the test. */
static uint32_t *m[PCIE_BLOCKS];
static const uint32_t size[PCIE_BLOCKS] = {0x1f0000, 0x6000, 0x9d000, 0x20000, 0x3000, 0x1000, 0x4000, 0x1000, 0x1000};
/* What each port has where, written down a second time: votes are bit numbers (config, aux, PHY aux, slave, q2a, pipe). */
static const struct { uint32_t vote, collapse, domain, domain2, reset, pipe, start, power, status, bus, config, bar, id, clkref, aggregate; uint8_t cfg, aux, phy, slave, q2a, pip; uint16_t supply, perst; } ports[2] = {
    {0x62030, 3u << 10, 0x88004, 0xd3004, 0x88000, 0x88050, 0x1444, 0x1440, 0x1414, 0x78000000, 0x78005000, 0x78400000, 0x110717cb, 0x4c, 29, 16, 17, 21, 14, 13, 18, 117, 146},
    {0x62028, 3u << 6, 0x94004, 0x75004, 0x94000, 0x94060, 0x1905c, 0x19064, 0x19010, 0x74000000, 0x74100000, 0x74400000, 0x030817cb, 0x54, 28, 24, 25, 31, 22, 21, 26, 0, 155}}, *q = ports;
static unsigned lanesStart, card, faulty, reads, mastered, phyGood, inbound = 1, stuck, opening;
#define M(b, o) m[b][(o) / 4]
static int domain(void) { return !(M(PCIE_GCC, 0x6214c) & q->collapse); }
static int vote(unsigned bit) { return M(PCIE_GCC, q->vote) >> bit & 1u; }
static int pinout(unsigned n) { return (M(PCIE_TLMM, n * 0x1000) & 0x23c) == 0x200 ? M(PCIE_TLMM, n * 0x1000 + 4) >> 1 & 1u : 0; }
static int linked(void) { return card && domain() && vote(q->pip) && (!q->supply || pinout(q->supply)) && pinout(q->perst) && M(PCIE_PARF, 0x1b0) >> 8 & 1u && M(PCIE_PARF, 0x1000) == 4; }
static void clocked(unsigned b)
{
    if (b == PCIE_PHY || b == PCIE_PARF) assert(domain() && vote(q->cfg) && vote(q->aux) && vote(q->phy) && M(PCIE_TCSR, q->clkref) & 1u && M(PCIE_GCC, 0x62008) >> q->aggregate & 1u);
    if (b == PCIE_DBI || b == PCIE_ATU) assert(domain() && vote(q->slave) && vote(q->q2a) && vote(q->pip) && !(M(PCIE_GCC, q->reset) & 1u));
    if (b == PCIE_CONFIG) assert(linked() && M(PCIE_ATU, 4) >> 31 && M(PCIE_ATU, 0) == 4 && M(PCIE_ATU, 0x14) == 1u << 24 && M(PCIE_ATU, 8) == q->config);
}
static int rd(void *c, unsigned b, uint32_t o, uint32_t *v)
{
    (void)c;
    assert(b < PCIE_BLOCKS && o + 4 <= size[b] && !(o & 3));
    clocked(b);
    if (faulty && ++reads == faulty) return 1;
    *v = M(b, o);
    if (b == PCIE_GCC && (o == q->domain || o == q->domain2)) *v = domain() ? 1u << 31 : 0;
    if (b == PCIE_GCC && o == q->pipe) *v = q->supply == 0 ? 1u << 31 : vote(q->pip) ? 0 : 1u << 31;
    if (b == PCIE_DBI && o == 0x80) *v = linked() ? 1u << 29 | 0x210000 : 0;
    if (b == PCIE_TLMM && (o & 0xfff) == 4) *v = (*v & 2u) | (*v >> 1 & 1u);
    if (b == PCIE_PHY && !phyGood && o == q->status) *v = lanesStart && (M(b, q->start) & 3) == 3 && M(b, q->power) == 3 ? 0 : 0x80;
    if (b == PCIE_PHY && o < 0x10000 && q != ports) assert(!"the other half is without power");
    return 0;
}
static void wr(void *c, unsigned b, uint32_t o, uint32_t v)
{
    (void)c;
    assert(b < PCIE_BLOCKS && (b != PCIE_CONFIG || opening) && (b != PCIE_PHY || (!phyGood && q != ports && o >= 0x19000 && o < 0x19070)) && o + 4 <= size[b] && !(o & 3));       /* neither is ever written */
    if (b == PCIE_TLMM) assert((q->supply && o / 0x1000 == q->supply) || o / 0x1000 == q->perst);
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
    M(PCIE_GCC, 0x6214c) = q->collapse | 1;
    M(PCIE_PHY, q->start) = 3; M(PCIE_PHY, q->power) = 3;
    M(PCIE_DBI, 4) = 0x100000; M(PCIE_DBI, 0x34) = 0x40; M(PCIE_DBI, 0x40) = 0x7001; M(PCIE_DBI, 0x70) = 0x10;
    if (pins) M(PCIE_TLMM, q->supply * 0x1000) = M(PCIE_TLMM, q->perst * 0x1000) = 0x200;
    M(PCIE_ATU, 0x14) = 0x1234;
    M(PCIE_CONFIG, 0) = q->id; M(PCIE_CONFIG, 4) = 0x100000; M(PCIE_CONFIG, 0x34) = 0x40; M(PCIE_CONFIG, 0x40) = 0x5001; M(PCIE_CONFIG, 0x50) = 0x01847005; M(PCIE_CONFIG, 0x70) = 0x10;
    card = phyGood = 1; faulty = reads = 0;
}
static unsigned all(void)
{
    mastered = opening = 0;
    struct pcie_port p = {.layout = q == ports ? &pcie_port_wireless : &pcie_port_modem, .smallest = 0x200000, .rd = rd, .wr = wr, .wait_us = nap, .say = say};
    struct pcie_card c;
    reset(1);
    assert(pcie_card_find(&p, &c) == PCIE_OK && c.id == q->id && c.pcie_cap == 0x70 && c.msi_cap == 0x50 && c.msi_control == 0x184);
    assert(M(PCIE_ATU, 0x14) == 0x1234 && !M(PCIE_ATU, 4) && M(PCIE_GCC, 0x6214c) == 1);
    const uint32_t resets = M(PCIE_GCC, q->reset);
    M(PCIE_PARF, 0x40) = 0x55;                              /* a second call finds the link and leaves the port alone */
    assert(pcie_card_find(&p, &c) == PCIE_OK && M(PCIE_PARF, 0x40) == 0x55 && !resets);
    reset(0);
    assert(pcie_card_find(&p, &c) == PCIE_PINS && !M(PCIE_TLMM, q->perst * 0x1000) && !M(PCIE_GCC, q->reset));
    p.drive_pins = 1;
    assert(pcie_card_find(&p, &c) == PCIE_OK);
    p.drive_pins = 0;
    reset(1); card = 0;
    assert(pcie_card_find(&p, &c) == PCIE_NO_LINK && !c.id);
    reset(1); phyGood = 0; M(PCIE_PHY, q->start) = M(PCIE_PHY, q->power) = 0;
    assert(pcie_card_find(&p, &c) == PCIE_NO_PHY_SETUP && !M(PCIE_TLMM, q->perst * 0x1000 + 4));
    if (q != ports) {                                       /* the modem's lanes are started here when the firmware did not */
        reset(1); phyGood = 0; lanesStart = 1; M(PCIE_PHY, q->start) = M(PCIE_PHY, q->power) = 0;
        assert(pcie_card_find(&p, &c) == PCIE_OK && M(PCIE_PHY, q->power) == 3);
        lanesStart = 0;
    }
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
        assert(pcie_card_open(&p, &c, 0x8c0010000ull, 0x800000, &win) == PCIE_OK && mastered && win.registers == q->bar && win.bytes == 0x200000);
        assert(win.memory == (inbound ? 0xa0000000ull : 0x8c0010000ull) && M(PCIE_CONFIG, 0x10) == q->bar && M(PCIE_CONFIG, 4) == 0x100006);
        if (inbound) assert(M(PCIE_ATU, 0x114) == 0xc0010000 && M(PCIE_ATU, 0x118) == 8 && M(PCIE_ATU, 0x108) == 0xa0000000 && M(PCIE_ATU, 0x110) == 0xa07fffff);
        assert(M(PCIE_DBI, 0x20) == (0x00700040u | q->bar | q->bar >> 16) && M(PCIE_SMMU, 0x44) == 0x1000);
    }
    inbound = 1;
    reset(1); opening = 0; pcie_card_find(&p, &c); opening = 1; stuck = 1; mastered = 0;
    M(PCIE_SMMU, 0x24) = M(PCIE_SMMU, 0x20) = 1;
    assert(pcie_card_open(&p, &c, 0x8c0010000ull, 0x800000, &win) == PCIE_SMMU_STAYS && !mastered);
    assert(pcie_card_open(&p, &c, 0x8c0011000ull, 0x800000, &win) == PCIE_NO_ROOM);
    stuck = 0;
    return total;
}
int main(void)
{
    const unsigned first = all();
    q = ports + 1;
    const unsigned second = all();
    printf("PASS: both PCIe ports: card found, link kept, pins, no link, no settings, no card, a fault at each of %u and %u reads\n", first, second);
    return 0;
}
