// SPDX-License-Identifier: BSD-2-Clause-Patent
// The raw picture as a colour picture (package/yoga-usb/surface_colour.c): made-up sensor pictures of known colours in all four
// patterns, packed as the link packs them.
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_colour.h"

enum { W = 64, H = 48, STRIDE = W / 4 * 5 + 8 };
static const uint8_t colour_at[4][4] = { { 1, 0, 2, 1 }, { 0, 1, 1, 2 }, { 2, 1, 1, 0 }, { 1, 2, 0, 1 } };

static void
put(uint8_t *bytes, uint32_t x, uint32_t y, uint32_t value)
{
    uint8_t *group = bytes + y * STRIDE + x / 4 * 5;
    group[x & 3] = (uint8_t)(value >> 2);
    group[4] = (uint8_t)((group[4] & ~(3u << ((x & 3) * 2))) | (value & 3u) << ((x & 3) * 2));
}

/* A picture whose every pixel sees `light` (red, green, blue, of 1023) through its own filter, above a black level. */
static void
flat(uint8_t *bytes, enum surface_colour_pattern pattern, const uint32_t light[3], uint32_t black)
{
    memset(bytes, 0xee, STRIDE * H);
    for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) put(bytes, x, y, black + light[colour_at[pattern][(y & 1) * 2 + (x & 1)]]);
}

static double
srgb(double x)
{
    return x <= 0.0031308 ? 12.92 * x : 1.055 * pow(x, 1 / 2.4) - 0.055;
}

