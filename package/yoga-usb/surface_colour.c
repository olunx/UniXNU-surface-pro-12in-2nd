// SPDX-License-Identifier: BSD-2-Clause-Patent
// A sensor's raw picture as a colour picture. Every pixel of the sensor sees one colour, in a pattern of two by two; the other two
// colours of a pixel are the mean of its nearest neighbours that see them. Then the sensor's level for no light is taken off, the
// three colours are weighed so that the picture's mean is grey, and the light is put on a display's curve (sRGB). Whole numbers
// alone, so that the kernel can use it as well as a program.
//
// 2026-12-28, after build bbe8316 (boot 46; the owner: every picture is greyish). The log's numbers say why: the last picture's green stood
// 23 above no light, of 959, because the exposure was one fixed value, a quarter of what the sensor can do at a quarter of its gain;
// and a sensor's filters let the other colours through, so that without a correction all colours are pale. So two things are here
// now: the exposure follows the light (surface_exposure_next), and the colours are taken apart (surface_colour_rich). That
// needs a measurement of the sensor, which there is none of; the numbers are the ones the OnePlus Pad 2 Pro port uses for
// both of its sensors, whose filters are of the same kind (yzddmr6/onepluspad-2pro-macos, drivers/soc/camera/ErhaiCameraIsp.h,
// ERHAI_CCM_*, BSD-2-Clause-Patent). Better than none, not a calibration. The exposure's steps after that port's rule as well
// (a mean of 160 above no light, whole periods of the mains' flicker; CameraStream.h).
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
    colour->gain[0] = colour->gain[1] = colour->gain[2] = colour->lift = 256;
    for (unsigned k = 0; k < 9; ++k) {
        colour->mix[k] = k % 4 ? 0 : 256;
    }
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

void
surface_colour_rich(struct surface_colour *colour)
{
    static const int16_t mix[9] = { 424, -132, -36, -68, 392, -68, -24, -132, 412 };
    for (unsigned k = 0; k < 9; ++k) {
        colour->mix[k] = mix[k];
    }
}

void
surface_exposure_begin(struct surface_exposure *light)
{
    light->permille = 600;
    light->gain16 = 64;
    light->lift = 256;
    light->wait = 0;
}

int
surface_exposure_next(struct surface_exposure *light, const uint32_t mean[4], uint16_t black)
{
    enum { WANTED = 160, LONGEST = 900, PERIOD = 300, LEAST = 16, MOST = 248 };     /* PERIOD: 10 ms of the 33.3 a picture has, one flicker of lamps on 50 Hz */
    if (light->wait) {
        --light->wait;
        return 0;
    }
    uint32_t sum = 0;
    for (unsigned place = 0; place < 4; ++place) {
        sum += mean[place] > black ? mean[place] - black : 0;
    }
    const uint32_t seen = sum / 4u ? sum / 4u : 1u;
    /* What the sensor could not give: made up for by numbers, up to twice, a quarter of the way at a time. */
    const int at_most = light->permille >= LONGEST && light->gain16 >= MOST;
    uint32_t lift = at_most && seen < WANTED ? 256u * WANTED / seen : 256u;
    if (lift > 512u) {
        lift = 512u;
    }
    const int32_t step = ((int32_t)lift - (int32_t)light->lift) / 4;
    light->lift = step ? (uint32_t)((int32_t)light->lift + step) : lift;
    if (seen >= WANTED * 3u / 4u && seen <= WANTED * 4u / 3u) {
        return 0;
    }
    const uint32_t now = light->permille * light->gain16;
    uint32_t next = seen > 700u ? now / 4u : now * WANTED / seen;       /* near white the mean says no longer how much too much it is */
    if (next > now * 4u) {
        next = now * 4u;
    }
    if (next < now / 4u) {
        next = now / 4u;
    }
    uint32_t permille = next / LEAST;
    if (permille > LONGEST) {
        permille = LONGEST;
    }
    if (permille >= PERIOD) {
        permille -= permille % PERIOD;
    }
    if (permille < 1u) {
        permille = 1u;
    }
    uint32_t gain = next / permille;
    gain = gain < LEAST ? LEAST : gain > MOST ? MOST : gain;
    if (permille == light->permille && gain == light->gain16) {
        return 0;
    }
    light->permille = permille;
    light->gain16 = gain;
    light->wait = 4;
    return 1;
}

