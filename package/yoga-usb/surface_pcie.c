/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_pcie.h"

/* GCC: votes, branches (bit 31: off), power domains (bit 31: on; one vote register for both), resets. TLMM: the pins of this machine's device tree and
 * tables. The modem's lanes are the second half (from 0x10000 on) of a larger PHY with a register layout of its own. */
#define VOTE_NOC 0x62008u
#define COLLAPSE 0x6214cu
#define DBI_SIZE 0xf20u
enum { CLOCKS = 9, NO_PIN = 0xffff };
struct pcie_layout {
    uint32_t vote, domain, domain_phy, collapse, reset, reset_link_down, reset_phy, clkref;
    struct { uint32_t branch, vote, mask; } clocks[CLOCKS];
    struct { uint32_t branch, mask; } pipes[2];
    uint32_t unchecked;                                             /* clocks whose off bit says nothing (Linux: BRANCH_HALT_SKIP); bit 31: both pipes */
    uint16_t power, perst, clkreq;
    uint32_t phy_start, phy_power, phy_status;
    uint32_t dbi, config, bar;                                      /* bus addresses; the translation unit is 4 KiB after the DBI */
};
const struct pcie_layout pcie_port_wireless = {                     /* PCIe 4 */
    0x62030, 0x88004, 0xd3004, 3u << 10, 0x88000, 0x980c0, 0x980cc, 0x4c,
    {{0x82004, VOTE_NOC, 1u << 19}, {0x881d0, VOTE_NOC, 1u << 29}, {0xba4fc, 0x62030, 1u << 16}, {0x88040, 0x62030, 1u << 17},
     {0x88020, 0x62030, 1u << 14}, {0x8801c, 0x62030, 1u << 13}, {0x88030, 0x62030, 1u << 15}, {0xd3030, 0x62030, 1u << 21}, {0x88074, 0x62030, 1u << 20}},
    {{0x88050, 1u << 18}, {0x88064, 1u << 19}}, 0, 117, 146, 147, 0x1444, 0x1440, 0x1414, 0x78000000, 0x78005000, 0x78400000};
