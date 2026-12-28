/* SPDX-License-Identifier: GPL-2.0-only */
/* See surface_camera.h. */
#include "surface_camera.h"
#include "SurfaceCameraTables.h"

static uint32_t rd(struct cam_io *io, uint32_t at) { return io->rd(io->context, at); }
static void wr(struct cam_io *io, uint32_t at, uint32_t v) { io->wr(io->context, at, v); }
static void change(struct cam_io *io, uint32_t at, uint32_t mask, uint32_t v) { wr(io, at, (rd(io, at) & ~mask) | v); }
static int until(struct cam_io *io, uint32_t at, uint32_t mask, uint32_t v, unsigned us)
{
    for (unsigned t = 0;; t += 5) {
        if ((rd(io, at) & mask) == v) return 1;
        if (t >= us) { io->failed_at = at; return 0; }
        io->wait_us(io->context, 5);
    }
}

/* ---- power and clocks --------------------------------------------------------------------------------------------------------------- */
#define CC(x) (CAM_AT_CLOCKS + (x))

static int pll_on(struct cam_io *io, const struct cam_pll *p)
{
    const uint32_t at = CC(p->at);
    if ((rd(io, at + 0x04) & 1) && (rd(io, at) & 1)) return 1;                          /* running already: others may hang on it */
    wr(io, at + 0x10, p->l | 0x44u << 16);
    wr(io, at + 0x14, p->alpha);
    for (unsigned i = 0; i < 3; ++i) wr(io, at + 0x20 + 4 * i, p->config[i]);
    for (unsigned i = 0; i < 2; ++i) wr(io, at + 0x18 + 4 * i, p->user[i]);
    wr(io, at + 0x2c, 0);
    wr(io, at + 0x30, 0);
    change(io, at, 1, 0);
    wr(io, at + 0x04, 0);                                                               /* standby */
    change(io, at, 4, 4);                                                               /* out of reset */
    wr(io, at + 0x04, 1);                                                               /* run */
    if (!until(io, at, 1u << 31, 1u << 31, 1000)) return 0;
    change(io, at + 0x18, 7, 7);
    change(io, at, 1, 1);
    return 1;
}
static void pll_off(struct cam_io *io, const struct cam_pll *p)
{
    const uint32_t at = CC(p->at);
    change(io, at, 1, 0);
    change(io, at + 0x18, 7, 0);
    wr(io, at + 0x04, 0);
}
static int domain_on(struct cam_io *io, uint32_t domain)
{
    const uint32_t at = CC(domain);
    change(io, at, 0xfff006, 2u << 20 | 2u << 16 | 0xfu << 12);
    change(io, at, 1, 0);
    if (!until(io, at + 4, 1u << 16, 1u << 16, 2000)) return 0;
    io->wait_us(io->context, 1);
    change(io, at, 1u << 11, 1u << 11);
    return 1;
}
static int source(struct cam_io *io, const struct cam_source *s)
{
    const uint32_t at = CC(s->at);
    change(io, at, 2, 2);                                                               /* kept running while it changes */
    if (!until(io, at, 1u << 31, 0, 500)) { change(io, at, 2, 0); return 0; }
    wr(io, at + 4, s->config);
    change(io, at, 1, 1);
    const int taken = until(io, at, 1, 0, 500);
    change(io, at, 2, 0);
    return taken;
}
static int branch(struct cam_io *io, uint32_t b)
{
    change(io, CC(b), 1, 1);
    return until(io, CC(b), 1u << 31, 0, 200);
}

static const uint32_t branches[] = {
    CAM_BRANCH_CPAS_AHB, CAM_BRANCH_CPAS_FAST_AHB, CAM_BRANCH_CAMNOC_AXI_RT, CAM_BRANCH_CSID, CAM_BRANCH_CSID_CSIPHY_RX,
    CAM_BRANCH_CPAS_IFE_0, CAM_BRANCH_IFE_0_FAST_AHB, CAM_BRANCH_IFE_0,
};
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
enum { HAD_TOP = 1, HAD_WRITER = 2, HAD_PLL0 = 4, HAD_PLL3 = 8 };

