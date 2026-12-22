/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_pcie.h"

/* GCC: votes, branches (bit 31: off), power domains (bit 31: on; one vote register for both), resets. */
#define VOTE_NOC 0x62008u
#define VOTE_PORT 0x62030u
#define COLLAPSE 0x6214cu
#define DOMAIN_PORT 0x88004u
#define DOMAIN_PHY 0xd3004u
#define RESET_PORT 0x88000u
#define RESET_LINK_DOWN 0x980c0u
#define RESET_PHY_NOCSR 0x980ccu
#define CLKREF 0x4cu
/* TLMM: the pins of this machine's device tree, and of the seven Glymur boards Linux describes. */
#define PIN_POWER 117u
#define PIN_RESET 146u
#define PIN_CLKREQ 147u
#define PHY_PCS 0x1400u
#define DBI_SIZE 0xf20u

static const struct { uint32_t branch, vote, mask; } clocks[] = {
    {0x82004, VOTE_NOC, 1u << 19}, {0x881d0, VOTE_NOC, 1u << 29}, {0xba4fc, VOTE_PORT, 1u << 16}, {0x88040, VOTE_PORT, 1u << 17},
    {0x88020, VOTE_PORT, 1u << 14}, {0x8801c, VOTE_PORT, 1u << 13}, {0x88030, VOTE_PORT, 1u << 15}, {0xd3030, VOTE_PORT, 1u << 21},
    {0x88074, VOTE_PORT, 1u << 20}};
static const struct { uint32_t branch, mask; } pipes[] = {{0x88050, 1u << 18}, {0x88064, 1u << 19}};

static uint32_t rd(struct pcie_port *p, unsigned block, uint32_t at)
{
    uint32_t v = 0;
    if (p->faults) return 0;
    if (p->rd(p->ctx, block, at, &v)) { ++p->faults; return 0; }
    return v;
}
static void wr(struct pcie_port *p, unsigned block, uint32_t at, uint32_t v) { if (!p->faults) p->wr(p->ctx, block, at, v); }
static void change(struct pcie_port *p, unsigned block, uint32_t at, uint32_t clear, uint32_t set)
{
    const uint32_t v = rd(p, block, at);
    wr(p, block, at, (v & ~clear) | set);
    (void)rd(p, block, at);
}
static int until(struct pcie_port *p, unsigned block, uint32_t at, uint32_t mask, uint32_t want, uint32_t us)
{
    for (uint32_t t = 0; !p->faults; t += 100) {
        if ((rd(p, block, at) & mask) == want) return 1;
        if (t >= us) return 0;
        p->wait_us(p->ctx, 100);
    }
    return 0;
}

static uint32_t capability(struct pcie_port *p, unsigned block, uint32_t id)
{
    if (!(rd(p, block, 4) >> 16 & 0x10u)) return 0;
    uint32_t at = rd(p, block, 0x34) & 0xfcu;
    for (unsigned n = 0; n < 48 && at >= 0x40 && !p->faults; ++n) {
        const uint32_t v = rd(p, block, at);
        if ((v & 0xffu) == id) return at;
        at = v >> 8 & 0xfcu;
    }
    return 0;
}

static int power(struct pcie_port *p)
{
    /* A domain that is off lost the firmware's PHY settings; it is switched on all the same, and the check below then says so. */
    change(p, PCIE_GCC, COLLAPSE, 3u << 10, 0);
    if (!until(p, PCIE_GCC, DOMAIN_PORT, 1u << 31, 1u << 31, 2000) || !until(p, PCIE_GCC, DOMAIN_PHY, 1u << 31, 1u << 31, 2000)) return PCIE_NO_POWER;
    change(p, PCIE_TCSR, CLKREF, 0, 1);
    for (unsigned n = 0; n < sizeof(clocks) / sizeof(clocks[0]); ++n) {
        change(p, PCIE_GCC, clocks[n].vote, 0, clocks[n].mask);
        if (!until(p, PCIE_GCC, clocks[n].branch, 1u << 31, 0, 1000)) {
            p->say(p->ctx, "clock does not run: branch, value", clocks[n].branch, rd(p, PCIE_GCC, clocks[n].branch), 0, 0);
            return PCIE_NO_CLOCK;
        }
    }
    return PCIE_OK;
}