/* One pixel's colours in the sensor's own numbers: at (rx, ry), with the rows above and below. */
static inline void
site(const struct surface_colour_raw *raw, const volatile uint8_t *above, const volatile uint8_t *here, const volatile uint8_t *below, uint32_t rx,
    uint32_t ry, uint32_t value[3])
{
    const uint32_t west = inside((int64_t)rx - 1, raw->width), east = inside((int64_t)rx + 1, raw->width);
    const unsigned place = (ry & 1u) * 2u + (rx & 1u), mine = colour_at[raw->pattern][place];
    const uint32_t centre = pixel(here, rx);
    if (mine == 1) {
        /* Green: of the other two, one is left and right, the other above and below. */
        const unsigned beside = colour_at[raw->pattern][place ^ 1u];
        value[1] = centre;
        value[beside] = (pixel(here, west) + pixel(here, east) + 1u) / 2u;
        value[2u - beside] = (pixel(above, rx) + pixel(below, rx) + 1u) / 2u;
    } else {
        /* Red or blue: green is the four beside it, the third colour the four at its corners. */
        value[mine] = centre;
        value[1] = (pixel(above, rx) + pixel(below, rx) + pixel(here, west) + pixel(here, east) + 2u) / 4u;
        value[2u - mine] = (pixel(above, west) + pixel(above, east) + pixel(below, west) + pixel(below, east) + 2u) / 4u;
    }
}

/* The sensor's numbers for one pixel to a display's: no light off, weighed, taken apart, on the curve. gain: weights with the lift and the range in them, of 65536. */
static inline void
shown(const struct surface_colour *colour, const uint32_t gain[3], const uint32_t value[3], uint8_t out[3])
{
    int32_t in[3];
    for (unsigned c = 0; c < 3; ++c) {
        const uint32_t v = value[c] > colour->black ? value[c] - colour->black : 0;
        const uint32_t w = (uint32_t)((uint64_t)v * gain[c] >> 16);
        in[c] = (int32_t)(w > 1023u ? 1023u : w);       /* white before the mix, so that what is white in the sensor stays without a colour */
    }
    for (unsigned c = 0; c < 3; ++c) {
        const int16_t *m = &colour->mix[c * 3u];
        const int32_t v = (in[0] * m[0] + in[1] * m[1] + in[2] * m[2]) / 256;
        out[c] = colour->curve[v < 0 ? 0 : v > 1023 ? 1023 : v];
    }
}

static void
weights(const struct surface_colour *colour, uint32_t gain[3])
{
    for (unsigned c = 0; c < 3; ++c) {                  /* rounded up: a value that is whole comes out whole */
        gain[c] = (uint32_t)(((uint64_t)colour->gain[c] * colour->lift * 1023u + (1023u - colour->black) - 1u) / (1023u - colour->black));
    }
}

int
surface_colour_bgra(const struct surface_colour *colour, const struct surface_colour_raw *raw, uint32_t left, uint32_t top,
    uint32_t width, uint32_t height, uint8_t *out, uint32_t out_stride)
{
    if ((left | top) & 1u || raw->width < 4 || raw->height < 4 || left > raw->width || top > raw->height || width > raw->width - left ||
        height > raw->height - top || out_stride < width * 4u || raw->stride < (raw->width + 3u) / 4u * 5u) {
        return 1;
    }
    uint32_t gain[3];
    weights(colour, gain);
    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t ry = top + y;
        const volatile uint8_t *here = raw->bytes + (uint64_t)ry * raw->stride;
        const volatile uint8_t *above = raw->bytes + (uint64_t)inside((int64_t)ry - 1, raw->height) * raw->stride;
        const volatile uint8_t *below = raw->bytes + (uint64_t)inside((int64_t)ry + 1, raw->height) * raw->stride;
        uint8_t *to = out + (uint64_t)y * out_stride;
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t value[3];
            uint8_t rgb[3];
            site(raw, above, here, below, left + x, ry, value);
            shown(colour, gain, value, rgb);
            to[x * 4u] = rgb[2];
            to[x * 4u + 1u] = rgb[1];
            to[x * 4u + 2u] = rgb[0];
            to[x * 4u + 3u] = 255;
        }
    }
    return 0;
}

#ifndef KERNEL
enum { WIDEST = 1920 };

