// SPDX-License-Identifier: BSD-2-Clause-Patent
// A sensor's raw picture as a colour picture. Every pixel of the sensor sees one colour, in a pattern of two by two; the other two
// colours of a pixel are the mean of its nearest neighbours that see them. Then the sensor's level for no light is taken off, the
// three colours are weighed so that the picture's mean is grey, and the light is put on a display's curve (sRGB). Whole numbers
// alone, so that the kernel can use it as well as a program. No colour correction for the sensor's own filters: there is no
// measurement of this machine's sensors to take one from, and nothing is made up.
#include "surface_colour.h"

/* sRGB, from light of 1023 to 255, as points with straight lines between (the host test holds it against the curve itself). */
static const uint16_t knots[17][2] = {
    {0, 0}, {4, 13}, {8, 22}, {16, 34}, {32, 49}, {48, 61}, {64, 71}, {96, 86}, {128, 99}, {192, 120}, {256, 137}, {384, 165},
    {512, 188}, {640, 207}, {768, 225}, {896, 241}, {1023, 255},
};

/* The colour (0 red, 1 green, 2 blue) at a place of the pattern: place = (row & 1) * 2 + (column & 1). */
static const uint8_t colour_at[4][4] = {
    [SURFACE_COLOUR_GRBG] = { 1, 0, 2, 1 },
    [SURFACE_COLOUR_RGGB] = { 0, 1, 1, 2 },
    [SURFACE_COLOUR_BGGR] = { 2, 1, 1, 0 },
    [SURFACE_COLOUR_GBRG] = { 1, 2, 0, 1 },
};

/* Pixel x of a row: its upper eight bits are byte x of every five, its lower two are in the fifth. */
static inline uint32_t
pixel(const volatile uint8_t *row, uint32_t x)
{
    const volatile uint8_t *group = row + x / 4u * 5u;
    return (uint32_t)group[x & 3u] << 2 | (group[4] >> ((x & 3u) * 2u) & 3u);
}

void
surface_colour_sites(const struct surface_colour_raw *raw, uint32_t step, uint32_t mean[4])
{
    uint64_t sum[4] = { 0, 0, 0, 0 };
    uint32_t count = 0;
    if (step == 0) {
        step = 1;
    }
    for (uint32_t y = 0; y + 1 < raw->height; y += 2u * step) {
        const volatile uint8_t *first = raw->bytes + (uint64_t)y * raw->stride, *second = first + raw->stride;
        for (uint32_t x = 0; x + 1 < raw->width; x += 2u * step) {
            sum[0] += pixel(first, x);
            sum[1] += pixel(first, x + 1);
            sum[2] += pixel(second, x);
            sum[3] += pixel(second, x + 1);
            ++count;
        }
    }
    for (unsigned i = 0; i < 4; ++i) {
        mean[i] = count ? (uint32_t)(sum[i] / count) : 0;
    }
}

void
surface_colour_begin(struct surface_colour *colour, uint16_t black)
{
    colour->black = black;
    colour->gain[0] = colour->gain[1] = colour->gain[2] = 256;
    for (unsigned k = 0; k + 1 < 17; ++k) {
        const uint32_t from = knots[k][0], to = knots[k + 1][0], low = knots[k][1], high = knots[k + 1][1];
        for (uint32_t v = from; v <= to; ++v) {
            colour->curve[v] = (uint8_t)(low + ((high - low) * (v - from) + (to - from) / 2u) / (to - from));
        }
    }
}

void
surface_colour_balance(struct surface_colour *colour, enum surface_colour_pattern pattern, const uint32_t mean[4])
{
    uint32_t light[3] = { 0, 0, 0 }, places[3] = { 0, 0, 0 };
    for (unsigned place = 0; place < 4; ++place) {
        const unsigned c = colour_at[pattern][place];
        light[c] += mean[place] > colour->black ? mean[place] - colour->black : 0;
        ++places[c];
    }
    for (unsigned c = 0; c < 3; ++c) {
        light[c] /= places[c];
    }
    if (light[0] < 4 || light[1] < 4 || light[2] < 4) {
        return;                                 /* too dark to tell a colour: the gains stay */
    }
    for (unsigned c = 0; c < 3; ++c) {
        uint32_t wanted = c == 1 ? 256u : light[1] * 256u / light[c];
        if (wanted < 128u) {
            wanted = 128u;
        }
        if (wanted > 1024u) {
            wanted = 1024u;
        }
        const int32_t step = ((int32_t)wanted - (int32_t)colour->gain[c]) / 4;
        colour->gain[c] = (uint16_t)(step ? (int32_t)colour->gain[c] + step : (int32_t)wanted);
    }
}

/* A neighbour that leaves the picture is the one two further in: the same colour. */
static inline uint32_t
inside(int64_t at, uint32_t size)
{
    if (at < 0) {
        at += 2;
    }
    if (at >= (int64_t)size) {
        at -= 2;
    }
    return (uint32_t)at;
}

int
surface_colour_bgra(const struct surface_colour *colour, const struct surface_colour_raw *raw, uint32_t left, uint32_t top,
    uint32_t width, uint32_t height, uint8_t *out, uint32_t out_stride)
{
    if ((left | top) & 1u || raw->width < 4 || raw->height < 4 || left > raw->width || top > raw->height || width > raw->width - left ||
        height > raw->height - top || out_stride < width * 4u || raw->stride < (raw->width + 3u) / 4u * 5u) {
        return 1;
    }
    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t ry = top + y;
        const volatile uint8_t *here = raw->bytes + (uint64_t)ry * raw->stride;
        const volatile uint8_t *above = raw->bytes + (uint64_t)inside((int64_t)ry - 1, raw->height) * raw->stride;
        const volatile uint8_t *below = raw->bytes + (uint64_t)inside((int64_t)ry + 1, raw->height) * raw->stride;
        uint8_t *to = out + (uint64_t)y * out_stride;
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t rx = left + x, west = inside((int64_t)rx - 1, raw->width), east = inside((int64_t)rx + 1, raw->width);
            const unsigned place = (ry & 1u) * 2u + (rx & 1u), mine = colour_at[raw->pattern][place];
            const uint32_t centre = pixel(here, rx);
            const uint32_t cross = (pixel(above, rx) + pixel(below, rx) + pixel(here, west) + pixel(here, east) + 2u) / 4u;
            uint32_t value[3];
            if (mine == 1) {
                /* Green: of the other two, one is left and right, the other above and below. */
                const unsigned beside = colour_at[raw->pattern][place ^ 1u];
                value[1] = centre;
                value[beside] = (pixel(here, west) + pixel(here, east) + 1u) / 2u;
                value[2u - beside] = (pixel(above, rx) + pixel(below, rx) + 1u) / 2u;
            } else {
                /* Red or blue: green is the four beside it, the third colour the four at its corners. */
                value[mine] = centre;
                value[1] = cross;
                value[2u - mine] = (pixel(above, west) + pixel(above, east) + pixel(below, west) + pixel(below, east) + 2u) / 4u;
            }
            for (unsigned c = 0; c < 3; ++c) {
                uint32_t v = value[c] > colour->black ? value[c] - colour->black : 0;
                v = v * colour->gain[c] * 1023u / ((1023u - colour->black) * 256u);
                to[x * 4u + (2u - c)] = colour->curve[v > 1023u ? 1023u : v];
            }
            to[x * 4u + 3u] = 255;
        }
    }
    return 0;
}
