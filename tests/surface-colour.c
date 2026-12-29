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

    /* Fuller colours: grey stays the same grey, white stays white, and a pale orange becomes less pale; the balance is not touched. */
    {
        const uint32_t grey[3] = { 300, 300, 300 }, pale[3] = { 420, 300, 220 }, bright[3] = { 959, 959, 959 };
        uint8_t plain[4];
        for (unsigned r = 0; r < 3; ++r) { surface_colour_begin(&colour, 64); surface_colour_rich(&colour); assert(colour.mix[3 * r] + colour.mix[3 * r + 1] + colour.mix[3 * r + 2] == 256); }
        flat(bytes, raw.pattern, grey, 64);
        assert(!surface_colour_bgra(&colour, &raw, 0, 0, W, H, out[0], sizeof(out[0])));
        assert(out[9][36] == colour.curve[300 * 1023 / 959] && out[9][37] == out[9][36] && out[9][38] == out[9][36]);
        flat(bytes, raw.pattern, bright, 64);
        assert(!surface_colour_bgra(&colour, &raw, 0, 0, W, H, out[0], sizeof(out[0])) && out[9][36] == 255 && out[9][37] == 255 && out[9][38] == 255);
        flat(bytes, raw.pattern, pale, 64);
        surface_colour_begin(&colour, 64);
        assert(!surface_colour_bgra(&colour, &raw, 0, 0, W, H, out[0], sizeof(out[0])));
        memcpy(plain, &out[9][36], 4);
        surface_colour_rich(&colour);
        assert(!surface_colour_bgra(&colour, &raw, 0, 0, W, H, out[0], sizeof(out[0])));
        assert(out[9][38] > plain[2] + 10 && out[9][36] + 10 < plain[0] && abs(out[9][37] - plain[1]) < 12);
        /* The lift: twice the light. */
        surface_colour_begin(&colour, 64);
        colour.lift = 512;
        flat(bytes, raw.pattern, grey, 64);
        assert(!surface_colour_bgra(&colour, &raw, 0, 0, W, H, out[0], sizeof(out[0])) && abs(out[9][36] - colour.curve[600 * 1023 / 959]) <= 1);
    }

    /* Two planes, BT.709 with 16 to 235: against the formula, pixel for pixel and with three pixels made two; in parts it is the
     * same as whole; what does not fit is refused and writes nothing. */
    {
        static uint8_t light[H][W + 8], tint[H / 2][W + 8], again[H][W + 8], tintAgain[H / 2][W + 8];
        static const uint32_t lights[5][3] = { { 300, 300, 300 }, { 959, 959, 959 }, { 0, 0, 0 }, { 800, 200, 60 }, { 50, 200, 700 } };
        surface_colour_begin(&colour, 64);
        for (unsigned n = 0; n < 5; ++n) for (int thirds = 0; thirds < 2; ++thirds) {
            const uint32_t w = thirds ? 40 : 60, h = thirds ? 28 : 44;
            flat(bytes, raw.pattern, lights[n], 64);
            memset(light, 0x5a, sizeof light); memset(tint, 0x5a, sizeof tint);
            assert(!surface_colour_420(&colour, &raw, 2, 2, w, h, thirds, 0, 0, h, light[0], sizeof light[0], tint[0], sizeof tint[0]));
            double v[3];
            for (unsigned c = 0; c < 3; ++c) v[c] = colour.curve[lights[n][c] * 1023 / 959];
            const double y = 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2], cb = 128 + 224.0 / 255 * (v[2] - y) / 1.8556, cr = 128 + 224.0 / 255 * (v[0] - y) / 1.5748;
            for (uint32_t r = 0; r < h; ++r) for (uint32_t x = 0; x < w; ++x) {
                assert(fabs(light[r][x] - (16 + 219.0 / 255 * y)) <= 1.2);
                assert(fabs(tint[r / 2][x] - (x & 1 ? cr : cb)) <= 1.2);
            }
            assert(light[0][w] == 0x5a && light[h][0] == 0x5a && tint[0][w] == 0x5a && tint[h / 2][0] == 0x5a);
        }
        srand(1);
        for (uint32_t y = 0; y < H; ++y) for (uint32_t x = 0; x < W; ++x) put(bytes, x, y, 64 + (uint32_t)rand() % 900);
        surface_colour_rich(&colour);
        for (int thirds = 0; thirds < 2; ++thirds) {
            const uint32_t h = thirds ? 32 : 48, w = thirds ? 42 : 64;
            assert(!surface_colour_420(&colour, &raw, 0, 0, w, h, thirds, 0, 0, h, light[0], sizeof light[0], tint[0], sizeof tint[0]));
            for (uint32_t f = 0; f < h; f += 8) assert(!surface_colour_420(&colour, &raw, 0, 0, w, h, thirds, 0, f, f + 8, again[0], sizeof again[0], tintAgain[0], sizeof tintAgain[0]));
            for (uint32_t r = 0; r < h; ++r) assert(!memcmp(light[r], again[r], w) && !memcmp(tint[r / 2], tintAgain[r / 2], w));
        }
        /* Turned round: every row from right to left, the two colours of a pair still in their order. */
        for (int thirds = 0; thirds < 2; ++thirds) {
            const uint32_t h = thirds ? 32 : 48, w = thirds ? 42 : 64;
            memset(again, 0x5a, sizeof again);
            assert(!surface_colour_420(&colour, &raw, 0, 0, w, h, thirds, 0, 0, h, light[0], sizeof light[0], tint[0], sizeof tint[0]));
            assert(!surface_colour_420(&colour, &raw, 0, 0, w, h, thirds, 1, 0, h, again[0], sizeof again[0], tintAgain[0], sizeof tintAgain[0]));
            for (uint32_t r = 0; r < h; ++r) for (uint32_t x = 0; x < w; ++x) assert(again[r][x] == light[r][w - 1 - x] && tintAgain[r / 2][x] == tint[r / 2][(w - 2 - (x & ~1u)) + (x & 1u)]);
            assert(again[0][w] == 0x5a && again[h - 1][w] == 0x5a);
            /* Up and down, and both (the rear camera), made in parts: nothing left out, nothing twice. */
            for (int turn = 2; turn < 4; ++turn) {
                memset(again, 0x5a, sizeof again);
                for (uint32_t f = 0; f < h; f += 8) assert(!surface_colour_420(&colour, &raw, 0, 0, w, h, thirds, turn, f, f + 8, again[0], sizeof again[0], tintAgain[0], sizeof tintAgain[0]));
                for (uint32_t r = 0; r < h; ++r) for (uint32_t x = 0; x < w; ++x) {
                    assert(again[r][x] == light[h - 1 - r][turn & 1 ? w - 1 - x : x]);
                    assert(tintAgain[r / 2][x] == tint[h / 2 - 1 - r / 2][turn & 1 ? (w - 2 - (x & ~1u)) + (x & 1u) : x]);
                }
                assert(again[0][w] == 0x5a && again[h - 1][w] == 0x5a && (h == H || again[h][0] == 0x5a));
            }
        }
        memset(light, 0x5a, sizeof light);
        assert(surface_colour_420(&colour, &raw, 1, 0, 40, 28, 0, 0, 0, 28, light[0], sizeof light[0], tint[0], sizeof tint[0]) == 1);
        assert(surface_colour_420(&colour, &raw, 0, 0, 44, 28, 1, 0, 0, 28, light[0], sizeof light[0], tint[0], sizeof tint[0]) == 1);         /* 66 raw pixels of 64 */
        assert(surface_colour_420(&colour, &raw, 0, 0, 40, 28, 0, 0, 0, 30, light[0], sizeof light[0], tint[0], sizeof tint[0]) == 1);
        assert(surface_colour_420(&colour, &raw, 0, 0, 40, 28, 0, 0, 0, 28, light[0], 39, tint[0], sizeof tint[0]) == 1 && light[0][0] == 0x5a);
    }

    /* The exposure, on a sensor whose numbers follow it four pictures late: boot 46's room (23 above no light at a quarter of the time and
     * four times the gain) comes to the wanted brightness and stays; so do a bright window and a dim room; a dark one ends at the most. */
    {
        static const double rooms[4] = { 23.0 / (250 * 64), 959.0 / (30 * 16), 160.0 / (900 * 200), 40.0 / (900 * 248) };
        for (unsigned n = 0; n < 4; ++n) {
            struct surface_exposure e;
            uint32_t had[5] = { 250 * 64, 250 * 64, 250 * 64, 250 * 64, 250 * 64 }, changes = 0, late = 0;
            surface_exposure_begin(&e);
            double seen = 0;
            for (unsigned picture = 0; picture < 300; ++picture) {
                seen = rooms[n] * had[0];
                if (seen > 959) seen = 959;
                for (unsigned place = 0; place < 4; ++place) mean[place] = 64 + (uint32_t)seen;
                if (surface_exposure_next(&e, mean, 64)) { ++changes; if (picture > 60) ++late; }
                assert(e.permille >= 1 && e.permille <= 900 && (e.permille < 300 || e.permille % 300 == 0) && e.gain16 >= 16 && e.gain16 <= 248 && e.lift >= 256 && e.lift <= 512);
                memmove(had, had + 1, 4 * sizeof had[0]);
                had[4] = e.permille * e.gain16;
            }
            assert(!late && changes && changes < 10);
            if (n < 3) assert(seen >= 100 && seen <= 240 && e.lift == 256);
            else assert(e.permille == 900 && e.gain16 == 248 && e.lift == 512);
        }
    }
    printf("PASS: raw to colour: ten-bit packing, the four patterns, flat colours exact to the edges, parts, the balance a quarter at a time within one half to four, white stays white; fuller colours that leave grey alone; two planes against BT.709; the exposure settles in light, dim and dark\n");
    return 0;
}