/* Bits 5:2 function (0: plain pin), 9 output; in the second word bit 1 the output level, 0 the input. */
static int pin(struct pcie_port *p, unsigned number, unsigned level)
{
    const uint32_t at = number * 0x1000u, config = rd(p, PCIE_TLMM, at);
    if ((config & 0x23cu) != 0x200u) {
        if (!p->drive_pins) return 0;
        wr(p, PCIE_TLMM, at + 4, level << 1);
        wr(p, PCIE_TLMM, at, (config & ~0x3fu & ~(1u << 12)) | 1u << 9);
    } else wr(p, PCIE_TLMM, at + 4, level << 1);
    (void)rd(p, PCIE_TLMM, at + 4);
    return !p->faults;
}

static int start(struct pcie_port *p)
{
    p->say(p->ctx, "pins power, reset, clkreq", rd(p, PCIE_TLMM, PIN_POWER * 0x1000u), rd(p, PCIE_TLMM, PIN_RESET * 0x1000u), rd(p, PCIE_TLMM, PIN_CLKREQ * 0x1000u),
           rd(p, PCIE_TLMM, PIN_POWER * 0x1000u + 4) << 8 | rd(p, PCIE_TLMM, PIN_RESET * 0x1000u + 4));
    if (!pin(p, PIN_RESET, 0)) return PCIE_PINS;
    if (!(rd(p, PCIE_TLMM, PIN_POWER * 0x1000u + 4) & 1u) && !pin(p, PIN_POWER, 1)) return PCIE_PINS;

    /* The controller from reset (qcom_pcie_init_2_7_0), then its PHY, whose settings survive this reset. */
    change(p, PCIE_GCC, RESET_PORT, 0, 1);
    change(p, PCIE_GCC, RESET_LINK_DOWN, 0, 1);
    p->wait_us(p->ctx, 1000);
    change(p, PCIE_GCC, RESET_LINK_DOWN, 1, 0);
    change(p, PCIE_GCC, RESET_PORT, 1, 0);
    p->wait_us(p->ctx, 1000);
    wr(p, PCIE_PARF, 0x1000, 4);                            /* root complex */
    change(p, PCIE_PARF, 0x40, 1, 0);
    wr(p, PCIE_PARF, 0x350, 0x78000000u);                   /* where DBI and the address translation unit are, for the CPU */
    wr(p, PCIE_PARF, 0x354, 0);
    wr(p, PCIE_PARF, 0x634, 0x78001000u);
    wr(p, PCIE_PARF, 0x638, 0);
    wr(p, PCIE_PARF, 0x358, 0);
    wr(p, PCIE_PARF, 0x35c, 0x80000000u);
    change(p, PCIE_PARF, 0x00, 1u << 29, 0);
    change(p, PCIE_PARF, 0x174, 0, 1u << 4);
    change(p, PCIE_PARF, 0x1a8, 0, 1u << 31);

    change(p, PCIE_GCC, RESET_PHY_NOCSR, 0, 1);
    p->wait_us(p->ctx, 200);
    for (unsigned n = 0; n < 2; ++n) change(p, PCIE_GCC, VOTE_PORT, 0, pipes[n].mask);
    change(p, PCIE_GCC, RESET_PHY_NOCSR, 1, 0);
    if (!until(p, PCIE_PHY, PHY_PCS + 0x14, 1u << 7, 0, 10000)) return PCIE_PHY_NOT_READY;
    for (unsigned n = 0; n < 2; ++n)
        if (!until(p, PCIE_GCC, pipes[n].branch, 1u << 31, 0, 1000)) return PCIE_NO_CLOCK;

    /* The root port (dw_pcie_setup_rc), first speed only: enough to see the card, and without the equalisation of the faster ones. */
    const uint32_t cap = capability(p, PCIE_DBI, 0x10);
    if (!cap) return p->faults ? PCIE_FAULT : PCIE_NO_LINK;
    change(p, PCIE_DBI, 0x8bc, 0, 1);
    change(p, PCIE_DBI, cap + 0x30, 0xf, 1);
    change(p, PCIE_DBI, cap + 0x0c, 0x3ff, 2u << 4 | 1u);
    change(p, PCIE_DBI, 0x710, 1u << 7 | 0x3fu << 16, 1u << 5 | 3u << 16);
    change(p, PCIE_DBI, 0x80c, 0x1f00, 0x100);
    change(p, PCIE_DBI, 0x18, 0xffffff, 0xff0100);
    change(p, PCIE_DBI, 0x04, 0xffff, 0x2);                 /* memory only: no bus mastering */
    change(p, PCIE_DBI, 0x08, 0xffff0000u, 0x06040000u);
    change(p, PCIE_DBI, 0x8bc, 1, 0);

    p->wait_us(p->ctx, 100000);                             /* the card's power and reference clock before its reset ends */
    if (!pin(p, PIN_RESET, 1)) return PCIE_PINS;
    p->wait_us(p->ctx, 20000);
    change(p, PCIE_PARF, 0x1b0, 0, 1u << 8);
    return p->faults ? PCIE_FAULT : PCIE_OK;
}