int
main(void)
{
    static uint8_t bytes[STRIDE * H], out[H][W * 4 + 12];
    struct surface_colour colour;
    uint32_t mean[4];

    /* The curve is sRGB to within two steps, and never falls. */
    surface_colour_begin(&colour, 64);
    for (unsigned v = 0; v < 1024; ++v) {
        assert(abs((int)colour.curve[v] - (int)lround(srgb(v / 1023.0) * 255)) <= 2);
        assert(v == 0 || colour.curve[v] >= colour.curve[v - 1]);
    }
    assert(colour.curve[0] == 0 && colour.curve[1023] == 255 && colour.gain[0] == 256);

    for (int pattern = 0; pattern < 4; ++pattern) {
        struct surface_colour_raw raw = { bytes, W, H, STRIDE, (enum surface_colour_pattern)pattern };
        /* Ten bits survive the packing: values with low bits set, at each of a group's four places. */
        const uint32_t odd[3] = { 0x155, 0x2ab, 0x3fe - 64 };
        flat(bytes, raw.pattern, odd, 64);
        surface_colour_sites(&raw, 1, mean);
        for (unsigned place = 0; place < 4; ++place) assert(mean[place] == 64 + odd[colour_at[pattern][place]]);
        surface_colour_sites(&raw, 4, mean);
        for (unsigned place = 0; place < 4; ++place) assert(mean[place] == 64 + odd[colour_at[pattern][place]]);

        /* Grey light: every pixel comes out the same grey, to the edges, with the black level gone. */
        const uint32_t grey[3] = { 300, 300, 300 };
        flat(bytes, raw.pattern, grey, 64);
        surface_colour_begin(&colour, 64);
        memset(out, 0x5a, sizeof(out));
        assert(surface_colour_bgra(&colour, &raw, 0, 0, W, H, out[0], sizeof(out[0])) == 0);
        const uint8_t wanted = colour.curve[300 * 1023 / (1023 - 64)];
        for (uint32_t y = 0; y < H; ++y) {
            for (uint32_t x = 0; x < W; ++x) assert(out[y][x * 4] == wanted && out[y][x * 4 + 1] == wanted && out[y][x * 4 + 2] == wanted && out[y][x * 4 + 3] == 255);
            assert(out[y][W * 4] == 0x5a);                                               /* nothing beyond the row */
        }

        /* A colour: each channel carries its own light everywhere, whichever filter the pixel has. */
        const uint32_t orange[3] = { 800, 400, 100 };
        flat(bytes, raw.pattern, orange, 64);
        assert(surface_colour_bgra(&colour, &raw, 0, 0, W, H, out[0], sizeof(out[0])) == 0);
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) for (unsigned c = 0; c < 3; ++c) {
            assert(out[y][x * 4 + (2 - c)] == colour.curve[orange[c] * 1023 / (1023 - 64)]);
        }
        /* A part of it, from an even corner; an odd corner or a part outside is refused and writes nothing. */
        memset(out, 0x5a, sizeof(out));
        assert(surface_colour_bgra(&colour, &raw, 4, 6, 32, 20, out[0], sizeof(out[0])) == 0 && out[19][31 * 4 + 2] == colour.curve[800 * 1023 / 959] && out[20][0] == 0x5a && out[0][32 * 4] == 0x5a);
        memset(out, 0x5a, sizeof(out));
        assert(surface_colour_bgra(&colour, &raw, 1, 0, 8, 8, out[0], sizeof(out[0])) == 1 && surface_colour_bgra(&colour, &raw, 0, 0, W + 1, H, out[0], sizeof(out[0])) == 1 &&
               surface_colour_bgra(&colour, &raw, 0, 40, 8, 10, out[0], sizeof(out[0])) == 1 && surface_colour_bgra(&colour, &raw, 0, 0, 8, 8, out[0], 31) == 1 && out[0][0] == 0x5a);

        /* The balance: a tinted grey (the sensor's filters pass the colours unequally) comes to grey within a few steps of gain,
         * a quarter of the way at a time; darkness changes nothing; no gain leaves one half to four. */
        const uint32_t tinted[3] = { 200, 400, 300 };
        flat(bytes, raw.pattern, tinted, 64);
        surface_colour_sites(&raw, 2, mean);
        surface_colour_begin(&colour, 64);
        surface_colour_balance(&colour, raw.pattern, mean);
        assert(colour.gain[0] == 256 + (512 - 256) / 4 && colour.gain[1] == 256 && colour.gain[2] > 256 && colour.gain[2] < 341);
        for (int turn = 0; turn < 40; ++turn) surface_colour_balance(&colour, raw.pattern, mean);
        assert(colour.gain[0] == 512 && colour.gain[1] == 256 && colour.gain[2] == 400 * 256 / 300);
        assert(surface_colour_bgra(&colour, &raw, 0, 0, W, H, out[0], sizeof(out[0])) == 0);
        assert(abs(out[10][40] - out[10][41]) <= 1 && abs(out[10][41] - out[10][42]) <= 1 && out[10][41] == colour.curve[400 * 1023 / 959]);
        const uint32_t dark[3] = { 2, 3, 1 };
        flat(bytes, raw.pattern, dark, 64);
        surface_colour_sites(&raw, 1, mean);
        surface_colour_balance(&colour, raw.pattern, mean);
        assert(colour.gain[0] == 512 && colour.gain[2] == 400 * 256 / 300);
        const uint32_t red[3] = { 900, 20, 20 };
        flat(bytes, raw.pattern, red, 64);
        surface_colour_sites(&raw, 1, mean);
        surface_colour_begin(&colour, 64);
        for (int turn = 0; turn < 40; ++turn) surface_colour_balance(&colour, raw.pattern, mean);
        assert(colour.gain[0] == 128 && colour.gain[2] == 256);
        /* Light beyond the sensor's most stays at white. */
        const uint32_t bright[3] = { 959, 959, 959 };
        flat(bytes, raw.pattern, bright, 64);
        colour.gain[0] = 1024;
        assert(surface_colour_bgra(&colour, &raw, 0, 0, W, H, out[0], sizeof(out[0])) == 0 && out[5][5 * 4 + 2] == 255 && out[5][5 * 4 + 1] == 255);
    }

    /* An edge between two greys stays an edge of grey: no colour appears at it beyond the pattern's one pixel. */
    struct surface_colour_raw raw = { bytes, W, H, STRIDE, SURFACE_COLOUR_GRBG };
    memset(bytes, 0, sizeof(bytes));
    for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) put(bytes, x, y, 64 + (x < W / 2 ? 100 : 700));
    surface_colour_begin(&colour, 64);
    assert(surface_colour_bgra(&colour, &raw, 0, 0, W, H, out[0], sizeof(out[0])) == 0);
    for (uint32_t x = 0; x < W; ++x) {
        const int b = out[20][x * 4], g = out[20][x * 4 + 1], r = out[20][x * 4 + 2];
        if (x < W / 2 - 1 || x > W / 2) assert(b == g && g == r);
        assert(g >= colour.curve[100 * 1023 / 959] && g <= colour.curve[700 * 1023 / 959]);
    }
    printf("PASS: raw to colour: ten-bit packing, the four patterns, flat colours exact to the edges, parts, the balance a quarter at a time within one half to four, white stays white\n");
    return 0;
}