int cam_up(struct cam_io *io, uint32_t *had)
{
    const struct cam_source *const sources[] = {&cam_source_slow_ahb, &cam_source_fast_ahb, &cam_source_camnoc_axi_rt, &cam_source_csid, &cam_source_cphy_rx};
    *had = 0;
    io->failed_at = 0;
    change(io, CAM_AT_GCC + CAM_GCC_AHB, 1, 1);
    io->wait_us(io->context, 5);
    if (rd(io, CC(CAM_DOMAIN_TITAN_TOP)) == 0xffffffffu) { io->failed_at = CC(CAM_DOMAIN_TITAN_TOP); return CAM_CLOCK_BLOCK; }
    *had = (rd(io, CC(CAM_DOMAIN_TITAN_TOP)) & 1 ? 0u : HAD_TOP) | (rd(io, CC(CAM_DOMAIN_IFE_0)) & 1 ? 0u : HAD_WRITER) |
           (rd(io, CC(cam_pll0.at)) & 1 ? HAD_PLL0 : 0u) | (rd(io, CC(cam_pll3.at)) & 1 ? HAD_PLL3 : 0u);
    change(io, CC(CAM_ALWAYS_GDSC), 1, 1);
    change(io, CC(CAM_ALWAYS_SLEEP), 1, 1);
    if (!pll_on(io, &cam_pll0) || !pll_on(io, &cam_pll3)) return CAM_PLL;
    if (!domain_on(io, CAM_DOMAIN_TITAN_TOP)) return CAM_DOMAIN;
    change(io, CAM_AT_GCC + CAM_GCC_HF_AXI, 1, 1);
    change(io, CAM_AT_GCC + CAM_GCC_SF_AXI, 1, 1);
    for (unsigned i = 0; i < COUNT(sources); ++i) if (!source(io, sources[i])) return CAM_SOURCE;
    change(io, CC(CAM_BRANCH_CORE_AHB), 1, 1);                                          /* its state bit is not reliable (Linux: a delay instead) */
    io->wait_us(io->context, 10);
    if (!domain_on(io, CAM_DOMAIN_IFE_0)) return CAM_DOMAIN;
    if (!source(io, &cam_source_ife_0)) return CAM_SOURCE;
    for (unsigned i = 0; i < COUNT(branches); ++i) if (!branch(io, branches[i])) return CAM_BRANCH;
    change(io, CC(CAM_BRANCH_CAMNOC_AXI_NRT), 1, 1);
    return CAM_OK;
}

void cam_down(struct cam_io *io, uint32_t had)
{
    if (had & HAD_TOP) return;                                                          /* the firmware's: left running */
    change(io, CC(CAM_BRANCH_CAMNOC_AXI_NRT), 1, 0);
    for (unsigned i = COUNT(branches); i--;) change(io, CC(branches[i]), 1, 0);
    if (!(had & HAD_WRITER)) change(io, CC(CAM_DOMAIN_IFE_0), 1, 1);
    change(io, CC(CAM_BRANCH_CORE_AHB), 1, 0);
    change(io, CAM_AT_GCC + CAM_GCC_HF_AXI, 1, 0);
    change(io, CAM_AT_GCC + CAM_GCC_SF_AXI, 1, 0);
    change(io, CC(CAM_DOMAIN_TITAN_TOP), 1, 1);
    io->wait_us(io->context, 500);
    /* A source keeps asking for its generator; they go back to the crystal first. */
    static const struct cam_source *const all[] = {&cam_source_slow_ahb, &cam_source_fast_ahb, &cam_source_camnoc_axi_rt, &cam_source_csid, &cam_source_cphy_rx, &cam_source_ife_0};
    for (unsigned i = 0; i < COUNT(all); ++i) { const struct cam_source crystal = {all[i]->at, 1u << 20}; (void)source(io, &crystal); }
    if (!(had & HAD_PLL3)) pll_off(io, &cam_pll3);
    if (!(had & HAD_PLL0)) pll_off(io, &cam_pll0);
}

/* ---- the I/O memory unit --------------------------------------------------------------------------------------------------------------
 * As the audio processor's streams on this machine (SurfaceAudio.cpp, letThrough()): one entry in the highest free place, passed through.
 * Nothing is written unless the unit is on with plain stream matching and no other entry covers a camera stream. */
int cam_open_iommu(struct cam_io *io, uint32_t *place)
{
    const uint32_t control = rd(io, CAM_AT_IOMMU), id = rd(io, CAM_AT_IOMMU + 0x20), entries = id & 0xff;
    const uint32_t match = 1u << 31 | CAM_STREAM_IGNORE << 16 | CAM_STREAM;
    int found = -1;
    *place = 0xff;
    if (control == 0xffffffffu) return CAM_IOMMU;
    if (control & 1) return CAM_OK;                                                     /* the unit is off: everything passes */
    if ((control >> 3 & 1) || !(id >> 27 & 1) || !entries || entries > 224) return CAM_IOMMU;
    for (uint32_t n = 0; n < entries; ++n) {
        const uint32_t m = rd(io, CAM_AT_IOMMU + 0x800 + 4 * n);
        if (m == 0xffffffffu) return CAM_IOMMU;
        if (!(m >> 31)) { found = (int)n; continue; }
        if (((m & 0x7fff) ^ CAM_STREAM) & ~((m >> 16 & 0x7fff) | CAM_STREAM_IGNORE) & 0x7fff) continue;
        *place = n;
        return m == match && (rd(io, CAM_AT_IOMMU + 0xc00 + 4 * n) >> 16 & 3) == 1 ? CAM_OK : CAM_IOMMU;
    }
    if (found < 0) return CAM_IOMMU;
    *place = (uint32_t)found;
    wr(io, CAM_AT_IOMMU + 0xc00 + 4 * *place, 1u << 16);
    wr(io, CAM_AT_IOMMU + 0x800 + 4 * *place, match);
    return rd(io, CAM_AT_IOMMU + 0x800 + 4 * *place) == match && (rd(io, CAM_AT_IOMMU + 0xc00 + 4 * *place) >> 16 & 3) == 1 ? CAM_OK : CAM_IOMMU;
}