static int up(struct pcie_port *p)
{
    const uint32_t cap = capability(p, PCIE_DBI, 0x10);
    return cap && rd(p, PCIE_DBI, cap + 0x10) >> 29 & 1u && !p->faults;
}

int pcie_card_find(struct pcie_port *p, struct pcie_card *card)
{
    *card = (struct pcie_card){0};
    p->faults = 0;
    p->say(p->ctx, "at start: domains, votes, collapse", rd(p, PCIE_GCC, DOMAIN_PORT), rd(p, PCIE_GCC, DOMAIN_PHY), rd(p, PCIE_GCC, VOTE_PORT), rd(p, PCIE_GCC, COLLAPSE));
    int r = power(p);
    if (r) return p->faults ? PCIE_FAULT : r;
    const uint32_t running = rd(p, PCIE_PHY, PHY_PCS + 0x44), powered = rd(p, PCIE_PHY, PHY_PCS + 0x40);
    p->say(p->ctx, "phy start, power, status, port state", running, powered, rd(p, PCIE_PHY, PHY_PCS + 0x14), rd(p, PCIE_PARF, 0x1b0));
    if (p->faults) return PCIE_FAULT;
    if ((running & 3u) != 3u || (powered & 3u) != 3u) return PCIE_NO_PHY_SETUP;

    int linked = !(rd(p, PCIE_GCC, pipes[0].branch) >> 31) && rd(p, PCIE_PARF, 0x1b0) >> 8 & 1u && up(p);
    if (!linked) {
        r = start(p);
        if (r) return p->faults ? PCIE_FAULT : r;
        for (unsigned n = 0; n < 100 && !(linked = up(p)) && !p->faults; ++n) p->wait_us(p->ctx, 10000);
        p->say(p->ctx, "link: up, port state, debug", (uint32_t)linked, rd(p, PCIE_PARF, 0x1b0), rd(p, PCIE_DBI, 0x728), rd(p, PCIE_DBI, 0x72c));
    } else p->say(p->ctx, "link: up already", 1, 0, 0, 0);
    if (!linked) return p->faults ? PCIE_FAULT : PCIE_NO_LINK;
    card->link = rd(p, PCIE_DBI, capability(p, PCIE_DBI, 0x10) + 0x10);
    p->wait_us(p->ctx, 100000);                             /* as the PCIe specification asks before the first access */

    /* Window 0 of the translation unit: the configuration space of bus 1. What was in it is put back. */
    static const uint8_t at[] = {0x04, 0x00, 0x08, 0x0c, 0x10, 0x20, 0x14, 0x18};
    static const uint32_t to[] = {0, 4, 0x78005000u, 0, 0x78104fffu, 0, 1u << 24, 0};
    uint32_t was[8];
    for (unsigned n = 0; n < 8; ++n) was[n] = rd(p, PCIE_ATU, at[n]);
    for (unsigned n = 0; n < 8; ++n) wr(p, PCIE_ATU, at[n], to[n]);
    wr(p, PCIE_ATU, 4, 1u << 31);
    if (!until(p, PCIE_ATU, 4, 1u << 31, 1u << 31, 1000)) r = PCIE_FAULT;
    else {
        for (unsigned n = 0; n < 50 && !p->faults; ++n) {   /* a card that is not ready yet answers with all ones or 0x0001 */
            card->id = rd(p, PCIE_CONFIG, 0);
            if (card->id && card->id != ~0u && (card->id & 0xffffu) != 1u) break;
            card->id = 0;
            p->wait_us(p->ctx, 10000);
        }
        r = card->id ? PCIE_OK : PCIE_NO_CARD;
        if (!r) {
            card->class_revision = rd(p, PCIE_CONFIG, 8);
            card->subsystem = rd(p, PCIE_CONFIG, 0x2c);
            card->bar0 = rd(p, PCIE_CONFIG, 0x10);
            card->bar1 = rd(p, PCIE_CONFIG, 0x14);
            card->pcie_cap = (uint16_t)capability(p, PCIE_CONFIG, 0x10);
            card->msi_cap = (uint16_t)capability(p, PCIE_CONFIG, 5);
            if (card->msi_cap) card->msi_control = (uint16_t)(rd(p, PCIE_CONFIG, card->msi_cap) >> 16);
        }
    }
    const uint32_t faults = p->faults;
    p->faults = 0;
    wr(p, PCIE_ATU, 4, 0);
    for (unsigned n = 1; n < 8; ++n) wr(p, PCIE_ATU, at[n], was[n]);
    wr(p, PCIE_ATU, 4, was[0]);
    p->faults += faults;
    return p->faults ? PCIE_FAULT : r;
}

