/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_dp_link.h"

static const uint32_t rates[4] = {162, 270, 540, 810};
static const uint8_t codes[4] = {0x06, 0x0a, 0x14, 0x1e};

uint32_t surface_dp_rate_of(uint8_t code)
{
    for (unsigned n = 0; n < 4; n++) if (codes[n] == code) return rates[n];
    return 0;
}
uint8_t surface_dp_code_of(uint32_t rate)
{
    for (unsigned n = 0; n < 4; n++) if (rates[n] == rate) return codes[n];
    return 0;
}

int surface_dp_fits(uint32_t pixel_khz, uint32_t rate, uint32_t lanes)
{
    /* Eight of every ten bits on a lane are the picture's; 0.6 % is kept back for the link's own symbols. */
    if (!pixel_khz || !surface_dp_code_of(rate) || !lanes || lanes > 4) return 0;
    return (uint64_t)pixel_khz * 24u * 1000u <= (uint64_t)rate * 1000u * lanes * 8u * 994u;
}
uint32_t surface_dp_lowest_rate(uint32_t pixel_khz, uint32_t highest, uint32_t lanes)
{
    for (unsigned n = 0; n < 4; n++) if (rates[n] <= highest && surface_dp_fits(pixel_khz, rates[n], lanes)) return rates[n];
    return 0;
}

static unsigned lane_bits(const uint8_t status[6], unsigned lane) { return (status[lane >> 1] >> (4u * (lane & 1u))) & 15u; }

int surface_dp_clock_locked(const uint8_t status[6], unsigned lanes)
{
    if (!lanes || lanes > 4) return 0;
    for (unsigned n = 0; n < lanes; n++) if (!(lane_bits(status, n) & 1u)) return 0;
    return 1;
}
int surface_dp_equalized(const uint8_t status[6], unsigned lanes)
{
    if (!lanes || lanes > 4) return 0;
    for (unsigned n = 0; n < lanes; n++) if ((lane_bits(status, n) & 7u) != 7u) return 0;
    return status[2] & 1u;                          /* and the lanes are aligned with each other */
}
void surface_dp_asked_levels(const uint8_t status[6], unsigned lanes, uint8_t *swing, uint8_t *emphasis)
{
    uint8_t v = 0, p = 0;
    for (unsigned n = 0; n < lanes && n < 4; n++) {
        const unsigned asked = (status[4 + (n >> 1)] >> (4u * (n & 1u))) & 15u;
        if ((asked & 3u) > v) v = (uint8_t)(asked & 3u);
        if ((asked >> 2) > p) p = (uint8_t)(asked >> 2);
    }
    if (p > 3u - v) p = (uint8_t)(3u - v);
    *swing = v;
    *emphasis = p;
}
uint8_t surface_dp_level_byte(uint8_t swing, uint8_t emphasis)
{
    return (uint8_t)((swing & 3u) | (swing >= 3u ? 4u : 0u) | ((emphasis & 3u) << 3) | (emphasis >= 3u ? 0x20u : 0u));
}
int surface_dp_fall_back(int equalizing, const uint8_t status[6], uint32_t *rate, uint32_t highest, unsigned *lanes)
{
    unsigned at = 0;
    while (at < 4 && rates[at] != *rate) at++;
    if (at == 4) return 0;
    if (!equalizing || !surface_dp_clock_locked(status, *lanes)) {
        if (at) { *rate = rates[at - 1]; return 1; }
        /* The lowest rate already: fewer lanes, if the lower half found the clock, and the highest rate again. */
        if (!equalizing && *lanes > 1 && surface_dp_clock_locked(status, *lanes / 2)) { *lanes /= 2; *rate = highest; return 1; }
        return 0;
    }
    if (*lanes > 1) { *lanes /= 2; *rate = highest; return 1; }
    return 0;
}

void surface_dp_pixel_clock(uint32_t pixel_khz, uint32_t source_khz, struct surface_dp_clock *out)
{
    out->m = out->n = 1;
    out->m_reg = out->n_reg = out->d_reg = 0;
    out->divided = 0;
    if (!pixel_khz || !source_khz || pixel_khz >= source_khz) return;
    uint32_t a = pixel_khz, b = source_khz;
    while (b) { const uint32_t r = a % b; a = b; b = r; }
    if (pixel_khz / a <= 0xffffu && source_khz / a <= 0xffffu) {
        out->m = pixel_khz / a;
        out->n = source_khz / a;
    } else {
        /* The nearest fraction with both numbers of 16 bits: every denominator is tried. */
        uint64_t best = ~0ull, best_n = 1;
        out->m = 1;
        out->n = 2;
        for (uint64_t n = 1; n <= 0xffffu; n++) {
            const uint64_t m = (n * pixel_khz + source_khz / 2) / source_khz;
            if (!m || m > 0xffffu) continue;
            const uint64_t have = m * source_khz, want = n * pixel_khz, off = have > want ? have - want : want - have;
            if (off * best_n < best * n) { best = off; best_n = n; out->m = (uint32_t)m; out->n = (uint32_t)n; }
        }
    }
    out->divided = out->m != out->n;
    if (out->divided) {
        const uint32_t twice = 2u * (out->n - out->m), d = out->n < out->m ? out->m : out->n > twice ? twice : out->n;
        out->m_reg = out->m & 0xffffu;
        out->n_reg = ~(out->n - out->m) & 0xffffu;
        out->d_reg = ~d & 0xffffu;
    }
}