/* ---- decoder and writer ---------------------------------------------------------------------------------------------------------------- */
#define D(x) (CAM_AT_DECODER + (x))
#define W(x) (CAM_AT_WRITER + 0xe00u + 24u * 0x100u + (x))                              /* the writer's client for raw path 0 */
#define RAW10 0x2bu
#define UPDATE (1u << 4 | 1u << 20)                                                     /* raw path 0: registers and addresses taken at the next frame */

struct cam_picture cam_picture_of(uint32_t width, uint32_t height)
{
    struct cam_picture p = {width, height, (width * 10 / 8 + 15) & ~15u, 0};
    p.bytes = p.stride * height;
    return p;
}
static void ask_update(struct cam_io *io, struct cam_run *r) { r->update |= UPDATE; wr(io, D(0x18), r->update); }
static void give(struct cam_io *io, struct cam_run *r, unsigned slot) { wr(io, W(0x04), r->slot[slot]); ask_update(io, r); }

int cam_receive(struct cam_io *io, struct cam_run *r, int from, unsigned link, unsigned lanes)
{
    const struct cam_picture *p = &r->picture;
    if (!p->width || p->width > 0xffff || p->height > 0xffff || p->stride & 15 || !lanes || lanes > 4 || link > 4) return CAM_ARGUMENT;
    for (unsigned i = 0; i < CAM_SLOTS; ++i) if (!r->slot[i] || r->slot[i] & 4095) return CAM_ARGUMENT;
    r->update = 0;
    r->frames = r->starts = r->link_errors = r->violations = 0;
    r->queued[0] = 0;
    r->queued[1] = 1;
    r->waiting = 2;

    /* the decoder from its reset */
    wr(io, D(0x84), 0xffffffffu);
    wr(io, D(0x14), 1);
    wr(io, D(0x0c), 1u << 4 | 1);
    wr(io, D(0x10), 3);
    if (!until(io, D(0x7c), 1, 1, 100000)) return CAM_RESET;
    wr(io, D(0x84), 1);
    wr(io, D(0x14), 1);
    wr(io, D(0xf0), 1u << 23);
    wr(io, D(0x94), 0xffffffffu);
    wr(io, D(0x90), 0xffffffffu);
    wr(io, D(0x80), 0xffffffffu);                                                       /* they are read here, no interrupt is taken by the kernel */

    /* the writer */
    wr(io, D(0x18), 0);
    wr(io, W(0x0c), p->height << 16 | p->stride >> 4);
    wr(io, W(0x10), 0);
    wr(io, W(0x14), p->stride);
    wr(io, W(0x18), 0);
    wr(io, W(0x08), p->bytes);
    wr(io, W(0x60), 1);
    wr(io, W(0x64), 0xffffffffu);
    wr(io, W(0x3c), 1);
    wr(io, W(0x38), 0);
    wr(io, W(0x34), 1);
    wr(io, W(0x30), 0);
    wr(io, CAM_AT_WRITER + 0x34, 0);
    wr(io, CAM_AT_WRITER + 0x38, 0);
    wr(io, CAM_AT_WRITER + 0xc18, 0);
    wr(io, CAM_AT_WRITER + 0xc1c, 0);
    wr(io, W(0x00), 1);
    give(io, r, 0);
    give(io, r, 1);

    /* the decoder: raw path 0 passes the payload on as it comes */
    wr(io, CAM_AT_WRAPPER, 1u << 8 | 1);
    wr(io, D(0x544), 0);
    wr(io, D(0x500), 0xfu << 12 | RAW10 << 16);
    wr(io, D(0x510), 1u | 1u << 2 | 1u << 4 | 0xfu << 5 | 1u << 15);
    wr(io, D(0x54c), 0);
    wr(io, D(0x548), 1);
    wr(io, D(0x504), 0);
    change(io, D(0x500), 1u << 31, 1u << 31);
    uint32_t input = lanes - 1;
    for (unsigned i = 0; i < lanes; ++i) input |= i << (4 + 4 * i);
    input |= from == CAM_FROM_GENERATOR ? 1u << 28 | 1u << 27 : (link + 1) << 20;
    wr(io, D(0x200), input);
    wr(io, D(0x204), 1);
    change(io, D(0xf0), 1u << 12, 1u << 12);
    wr(io, D(0x504), 1);
    return CAM_OK;
}

int cam_poll(struct cam_io *io, struct cam_run *r)
{
    const uint32_t top = rd(io, D(0x7c));
    wr(io, D(0x84), top);
    const uint32_t link = rd(io, D(0x9c));
    wr(io, D(0xa4), link);
    const uint32_t done = rd(io, D(0x8c));
    wr(io, D(0x94), done);
    const uint32_t path = rd(io, D(0xec));
    if (path) wr(io, D(0xf4), path);
    wr(io, D(0x14), 1);
    if (path >> 12 & 1) ++r->starts;
    if (path >> 23 & 1) { r->update &= ~UPDATE; wr(io, D(0x18), r->update); }
    if (rd(io, CAM_AT_WRITER + 0xc64) | rd(io, CAM_AT_WRITER + 0xc70)) ++r->violations;
    if (!(done >> 14 & 1)) return -1;
    const unsigned full = r->queued[0];
    ++r->frames;
    r->queued[0] = r->queued[1];
    r->queued[1] = r->waiting;
    r->waiting = full;                                                                  /* the reader's until the next one is finished */
    give(io, r, r->queued[1]);
    r->link_errors = rd(io, D(0x244)) + rd(io, D(0x248));
    return (int)full;
}