/* One window of the translation unit; inbound ones (from the card) sit 0x100 behind the outbound ones. */
static int translate(struct pcie_port *p, uint32_t at, uint32_t type, uint64_t from, uint32_t bytes, uint64_t to)
{
    const uint64_t last = from + bytes - 1;
    wr(p, PCIE_ATU, at + 0x04, 0);
    wr(p, PCIE_ATU, at + 0x00, type);
    wr(p, PCIE_ATU, at + 0x08, (uint32_t)from);
    wr(p, PCIE_ATU, at + 0x0c, (uint32_t)(from >> 32));
    wr(p, PCIE_ATU, at + 0x10, (uint32_t)last);
    wr(p, PCIE_ATU, at + 0x20, (uint32_t)(last >> 32));
    wr(p, PCIE_ATU, at + 0x14, (uint32_t)to);
    wr(p, PCIE_ATU, at + 0x18, (uint32_t)(to >> 32));
    wr(p, PCIE_ATU, at + 0x04, 1u << 31);
    return until(p, PCIE_ATU, at + 0x04, 1u << 31, 1u << 31, 1000) && rd(p, PCIE_ATU, at + 0x14) == (uint32_t)to && rd(p, PCIE_ATU, at + 0x18) == (uint32_t)(to >> 32);
}