/* One row of the raw picture as red, green, blue for a display. */
static void
row_rgb(const struct surface_colour *colour, const uint32_t gain[3], const struct surface_colour_raw *raw, uint32_t left, uint32_t ry, uint32_t width, uint8_t *to)
{
    const volatile uint8_t *here = raw->bytes + (uint64_t)ry * raw->stride;
    const volatile uint8_t *above = raw->bytes + (uint64_t)inside((int64_t)ry - 1, raw->height) * raw->stride;
    const volatile uint8_t *below = raw->bytes + (uint64_t)inside((int64_t)ry + 1, raw->height) * raw->stride;
    for (uint32_t x = 0; x < width; ++x) {
        uint32_t value[3];
        site(raw, above, here, below, left + x, ry, value);
        shown(colour, gain, value, to + x * 3u);
    }
}

int
surface_colour_420(const struct surface_colour *colour, const struct surface_colour_raw *raw, uint32_t left, uint32_t top, uint32_t width,
    uint32_t height, int thirds, int turn, uint32_t from, uint32_t to, uint8_t *light, uint32_t light_stride, uint8_t *tint, uint32_t tint_stride)
{
    const uint32_t across = thirds ? width / 2u * 3u : width, down = thirds ? height / 2u * 3u : height;
    if ((left | top | width | height | from | to) & 1u || from > to || to > height || raw->width < 4 || raw->height < 4 || across > WIDEST ||
        left > raw->width || top > raw->height || across > raw->width - left || down > raw->height - top || light_stride < width ||
        tint_stride < width || raw->stride < (raw->width + 3u) / 4u * 5u) {
        return 1;
    }
    uint32_t gain[3];
    uint8_t row[3][WIDEST * 3], pair[2][WIDEST * 3];
    weights(colour, gain);
    for (uint32_t y = from; y < to; y += 2u) {
        const uint8_t *a = row[0], *b = row[1];
        if (thirds) {
            for (unsigned k = 0; k < 3; ++k) {
                row_rgb(colour, gain, raw, left, top + y / 2u * 3u + k, across, row[k]);
            }
            for (uint32_t x = 0; x < width; x += 2u) {
                for (unsigned c = 0; c < 3; ++c) {
                    uint32_t v[3][2];                   /* each raw row's three pixels as two, of 3 */
                    for (unsigned k = 0; k < 3; ++k) {
                        const uint8_t *p = row[k] + x / 2u * 9u + c;
                        v[k][0] = 2u * p[0] + p[3];
                        v[k][1] = p[3] + 2u * p[6];
                    }
                    for (unsigned k = 0; k < 2; ++k) {
                        pair[0][(x + k) * 3u + c] = (uint8_t)((2u * v[0][k] + v[1][k] + 4u) / 9u);
                        pair[1][(x + k) * 3u + c] = (uint8_t)((v[1][k] + 2u * v[2][k] + 4u) / 9u);
                    }
                }
            }
            a = pair[0];
            b = pair[1];
        } else {
            row_rgb(colour, gain, raw, left, top + y, across, row[0]);
            row_rgb(colour, gain, raw, left, top + y + 1u, across, row[1]);
        }
        const uint32_t on = turn & 2 ? height - 2u - y : y, mirror = turn & 1;     /* where the pair of rows goes */
        uint8_t *upper = light + (uint64_t)on * light_stride, *lower = upper + light_stride, *colours = tint + (uint64_t)(on / 2u) * tint_stride;
        uint8_t *first = turn & 2 ? lower : upper, *second = turn & 2 ? upper : lower;
        for (uint32_t x = 0; x < width; x += 2u) {
            const uint32_t at = mirror ? width - 2u - x : x;    /* where the pair goes: both planes work in pairs */
            int32_t sum[3] = { 0, 0, 0 };
            for (unsigned k = 0; k < 4; ++k) {
                const uint8_t *p = (k & 2u ? b : a) + (x + (k & 1u)) * 3u;
                (k & 2u ? second : first)[at + ((k & 1u) ^ (mirror ? 1u : 0u))] = (uint8_t)((11966u * p[0] + 40254u * p[1] + 4064u * p[2] + (16u << 16) + 32768u) >> 16);
                for (unsigned c = 0; c < 3; ++c) {
                    sum[c] += p[c];
                }
            }
            colours[at] = (uint8_t)((-6596 * sum[0] - 22189 * sum[1] + 28785 * sum[2] + (128 << 18) + (1 << 17)) >> 18);
            colours[at + 1u] = (uint8_t)((28785 * sum[0] - 26145 * sum[1] - 2640 * sum[2] + (128 << 18) + (1 << 17)) >> 18);
        }
    }
    return 0;
}
#endif