void cam_receive_stop(struct cam_io *io)
{
    wr(io, D(0x504), 0);
    wr(io, W(0x00), 0);
    wr(io, D(0x18), UPDATE);
    change(io, D(0x500), 1u << 31, 0);
    wr(io, D(0x80), 0);
    wr(io, D(0x90), 0);
    wr(io, D(0xf0), 0);
    io->wait_us(io->context, 40000);                                                    /* a picture on its way is finished */
}

/* ---- the chip's own test picture --------------------------------------------------------------------------------------------------------- */
#define G(x) (CAM_AT_GENERATOR + (x))
int cam_generator_start(struct cam_io *io, const struct cam_picture *p, unsigned lanes, uint32_t *version)
{
    if (!lanes || lanes > 4) return CAM_ARGUMENT;
    const uint32_t v = *version = rd(io, G(0));
    if (v < 0x20000000u || v == 0xffffffffu) { io->failed_at = G(0); return CAM_CLOCK_BLOCK; }
    wr(io, G(0x68), 0);
    wr(io, G(0x6c), 0x12345678);
    wr(io, G(0x70), (p->width * 10 * 545 + 8 * lanes * 100 - 1) / (8 * lanes * 100));
    wr(io, G(0x74), p->height / 10);
    wr(io, G(0x78), 0xa00);
    wr(io, G(0x7c), p->width << 16 | p->height);
    wr(io, G(0x80), RAW10);
    wr(io, G(0x84), 8u | 0xbeu << 4 | 2u << (v >= 0x20010000u ? 28 : 20));              /* colour bars, 10 bits */
    const uint32_t control = (lanes - 1) << 4;
    if (v < 0x20020000u) wr(io, G(0x64), control | 1);
    else { wr(io, G(0x64), control); wr(io, G(0x1f4), 1u << 4); }
    return CAM_OK;
}
void cam_generator_stop(struct cam_io *io)
{
    if (rd(io, G(0)) < 0x20020000u) wr(io, G(0x64), 0);
    wr(io, G(0x1f4), 1);
}

/* ---- the link from a sensor --------------------------------------------------------------------------------------------------------------- */
static const struct { unsigned link; struct cam_source timer; uint32_t core, timer_branch; } links[] = {
    {0, {0x150e0, 0x100301}, CAM_BRANCH_CSIPHY0, CAM_BRANCH_CSI0PHYTIMER},
    {4, {0x15124, 0x100301}, CAM_BRANCH_CSIPHY4, CAM_BRANCH_CSI4PHYTIMER},
};
#define TIMER_PS 2500u                                                                  /* 400 MHz */
int cam_link_start(struct cam_io *io, unsigned link, unsigned lanes, uint64_t link_hz, uint32_t *version)
{
    unsigned n = 0;
    while (n < COUNT(links) && links[n].link != link) ++n;
    if (n == COUNT(links) || !lanes || lanes > 4 || link_hz < 80000000 || link_hz > 1600000000) return CAM_ARGUMENT;
    const uint32_t at = CAM_AT_LINK(link), common = at + 0x1000;
    const uint32_t settle = (85000u + 6u * (uint32_t)(1000000000000ull / link_hz / 2)) / TIMER_PS - 6;
    if (!source(io, &links[n].timer)) return CAM_SOURCE;
    if (!branch(io, links[n].core) || !branch(io, links[n].timer_branch)) return CAM_BRANCH;
    wr(io, common, 1);
    io->wait_us(io->context, 5000);
    wr(io, common, 0);
    wr(io, common + 4 * 6, 2);
    *version = 0;
    for (unsigned i = 0; i < 4; ++i) *version |= (rd(io, common + 0xb0 + 4 * (12 + i)) & 0xff) << (8 * i);
    uint32_t on = 1u << 7;
    for (unsigned i = 0; i < lanes; ++i) on |= 1u << (2 * i);
    wr(io, common + 4 * 5, on);
    wr(io, common + 4 * 6, 1);
    wr(io, common + 4 * 7, 2);
    wr(io, common, 0);
    for (unsigned i = 0; i < COUNT(cam_phy_lanes); ++i) {
        wr(io, at + cam_phy_lanes[i].at, cam_phy_lanes[i].settle ? settle : cam_phy_lanes[i].value);
        if (cam_phy_lanes[i].wait_us) io->wait_us(io->context, cam_phy_lanes[i].wait_us);
    }
    for (unsigned i = 11; i < 22; ++i) wr(io, common + 4 * i, 0);
    return CAM_OK;
}
void cam_link_stop(struct cam_io *io, unsigned link)
{
    for (unsigned n = 0; n < COUNT(links); ++n) {
        if (links[n].link != link) continue;
        wr(io, CAM_AT_LINK(link) + 0x1014, 0);
        wr(io, CAM_AT_LINK(link) + 0x1018, 0);
        change(io, CC(links[n].timer_branch), 1, 0);
        change(io, CC(links[n].core), 1, 0);
    }
}