int pcie_card_open(struct pcie_port *p, const struct pcie_card *card, uint64_t physical, uint32_t bytes, struct pcie_window *window)
{
    enum { BAR = 0x78400000, ROOM = 0x400000, SEEN = 0xa0000000 };
    *window = (struct pcie_window){0};
    if (!bytes || physical & 0xffffu || bytes & 0xffffu || bytes > 0x10000000u) return PCIE_NO_ROOM;

    /* SMMUv3: CR0 0x20 (acknowledged at 0x24), what a stream does while it is off: GBPA 0x44, bit 20 abort, bit 31 update. */
    const uint32_t on = rd(p, PCIE_SMMU, 0x20), bypass = rd(p, PCIE_SMMU, 0x44);
    window->smmu = on;
    window->gbpa = bypass;
    if (on & 1u) {
        wr(p, PCIE_SMMU, 0x20, 0);
        if (!until(p, PCIE_SMMU, 0x24, 0xf, 0, 10000)) return p->faults ? PCIE_FAULT : PCIE_SMMU_STAYS;
    }
    if (bypass >> 20 & 1u) {
        if (!until(p, PCIE_SMMU, 0x44, 1u << 31, 0, 10000)) return p->faults ? PCIE_FAULT : PCIE_SMMU_STAYS;
        wr(p, PCIE_SMMU, 0x44, (rd(p, PCIE_SMMU, 0x44) & ~(1u << 20)) | 1u << 31);
        if (!until(p, PCIE_SMMU, 0x44, 1u << 31 | 1u << 20, 0, 10000)) return p->faults ? PCIE_FAULT : PCIE_SMMU_STAYS;
    }

    if (!translate(p, 0x000, 4, 0x78005000u, 0x100000, 1u << 24) || !translate(p, 0x200, 0, BAR, ROOM, BAR)) return PCIE_FAULT;
    wr(p, PCIE_DBI, 0x20, ((BAR + ROOM - 1) & 0xfff00000u) | (BAR >> 16 & 0xfff0u));
    const uint32_t was = rd(p, PCIE_CONFIG, 0x10);
    wr(p, PCIE_CONFIG, 0x10, ~0u);
    const uint32_t mask = rd(p, PCIE_CONFIG, 0x10), size = ~(mask & ~0xfu) + 1;
    if (p->faults) return PCIE_FAULT;
    if (mask & 1u || !size || size & (size - 1) || size > ROOM || size < 0x200000u) {
        wr(p, PCIE_CONFIG, 0x10, was);
        return PCIE_NO_BAR;
    }
    wr(p, PCIE_CONFIG, 0x10, BAR);
    if ((mask & 6u) == 4u) wr(p, PCIE_CONFIG, 0x14, 0);
    if (card->pcie_cap) change(p, PCIE_CONFIG, card->pcie_cap + 0x10u, 3, 0);      /* no power saving of the link while the firmware loads */

    window->registers = BAR;
    window->bytes = size;
    window->pcie_cap = card->pcie_cap;
    window->msi_cap = card->msi_cap;
    window->memory = SEEN;
    if (!translate(p, 0x100, 0, SEEN, bytes, physical)) {
        if (p->faults) return PCIE_FAULT;
        wr(p, PCIE_ATU, 0x104, 0);                          /* no inbound window in this controller: the plain address, then */
        window->memory = physical;
    }
    change(p, PCIE_DBI, 0x04, 0xffff, 6);
    change(p, PCIE_CONFIG, 0x04, 0xffff, 6);
    return p->faults ? PCIE_FAULT : PCIE_OK;
}

const char *pcie_step(int result)
{
    static const char *const text[] = {"card found", "power domain stays off", "a clock does not start", "the firmware left the lanes without settings",
                                       "the firmware left the pins alone", "the lanes do not get ready", "no link", "link, but no answer from a card", "an access faulted",
                                       "no usable register window", "the PCIe SMMU cannot be opened", "memory block not usable"};
    return result >= 0 && result < (int)(sizeof(text) / sizeof(text[0])) ? text[result] : "?";
}