const struct pcie_layout pcie_port_modem = {                        /* PCIe 3b, PCI7 in the firmware's tables */
    0x62028, 0x94004, 0x75004, 3u << 6, 0x94000, 0x7a0c0, 0x7a0cc, 0x54,
    {{0x82004, VOTE_NOC, 1u << 19}, {0x941ec, VOTE_NOC, 1u << 28}, {0xba4f4, 0x62028, 1u << 24}, {0x94050, 0x62028, 1u << 25},
     {0x94024, 0x62028, 1u << 22}, {0x9401c, 0x62028, 1u << 21}, {0x94038, 0x62028, 1u << 23}, {0x75034, 0x62028, 1u << 31}, {0x94084, 0x62028, 1u << 28}},
    {{0x94060, 1u << 26}, {0x94074, 1u << 27}}, 1u << 6 | 1u << 31, NO_PIN, 155, 156, 0x1905c, 0x19064, 0x19010, 0x74000000, 0x74100000, 0x74400000};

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
    const struct pcie_layout *l = p->layout;
    /* A domain that is off lost the firmware's PHY settings; it is switched on all the same, and the check below then says so. */
    change(p, PCIE_GCC, COLLAPSE, l->collapse, 0);
    if (!until(p, PCIE_GCC, l->domain, 1u << 31, 1u << 31, 2000) || !until(p, PCIE_GCC, l->domain_phy, 1u << 31, 1u << 31, 2000)) return PCIE_NO_POWER;
    change(p, PCIE_TCSR, l->clkref, 0, 1);
    for (unsigned n = 0; n < CLOCKS; ++n) {
        change(p, PCIE_GCC, l->clocks[n].vote, 0, l->clocks[n].mask);
        if (l->unchecked >> n & 1u) { p->wait_us(p->ctx, 100); continue; }
        if (!until(p, PCIE_GCC, l->clocks[n].branch, 1u << 31, 0, 1000)) {
            p->say(p->ctx, "clock does not run: branch, value", l->clocks[n].branch, rd(p, PCIE_GCC, l->clocks[n].branch), 0, 0);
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
    const struct pcie_layout *l = p->layout;
    const uint32_t supply = l->power * 0x1000u, reset = l->perst * 0x1000u;
    const int has = l->power != NO_PIN;
    p->say(p->ctx, "pins power, reset, clkreq", has ? rd(p, PCIE_TLMM, supply) : ~0u, rd(p, PCIE_TLMM, reset), rd(p, PCIE_TLMM, l->clkreq * 0x1000u),
           (has ? rd(p, PCIE_TLMM, supply + 4) << 8 : 0) | rd(p, PCIE_TLMM, reset + 4));
    if (!pin(p, l->perst, 0)) return PCIE_PINS;
    if (has && !(rd(p, PCIE_TLMM, supply + 4) & 1u) && !pin(p, l->power, 1)) return PCIE_PINS;

    /* The controller from reset (qcom_pcie_init_2_7_0), then its PHY, whose settings survive this reset. */
    change(p, PCIE_GCC, l->reset, 0, 1);
    change(p, PCIE_GCC, l->reset_link_down, 0, 1);
    p->wait_us(p->ctx, 1000);
    change(p, PCIE_GCC, l->reset_link_down, 1, 0);
    change(p, PCIE_GCC, l->reset, 1, 0);
    p->wait_us(p->ctx, 1000);
    wr(p, PCIE_PARF, 0x1000, 4);                            /* root complex */
    change(p, PCIE_PARF, 0x40, 1, 0);
    wr(p, PCIE_PARF, 0x350, l->dbi);                   /* where DBI and the address translation unit are, for the CPU */
    wr(p, PCIE_PARF, 0x354, 0);
    wr(p, PCIE_PARF, 0x634, l->dbi + 0x1000u);
    wr(p, PCIE_PARF, 0x638, 0);
    wr(p, PCIE_PARF, 0x358, 0);
    wr(p, PCIE_PARF, 0x35c, 0x80000000u);
    change(p, PCIE_PARF, 0x00, 1u << 29, 0);
    change(p, PCIE_PARF, 0x174, 0, 1u << 4);
    change(p, PCIE_PARF, 0x1a8, 0, 1u << 31);

    change(p, PCIE_GCC, l->reset_phy, 0, 1);
    p->wait_us(p->ctx, 200);
    for (unsigned n = 0; n < 2; ++n) change(p, PCIE_GCC, l->vote, 0, l->pipes[n].mask);
    change(p, PCIE_GCC, l->reset_phy, 1, 0);
    if (!until(p, PCIE_PHY, l->phy_status, 1u << 7, 0, 10000)) return PCIE_PHY_NOT_READY;
    for (unsigned n = 0; n < 2; ++n)
        if (!(l->unchecked >> 31) && !until(p, PCIE_GCC, l->pipes[n].branch, 1u << 31, 0, 1000)) return PCIE_NO_CLOCK;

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
    if (!pin(p, l->perst, 1)) return PCIE_PINS;
    p->wait_us(p->ctx, 20000);
    change(p, PCIE_PARF, 0x1b0, 0, 1u << 8);
    return p->faults ? PCIE_FAULT : PCIE_OK;
}

static int up(struct pcie_port *p)
{
    const uint32_t cap = capability(p, PCIE_DBI, 0x10);
    return cap && rd(p, PCIE_DBI, cap + 0x10) >> 29 & 1u && !p->faults;
}

/* One half of the larger PHY: how many registers hold something, and a sum to compare the halves by, in its four parts. */
static void survey(struct pcie_port *p, uint32_t half)
{
    static const uint16_t part[][2] = {{0x8000, 0x400}, {0x9000, 0x800}, {0xd000, 0x800}, {0xe800, 0x200}};     /* PLL, control, lanes, their control */
    uint32_t result[4];
    for (unsigned n = 0; n < 4; ++n) {
        uint32_t set = 0, sum = 0;
        for (uint32_t at = 0; at < part[n][1] && !p->faults; at += 4) {
            const uint32_t v = rd(p, PCIE_PHY, half + part[n][0] + at);
            set += v != 0;
            sum = (sum << 5 | sum >> 27) ^ v;
        }
        result[n] = set << 16 | ((sum & 0xffffu) ^ sum >> 16);
    }
    p->say(p->ctx, half ? "lanes of this port, registers set and sum: PLL, control, lanes, lane control" : "lanes of the other half: PLL, control, lanes, lane control", result[0],
           result[1], result[2], result[3]);
}

/* The firmware did not start these lanes. Linux has no settings for them either and counts on the firmware's. What is there is told, and they are started
 * with it as it is: bits 1:0 of the power word on, reset off, bits 1:0 of the start word. 1 when they report ready. */
static int start_lanes(struct pcie_port *p)
{
    const struct pcie_layout *l = p->layout;
    const uint32_t control = l->phy_status - 0x10u;
    p->say(p->ctx, "lanes: shared as (2: two halves), other half's domain, its clock, ready", rd(p, PCIE_TCSR, 0x5000), rd(p, PCIE_GCC, 0x6c004), rd(p, PCIE_GCC, 0xba4f0),
           rd(p, PCIE_PHY, l->phy_status));
    survey(p, 0x10000);
    if (rd(p, PCIE_GCC, 0x6c004) >> 31 && !(rd(p, PCIE_GCC, 0xba4f0) >> 31)) survey(p, 0);
    for (unsigned n = 0; n < 2; ++n) change(p, PCIE_GCC, l->vote, 0, l->pipes[n].mask);
    wr(p, PCIE_PHY, l->phy_power, 3);
    p->wait_us(p->ctx, 200);
    change(p, PCIE_PHY, control + 0x60u, 1, 0);
    change(p, PCIE_PHY, l->phy_start, 0, 3);
    p->wait_us(p->ctx, 2500);
    const int ready = until(p, PCIE_PHY, l->phy_status, 1u << 7, 0, 50000);
    p->say(p->ctx, "lanes started without the firmware: ready, status, start, power", (uint32_t)ready, rd(p, PCIE_PHY, l->phy_status), rd(p, PCIE_PHY, l->phy_start),
           rd(p, PCIE_PHY, l->phy_power));
    return ready;
}

int pcie_card_find(struct pcie_port *p, struct pcie_card *card)
{
    const struct pcie_layout *l = p->layout;
    *card = (struct pcie_card){0};
    p->faults = 0;
    p->say(p->ctx, "at start: domains, votes, collapse", rd(p, PCIE_GCC, l->domain), rd(p, PCIE_GCC, l->domain_phy), rd(p, PCIE_GCC, l->vote), rd(p, PCIE_GCC, COLLAPSE));
    int r = power(p);
    if (r) return p->faults ? PCIE_FAULT : r;
    const uint32_t running = rd(p, PCIE_PHY, l->phy_start), powered = rd(p, PCIE_PHY, l->phy_power);
    p->say(p->ctx, "phy start, power, status, port state", running, powered, rd(p, PCIE_PHY, l->phy_status), rd(p, PCIE_PARF, 0x1b0));
    if (p->faults) return PCIE_FAULT;
    if ((running & 3u) != 3u || (powered & 3u) != 3u) {
        if (l != &pcie_port_modem || !start_lanes(p)) return p->faults ? PCIE_FAULT : PCIE_NO_PHY_SETUP;
    }

    int linked = (l->unchecked >> 31 || !(rd(p, PCIE_GCC, l->pipes[0].branch) >> 31)) && rd(p, PCIE_PARF, 0x1b0) >> 8 & 1u && up(p);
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
    const uint32_t to[] = {0, 4, l->config, 0, l->config + 0xfffffu, 0, 1u << 24, 0};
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
    enum { ROOM = 0x400000, SEEN = 0xa0000000 };
    const uint32_t BAR = p->layout->bar;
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

    if (!translate(p, 0x000, 4, p->layout->config, 0x100000, 1u << 24) || !translate(p, 0x200, 0, BAR, ROOM, BAR)) return PCIE_FAULT;
    wr(p, PCIE_DBI, 0x20, ((BAR + ROOM - 1) & 0xfff00000u) | (BAR >> 16 & 0xfff0u));
    const uint32_t was = rd(p, PCIE_CONFIG, 0x10);
    wr(p, PCIE_CONFIG, 0x10, ~0u);
    const uint32_t mask = rd(p, PCIE_CONFIG, 0x10), size = ~(mask & ~0xfu) + 1;
    if (p->faults) return PCIE_FAULT;
    if (mask & 1u || !size || size & (size - 1) || size > ROOM || size < p->smallest) {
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