/* ---- the sensor bus ------------------------------------------------------------------------------------------------------------------------- */
#define B(x) (CAM_AT_CCI(bus) + (x))
#define QUEUE(m, q) (0x200 * (m) + 0x100 * (q))
int cam_bus_start(struct cam_io *io, unsigned bus)
{
    if (bus > 1) return CAM_ARGUMENT;
    if (!source(io, bus ? &cam_source_cci_1 : &cam_source_cci_0)) return CAM_SOURCE;
    if (!branch(io, bus ? CAM_BRANCH_CCI_1 : CAM_BRANCH_CCI_0)) return CAM_BRANCH;
    wr(io, B(0xc08), 0xffffffffu);
    wr(io, B(0xc00), 1);
    wr(io, B(0xc04), 0x7fffffffu);                                                      /* read here, no interrupt is taken by the kernel */
    wr(io, B(0x004), 0x0f73f3f7u);
    if (!until(io, B(0xc0c), 1u << 24, 1u << 24, 100000)) return CAM_BUS;
    wr(io, B(0xc08), 1u << 24);
    wr(io, B(0xc00), 1);
    for (unsigned m = 0; m < 2; ++m) {                                                  /* 400 kHz from 37.5 MHz */
        wr(io, B(0x100 + 0x100 * m), 38u << 16 | 56);
        wr(io, B(0x104 + 0x100 * m), 40u << 16 | 40);
        wr(io, B(0x108 + 0x100 * m), 22u << 16 | 35);
        wr(io, B(0x10c + 0x100 * m), 62);
        wr(io, B(0x110 + 0x100 * m), 1u << 8 | 6u << 4 | 3);
    }
    return CAM_OK;
}
static int run(struct cam_io *io, unsigned bus, unsigned m, unsigned q)
{
    const uint32_t mine = m ? 0x60ee6000u | 0x111u << 12 : 0x18000ee6u | 0x111u, errors = m ? 0x60ee6000u : 0x18000ee6u, nobody = m ? 3u << 29 : 3u << 27;
    wr(io, B(0x300 + QUEUE(m, q)), rd(io, B(0x304 + QUEUE(m, q))));
    wr(io, B(0x008), 1u << (m * 2 + q));
    uint32_t s = 0;
    for (unsigned t = 0; t < 100000 && !(s & mine); t += 5) { io->wait_us(io->context, 5); s = rd(io, B(0xc0c)); }
    wr(io, B(0xc08), s);
    wr(io, B(0xc00), 1);
    if (!(s & mine)) return CAM_BUS;
    if (!(s & errors)) return CAM_OK;
    wr(io, B(0x034), 1u << m);                                                          /* halt, then the master's part of the reset */
    if (until(io, B(0xc0c), 1u << (25 + m), 1u << (25 + m), 100000)) {
        wr(io, B(0xc08), 1u << (25 + m));
        wr(io, B(0xc00), 1);
        wr(io, B(0x004), m ? 0x0003f001u : 0x000003f1u);
    }
    return s & nobody ? CAM_NO_ANSWER : CAM_BUS;
}
static void load(struct cam_io *io, unsigned bus, unsigned m, unsigned q, uint32_t word) { wr(io, B(0x310 + QUEUE(m, q)), word); }

int cam_bus_write(struct cam_io *io, unsigned bus, unsigned m, uint8_t address, uint16_t at, uint32_t value, unsigned bytes)
{
    if (bus > 1 || m > 1 || bytes > 4) return CAM_ARGUMENT;
    uint8_t out[8] = {(uint8_t)(9 | (2 + bytes) << 4), (uint8_t)(at >> 8), (uint8_t)at};
    for (unsigned i = 0; i < bytes; ++i) out[3 + i] = (uint8_t)(value >> 8 * (bytes - 1 - i));
    load(io, bus, m, 0, 1u | (address & 0x7fu) << 4);
    for (unsigned i = 0; i < 3 + bytes; i += 4) load(io, bus, m, 0, (uint32_t)out[i] | (uint32_t)out[i + 1] << 8 | (uint32_t)out[i + 2] << 16 | (uint32_t)out[i + 3] << 24);
    load(io, bus, m, 0, 8u | 1u << 8);
    return run(io, bus, m, 0);
}
int cam_bus_read(struct cam_io *io, unsigned bus, unsigned m, uint8_t address, uint16_t at, uint8_t *to, unsigned bytes)
{
    if (!bytes || bytes > 4) return CAM_ARGUMENT;
    int r = cam_bus_write(io, bus, m, address, at, 0, 0);
    if (r) return r;
    load(io, bus, m, 1, 1u | (address & 0x7fu) << 4);
    load(io, bus, m, 1, 10u | bytes << 4);
    r = run(io, bus, m, 1);
    if (r) return r;
    const uint32_t words = rd(io, B(0x11c + 0x100 * m));
    if (words != bytes / 4 + 1) return CAM_BUS;
    uint8_t in[8] = {0};                                                                /* its first byte is the address, not data */
    for (uint32_t i = 0; i < words; ++i) { const uint32_t w = rd(io, B(0x118 + 0x100 * m)); for (unsigned k = 0; k < 4; ++k) in[4 * i + k] = (uint8_t)(w >> 8 * k); }
    for (unsigned i = 0; i < bytes; ++i) to[i] = in[1 + i];
    return CAM_OK;
}