void surface_dp_stream_clock(const struct surface_dp_clock *clock, uint32_t rate, uint32_t source_khz, int wide, uint32_t *mvid, uint32_t *nvid)
{
    /* Pixel clock over symbol clock = (source * m / n) / (rate * 1000 kHz). The source is 5/1, 5/2 or 5/3 of the symbol clock, so
     * with five times m above, the number below is n once, twice or three times. */
    uint64_t above = (uint64_t)clock->m * 5u, below = clock->n;
    const uint64_t times = source_khz ? (uint64_t)rate * 1000u * 5u / source_khz : 1;
    if (below < 0x8000u) {                          /* the controller wants the lower word no smaller than this */
        const uint64_t by = 0x8000u / below;
        above *= by;
        below *= by;
    }
    if (wide) above *= 2;
    *mvid = (uint32_t)above;
    *nvid = (uint32_t)(below * (times ? times : 1));
}

static uint64_t fraction(uint64_t above, uint64_t below)            /* 32 bits behind the point */
{
    if (!below) return 0;
    uint64_t whole = above / below, rest = above % below;
    while (rest >> 32) { rest >>= 1; below >>= 1; }
    return (whole << 32) | ((rest << 32) / below);
}
static uint32_t up(uint64_t x) { return (uint32_t)((x + 0xffffffffull) >> 32); }

void surface_dp_transfer_unit(uint32_t pixel_khz, uint32_t width, uint32_t rate, uint32_t lanes, uint32_t *tu, uint32_t *boundary)
{
    *tu = 63;
    *boundary = 0;
    if (!pixel_khz || !width || !rate || !lanes) return;
    const uint32_t link_khz = rate * 1000u;
    const uint64_t share = fraction((uint64_t)pixel_khz * 24u, (uint64_t)link_khz * lanes * 8u);    /* of every unit, how much is picture */
    uint64_t used = share;
    if (width % lanes && used < (1ull << 32)) {
        used = used / 1000u * 1001u;
        if (used > (1ull << 32)) used = 1ull << 32;
    }
    uint32_t size = 64;
    uint64_t least = ~0ull;
    for (uint32_t t = 32; t <= 64; t++) {                           /* the size whose filled part is nearest a whole number */
        const uint64_t filled = used * t, off = ((uint64_t)up(filled) << 32) - filled;
        if (off < least) { least = off; size = t; }
    }
    uint32_t valid = up(used * size);
    if (!valid) valid = 1;
    if (valid > size) valid = size;
    const uint32_t units = width * 3u / valid;
    const uint64_t exact = share * size;
    uint64_t spare = ((uint64_t)valid << 32) > exact ? ((uint64_t)valid << 32) - exact : 0;
    spare *= (uint64_t)units + 1u;
    const uint32_t bytes = spare >= (1ull << 32) ? up(spare) : 0, pixels = (bytes * 8u + 23u) / 24u;
    const uint32_t ahead = pixels ? (uint32_t)(((uint64_t)pixels * link_khz + pixel_khz - 1u) / pixel_khz) : 0;
    uint32_t delay = ahead + size - valid + (uint32_t)((4ull * link_khz + pixel_khz - 1u) / pixel_khz);
    if (delay > 0xffffu) delay = 0xffffu;
    *tu = size - 1u;
    *boundary = valid | delay << 16;
}

void surface_dp_timing(const struct surface_dp_picture *p, struct surface_dp_timing *out)
{
    const uint32_t h_total = (uint32_t)p->width + p->h_blank, v_total = (uint32_t)p->height + p->v_blank;
    const uint32_t h_after = (uint32_t)p->h_blank - p->h_front, v_after = (uint32_t)p->v_blank - p->v_front;    /* from the sync's start to the picture */
    out->total = v_total << 16 | h_total;
    out->start = v_after << 16 | h_after;
    out->sync = (p->v_positive ? 0u : 1u << 31) | (uint32_t)p->v_sync << 16 | (p->h_positive ? 0u : 1u << 15) | p->h_sync;
    out->active = (uint32_t)p->height << 16 | p->width;
    out->hsync_ctl = h_total << 16 | p->h_sync;
    out->vsync_period = v_total * h_total;
    out->vsync_pulse = (uint32_t)p->v_sync * h_total;
    out->display_hctl = (h_total - p->h_front - 1u) << 16 | h_after;
    out->v_start = v_after * h_total + h_after;
    out->v_end = (v_total - p->v_front) * h_total - 1u - p->h_front;
}

uint32_t surface_dp_link_word(unsigned lanes, int enhanced_framing, int alternate_reset)
{
    /* The link's own clock is a quarter of the lane clock (2 << 13); 8 bits a colour (1 << 8); progressive, the stream's clock
     * words fixed and in step with the link (the three lowest bits). */
    return 2u << 13 | 1u << 8 | 7u | (lanes - 1u) << 4 | (enhanced_framing ? 0x40u : 0u) | (alternate_reset ? 0x400u : 0u);
}