/* ---- the sensors ------------------------------------------------------------------------------------------------------------------------------ */
const struct cam_sensor cam_sensors[CAM_COUNT] = {
    {"OV02C10", 0x560243, 1928, 1092, 1164, 400000000},
    {"OV13B10", 0x560d42, 2104, 1560, 0x63e, 560000000},                                /* two by two pixels put together */
};
static const struct { const struct cam_source *source; uint32_t branch; } clocks[] = {
    {&cam_source_mclk0, CAM_BRANCH_MCLK0}, {&cam_source_mclk1, CAM_BRANCH_MCLK1}, {&cam_source_mclk2, CAM_BRANCH_MCLK2}, {&cam_source_mclk3, CAM_BRANCH_MCLK3},
    {&cam_source_mclk4, CAM_BRANCH_MCLK4},
};
#define PIN(n) (CAM_AT_PINS + 0x1000u * (n))
/* The outputs of the cameras' power chip that the two colour cameras use here, and the one voltage each may have. */
CAM_TABLE uint16_t ldo_millivolt[8] = {0, 1200, 0, 1800, 0, 2800, 1800, 0};
static int plausible(unsigned which, const struct cam_wiring *w)
{
    if (which >= CAM_COUNT || !w) return CAM_ARGUMENT;
    if (!w->known) return CAM_NO_WIRING;
    int own = 0;
    for (unsigned i = 0; i < CAM_RAILS && w->rail[i].name; ++i) {
        const unsigned n = w->rail[i].ldo, mv = w->rail[i].millivolt;
        if (n ? n > 7 || ldo_millivolt[n] != mv : mv < 850 || mv > (w->rail[i].shared ? 3400u : 3000u)) return CAM_ARGUMENT;
        own += !w->rail[i].shared;
    }
    return !own || !w->reset_pin || w->reset_pin > 249 || w->light_pin > 249 || w->enable_pin > 249 || w->bus > 1 || w->master > 1 || !w->address || w->address > 0x7f || w->clock > 4 ||
           (w->link != 0 && w->link != 4) || !(w->lanes == 2 || w->lanes == (which == CAM_FRONT ? 1u : 4u)) ? CAM_ARGUMENT : CAM_OK;
}
/* A pin that the low-power island can own as well says so in bit 11; bit 12 claims it. */
static void pin_as(struct cam_io *io, unsigned n, uint32_t v) { const uint32_t was = rd(io, PIN(n)); wr(io, PIN(n), v | (was & 1u << 11) | (was & 1u << 11) << 1); }
static void pin(struct cam_io *io, unsigned n, int high) { wr(io, PIN(n) + 4, high ? 2 : 0); pin_as(io, n, 1u << 9); }     /* a plain output, 2 mA, no pull */
/* The indicator light alone, and what its pin is set to (configuration word, level word): for the owner to see which pin it is. */
void cam_lamp_look(struct cam_io *io, unsigned n, uint32_t *config, uint32_t *level) { *config = rd(io, PIN(n)); *level = rd(io, PIN(n) + 4); }
void cam_lamp(struct cam_io *io, unsigned n, int on) { if (n && n <= 249) pin(io, n, on); }
static int table(struct cam_io *io, const struct cam_wiring *w, const struct cam_sensor_reg *t, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) { const int r = cam_bus_write(io, w->bus, w->master, (uint8_t)w->address, t[i].at, t[i].value, 1); if (r) { io->failed_at = t[i].at; return r; } }
    return CAM_OK;
}

/* The cameras' own power chip: a PM8010 (Linux: qcom-pm8008.c and qcom-pm8008-regulator.c, with linux-msm's additions for the PM8010), 16-bit
 * registers, its outputs behind the second of its two addresses. An output takes exactly the voltage this board's own tables give it. */
enum { PM_MAIN = 0x08, PM_OUTPUTS = 0x09, PM_WHAT = 0x0104, PM_VOLTAGE = 0x40, PM_MODE = 0x45, PM_ENABLE = 0x46 };
static int pm(struct cam_io *io, unsigned device, unsigned at, const uint8_t *v, unsigned n, uint8_t *in, unsigned got)
{
    uint8_t out[4] = {(uint8_t)(at >> 8), (uint8_t)at};
    for (unsigned i = 0; i < n && i < 2; ++i) out[2 + i] = v[i];
    if (io->supply && !io->supply(io->context, device, out, 2 + n, in, got)) return CAM_OK;
    io->failed_at = at;
    return CAM_SUPPLY;
}
static int supply_open(struct cam_io *io, struct cam_wiring *w)
{
    for (unsigned n = 0; n < (w->enable_pin ? 2u : 1u); ++n) {
        const int high = n ? !w->enable_high : w->enable_high;
        if (w->enable_pin) pin(io, w->enable_pin, high);
        io->wait_us(io->context, 2000);
        w->chip[0] = w->chip[1] = 0;
        if (pm(io, PM_MAIN, PM_WHAT, 0, 0, w->chip, 2)) continue;
        w->enable_high = high;
        w->supplied = w->chip[0] == 0x51 && w->chip[1] == 0x41;
        break;                                                                         /* somebody answered: the pin is right, whoever it is */
    }
    return w->supplied ? CAM_OK : CAM_SUPPLY;
}
static int ldo(struct cam_io *io, unsigned n, unsigned millivolt, int on)
{
    const unsigned at = 0x4000 + 0x100 * (n - 1);
    uint8_t v[2] = {(uint8_t)millivolt, (uint8_t)(millivolt >> 8)}, now[2] = {0, 0};
    int r;
    if (n < 1 || n > 7 || !ldo_millivolt[n] || ldo_millivolt[n] != millivolt) return CAM_ARGUMENT;
    if (on) {
        if ((r = pm(io, PM_OUTPUTS, at + PM_VOLTAGE, v, 2, 0, 0)) || (r = pm(io, PM_OUTPUTS, at + PM_VOLTAGE, 0, 0, now, 2))) return r;
        if (now[0] != v[0] || now[1] != v[1]) { io->failed_at = at + PM_VOLTAGE; return CAM_SUPPLY; }   /* not taken: it is not switched on */
        if ((r = pm(io, PM_OUTPUTS, at + PM_MODE, 0, 0, now, 1))) return r;
        now[0] = (uint8_t)((now[0] & ~7u) | 7u);                                       /* full strength */
        if ((r = pm(io, PM_OUTPUTS, at + PM_MODE, now, 1, 0, 0))) return r;
    }
    if ((r = pm(io, PM_OUTPUTS, at + PM_ENABLE, 0, 0, now, 1))) return r;
    now[0] = (uint8_t)((now[0] & 0x7f) | (on ? 0x80 : 0));
    return pm(io, PM_OUTPUTS, at + PM_ENABLE, now, 1, 0, 0);
}
static int rail(struct cam_io *io, const struct cam_wiring *w, unsigned i, int on)
{
    return w->rail[i].ldo ? ldo(io, w->rail[i].ldo, w->rail[i].millivolt, on) : io->rail(io->context, w->rail[i].name, w->rail[i].millivolt, on) ? CAM_POWER : CAM_OK;
}

void cam_sensor_off(struct cam_io *io, unsigned which, struct cam_wiring *w)
{
    if (plausible(which, w)) return;
    if (w->found) (void)cam_bus_write(io, w->bus, w->master, (uint8_t)w->address, 0x0100, 0, 1);
    w->found = 0;
    pin(io, w->reset_pin, 0);
    io->wait_us(io->context, 1000);
    while (w->on) { --w->on; if (!w->rail[w->on].shared) (void)rail(io, w, w->on, 0); }
    w->supplied = 0;
    if (w->enable_pin) pin(io, w->enable_pin, !w->enable_high);
    change(io, CC(clocks[w->clock].branch), 1, 0);
    if (w->light_pin) pin(io, w->light_pin, 0);                                         /* the light last */
}
static int recognised(struct cam_io *io, unsigned which, struct cam_wiring *w)
{
    static const struct { uint8_t bus, master, sda, scl; } buses[] = {{0, 0, 101, 102}, {1, 0, 105, 106}, {1, 1, 235, 236}};
    unsigned first = 0;
    int r = CAM_NO_ANSWER;
    while (first < COUNT(buses) - 1 && (buses[first].bus != w->bus || buses[first].master != w->master)) ++first;
    for (unsigned n = 0; n < COUNT(buses); ++n) {
        const unsigned k = (first + n) % COUNT(buses);
        uint8_t id[3] = {0};
        pin_as(io, buses[k].sda, 1u << 2 | 3);                                          /* the bus, pulled up, 2 mA */
        pin_as(io, buses[k].scl, 1u << 2 | 3);
        int now = cam_bus_start(io, buses[k].bus);
        if (!now) now = cam_bus_read(io, buses[k].bus, buses[k].master, (uint8_t)w->address, 0x300a, id, 3);
        if (!now && ((uint32_t)id[0] << 16 | (uint32_t)id[1] << 8 | id[2]) != cam_sensors[which].id) now = CAM_WRONG_SENSOR;
        if (!now) { w->bus = buses[k].bus; w->master = buses[k].master; w->found = 1; return CAM_OK; }
        if (r == CAM_NO_ANSWER) r = now;                                                /* the one that says most is reported */
    }
    return r;
}
int cam_sensor_on(struct cam_io *io, unsigned which, struct cam_wiring *w)
{
    int r = plausible(which, w);
    if (r) return r;
    w->found = w->supplied = 0;
    w->on = 0;
    if (w->light_pin) pin(io, w->light_pin, 1);                                         /* the light first: no powered camera without it */
    pin(io, w->reset_pin, 0);
    io->wait_us(io->context, 1000);
    if (!source(io, clocks[w->clock].source)) r = CAM_SOURCE;
    else if (!branch(io, clocks[w->clock].branch)) r = CAM_BRANCH;
    if (!r) pin_as(io, 96 + w->clock, 1u << 2 | 2u << 6);                               /* the clock's pin: its function, 6 mA, no pull */
    for (unsigned i = 0; i < CAM_RAILS && w->rail[i].name && !r; ++i) {
        if (w->rail[i].ldo && !w->supplied) r = supply_open(io, w);
        if (!r) { w->on = i + 1; r = rail(io, w, i, 1); }                               /* counted first: one that failed half way goes off as well */
        if (!r && w->rail[i].after_ms) io->wait_us(io->context, 1000 * w->rail[i].after_ms);
    }
    if (!r) {
        io->wait_us(io->context, 1000);
        pin(io, w->reset_pin, 1);
        io->wait_us(io->context, 10000);
        r = recognised(io, which, w);
    }
    if (r) cam_sensor_off(io, which, w);
    return r;
}
/* Thousandths of the time a picture has, as this sensor's lines. */
uint32_t cam_light_lines(unsigned which, const struct cam_wiring *w, uint32_t permille)
{
    const uint32_t all = cam_sensors[which].frame_lines * (which == CAM_FRONT ? w->lanes : 1);
    return (uint32_t)((uint64_t)all * permille / 1000);
}
int cam_sensor_light(struct cam_io *io, unsigned which, const struct cam_wiring *w, uint32_t lines, uint32_t gain16)
{
    int r = plausible(which, w);
    if (r) return r;
    const uint32_t most = cam_sensors[which].frame_lines * (which == CAM_FRONT ? w->lanes : 1) - 8;
    if (lines < 4) lines = 4;
    if (lines > most) lines = most;
    if (gain16 < 0x10) gain16 = 0x10;
    if (gain16 > 0xf8) gain16 = 0xf8;
    r = which == CAM_FRONT ? cam_bus_write(io, w->bus, w->master, (uint8_t)w->address, 0x3501, lines, 2)
                           : cam_bus_write(io, w->bus, w->master, (uint8_t)w->address, 0x3500, lines, 3);
    return r ? r : cam_bus_write(io, w->bus, w->master, (uint8_t)w->address, 0x3508, gain16 << 4, 2);
}
int cam_sensor_start(struct cam_io *io, unsigned which, const struct cam_wiring *w)
{
    int r = plausible(which, w);
    if (r) return r;
    if (which == CAM_FRONT) {
        r = table(io, w, cam_ov02c10_mode, COUNT(cam_ov02c10_mode));
        if (!r) r = w->lanes == 1 ? table(io, w, cam_ov02c10_1lane, COUNT(cam_ov02c10_1lane)) : table(io, w, cam_ov02c10_2lane, COUNT(cam_ov02c10_2lane));
        /* 2026-12-28, after the owner saw wrong colours from the first run on (build aa133c7): where the picture begins on the sensor.
         * Linux's driver writes these two as a stream starts, with its flip controls at rest (ov02c10.c: ISP_X_WIN_CONTROL and
         * ISP_Y_WIN_CONTROL, both 1), and not in its mode table, which is all this port had taken; its own history says why they
         * matter ("Fix bayer-pattern change after default vflip change": the window's first column and row decide which colour the
         * first pixel sees). Without them the window began where the sensor's reset leaves it, and the pattern this port reads the
         * pictures by (green red / blue green, with these values) need not have been the sensor's. */
        if (!r) r = cam_bus_write(io, w->bus, w->master, (uint8_t)w->address, 0x3810, 1, 2);
        if (!r) r = cam_bus_write(io, w->bus, w->master, (uint8_t)w->address, 0x3812, 1, 2);
    } else {
        r = cam_bus_write(io, w->bus, w->master, (uint8_t)w->address, 0x0103, 1, 1);
        io->wait_us(io->context, 5000);
        if (!r) r = table(io, w, cam_ov13b10_link, COUNT(cam_ov13b10_link));
        if (!r) r = w->lanes == 2 ? table(io, w, cam_ov13b10_2lane, COUNT(cam_ov13b10_2lane)) : table(io, w, cam_ov13b10_4lane, COUNT(cam_ov13b10_4lane));
    }
    if (!r) r = cam_sensor_light(io, which, w, cam_sensors[which].frame_lines / 2, 0x40);
    return r ? r : cam_bus_write(io, w->bus, w->master, (uint8_t)w->address, 0x0100, 1, 1);
}

/* ---- for the log ----------------------------------------------------------------------------------------------------------------------------- */
struct cam_sight cam_sight_of(const volatile uint8_t *b, const struct cam_picture *p, uint8_t fill)
{
    struct cam_sight s = {0, 0, 0, 255, 0};
    uint32_t seen[8] = {0};
    int last = -1;
    const uint32_t middle = p->height / 2 * p->stride;
    for (uint32_t i = 0; i < p->bytes; i += 64) s.untouched += b[i] == fill;
    for (uint32_t x = 0; x + 5 <= p->width * 10 / 8; x += 5) {                          /* the first pixel of every four: one colour of the pattern */
        const uint8_t v = b[middle + x];
        seen[v >> 5] |= 1u << (v & 31);
        if (last >= 0 && (v > last ? v - last : last - v) > 8) ++s.steps;
        last = v;
        if (v < s.lowest) s.lowest = v;
        if (v > s.highest) s.highest = v;
    }
    for (unsigned i = 0; i < 8; ++i) for (uint32_t w = seen[i]; w; w &= w - 1) ++s.levels;
    return s;
}
