/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* See surface_dp_sink.h. */
#include "surface_dp_sink.h"

void surface_dp_abilities(const uint8_t dpcd[16], struct surface_dp_abilities *out)
{
    struct surface_dp_abilities a = {0};
    a.revision = dpcd[0];
    a.rate = dpcd[1];
    a.lanes = dpcd[2] & 0x1f;
    a.enhanced_framing = dpcd[2] >> 7;
    a.pattern3 = dpcd[2] >> 6 & 1;
    a.spread = dpcd[3] & 1;
    a.pattern4 = dpcd[3] >> 7;
    a.more = dpcd[14] >> 7;
    a.valid = a.revision >= 0x10 && a.revision <= 0x14 && (a.rate == 0x06 || a.rate == 0x0a || a.rate == 0x14 || a.rate == 0x1e) &&
              (a.lanes == 1 || a.lanes == 2 || a.lanes == 4);
    *out = a;
}

static void picture(const uint8_t *d, struct surface_dp_picture *p)
{
    uint32_t h_total, v_total;
    p->pixel_khz = (uint32_t)(d[0] | d[1] << 8) * 10u;
    p->width = (uint16_t)(d[2] | (d[4] >> 4) << 8);
    p->h_blank = (uint16_t)(d[3] | (d[4] & 0x0f) << 8);
    p->height = (uint16_t)(d[5] | (d[7] >> 4) << 8);
    p->v_blank = (uint16_t)(d[6] | (d[7] & 0x0f) << 8);
    p->h_front = (uint16_t)(d[8] | (d[11] >> 6 & 3) << 8);
    p->h_sync = (uint16_t)(d[9] | (d[11] >> 4 & 3) << 8);
    p->v_front = (uint16_t)(d[10] >> 4 | (d[11] >> 2 & 3) << 4);
    p->v_sync = (uint16_t)((d[10] & 0x0f) | (d[11] & 3) << 4);
    p->interlaced = d[17] >> 7;
    if ((d[17] & 0x18) == 0x18) {                           /* digital, separate sync: the two polarities are given */
        p->v_positive = d[17] >> 2 & 1;
        p->h_positive = d[17] >> 1 & 1;
    }
    h_total = (uint32_t)p->width + p->h_blank;
    v_total = (uint32_t)p->height + p->v_blank;
    p->refresh_mhz = h_total && v_total ? (uint32_t)((uint64_t)p->pixel_khz * 1000000u / ((uint64_t)h_total * v_total)) : 0;
}

void surface_dp_identity(const uint8_t block[128], struct surface_dp_identity *out)
{
    static const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    struct surface_dp_identity e = {0};
    uint8_t sum = 0;
    unsigned n, k;
    for (n = 0; n < 128; ++n) sum = (uint8_t)(sum + block[n]);
    for (n = 0; n < 8; ++n) if (block[n] != header[n]) sum = 1;
    if (sum) {
        *out = e;
        return;
    }
    e.valid = 1;
    {
        const unsigned word = (unsigned)block[8] << 8 | block[9];
        for (n = 0; n < 3; ++n) {
            const unsigned letter = word >> (10 - 5 * n) & 0x1f;
            e.maker[n] = letter >= 1 && letter <= 26 ? (char)('A' + letter - 1) : '?';
        }
    }
    e.product = (uint16_t)(block[10] | block[11] << 8);
    e.version = block[18];
    e.revision = block[19];
    e.width_cm = block[21];
    e.height_cm = block[22];
    e.more_blocks = block[126];
    for (n = 0; n < 4; ++n) {
        const uint8_t *d = block + 54 + 18 * n;
        if (d[0] || d[1]) {                                 /* a detailed timing */
            if (!e.has_picture) {
                picture(d, &e.picture);
                e.has_picture = e.picture.width && e.picture.height && e.picture.pixel_khz;
            }
        } else if (d[3] == 0xfc && !e.name[0]) {            /* the display's name: up to 13 characters, ended by a line feed */
            for (k = 0; k < 13 && d[5 + k] != 0x0a; ++k) e.name[k] = d[5 + k] >= 0x20 && d[5 + k] < 0x7f ? (char)d[5 + k] : '?';
            while (k && e.name[k - 1] == ' ') --k;
            e.name[k] = 0;
        }
    }
    *out = e;
}

static int whole(const uint8_t *block)
{
    uint8_t sum = 0;
    unsigned n;
    for (n = 0; n < 128; ++n) sum = (uint8_t)(sum + block[n]);
    return !sum;
}
static void rate(struct surface_dp_picture *p)
{
    const uint32_t h_total = (uint32_t)p->width + p->h_blank, v_total = (uint32_t)p->height + p->v_blank;
    p->refresh_mhz = h_total && v_total ? (uint32_t)((uint64_t)p->pixel_khz * 1000000u / ((uint64_t)h_total * v_total)) : 0;
}
/* DisplayID, 20 bytes a timing: the pixel clock less one (type I in 10 kHz, type VII in kHz), a flags byte, then eight 16-bit words, each
 * less one; bit 15 of the two front porches is the sync's polarity. */
static void displayid(const uint8_t *d, uint32_t unit, struct surface_dp_picture *p)
{
    uint32_t w[8];
    unsigned n;
    for (n = 0; n < 8; ++n) w[n] = (uint32_t)(d[4 + 2 * n] | d[5 + 2 * n] << 8);
    p->pixel_khz = ((uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16) * unit + unit;
    p->width = (uint16_t)(w[0] + 1);
    p->h_blank = (uint16_t)(w[1] + 1);
    p->h_front = (uint16_t)((w[2] & 0x7fff) + 1);
    p->h_sync = (uint16_t)(w[3] + 1);
    p->height = (uint16_t)(w[4] + 1);
    p->v_blank = (uint16_t)(w[5] + 1);
    p->v_front = (uint16_t)((w[6] & 0x7fff) + 1);
    p->v_sync = (uint16_t)(w[7] + 1);
    p->h_positive = (uint8_t)(w[2] >> 15);
    p->v_positive = (uint8_t)(w[6] >> 15);
    p->interlaced = d[3] >> 4 & 1;
    rate(p);
}
unsigned surface_dp_numbered(const uint8_t block[128], struct surface_dp_picture *out, unsigned room)
{
    static const struct { uint8_t number; struct surface_dp_picture is; } known[4] = {
        {16, {148500, 1920, 1080, 280, 45, 88, 44, 4, 5, 1, 1, 0, 0}},
        {4, {74250, 1280, 720, 370, 30, 110, 40, 5, 5, 1, 1, 0, 0}},
        {95, {297000, 3840, 2160, 560, 90, 176, 88, 8, 10, 1, 1, 0, 0}},
        {97, {594000, 3840, 2160, 560, 90, 176, 88, 8, 10, 1, 1, 0, 0}},
    };
    unsigned at, count = 0;
    const unsigned stop = block[2] >= 4 && block[2] <= 127 ? block[2] : 4;    /* the data blocks lie between byte 4 and the timings */
    if (!whole(block) || block[0] != 0x02) return 0;
    for (at = 4; at < stop; at += 1u + (block[at] & 31u)) {
        const unsigned bytes = block[at] & 31u;
        unsigned n, k;
        if (block[at] >> 5 != 2 || at + 1 + bytes > stop) continue;           /* 2: pictures by number */
        for (n = 0; n < bytes; ++n) {
            const uint8_t code = block[at + 1 + n], number = code > 128 && code < 193 ? code & 127u : code;    /* 129 to 192: the display's own size */
            for (k = 0; k < 4 && count < room; ++k) {
                if (known[k].number != number) continue;
                out[count] = known[k].is;
                rate(&out[count++]);
            }
        }
    }
    return count;
}
unsigned surface_dp_pictures(const uint8_t block[128], int extension, struct surface_dp_picture *out, unsigned room)
{
    static const struct surface_dp_picture none = {0};
    unsigned count = 0, at, end = 0;
    if (!whole(block)) return 0;
    if (!extension) {
        if (block[0] || block[1] != 0xff) return 0;
        at = 54;
        end = 126;
    } else if (block[0] == 0x02) {                          /* CTA: the byte at 2 says where the timings begin (0: there are none) */
        at = block[2] >= 4 ? block[2] : 127;
        end = 127;
    } else at = 127;
    for (; at + 18 <= end && count < room; at += 18) {
        if (!block[at] && !block[at + 1]) {
            if (extension) break;                           /* the rest is filling */
            continue;                                       /* a text or a range, no timing */
        }
        out[count] = none;
        picture(block + at, &out[count]);
        if (out[count].width && out[count].height) ++count;
    }
    if (extension && block[0] == 0x70) {
        unsigned stop = 5u + block[2];
        if (stop > 126) stop = 126;
        for (at = 5; at + 3 <= stop; at += 3u + block[at + 2]) {
            const uint8_t tag = block[at];
            const unsigned bytes = block[at + 2];
            unsigned n;
            if (!tag && !bytes) break;
            if ((tag != 0x03 && tag != 0x22) || at + 3 + bytes > stop) continue;
            for (n = 0; n + 20 <= bytes && count < room; n += 20) {
                out[count] = none;
                displayid(block + at + 3 + n, tag == 0x03 ? 10 : 1, &out[count++]);
            }
        }
    }
    return count;
}
int surface_dp_rates(const uint8_t block[128], uint32_t *lowest, uint32_t *highest)
{
    unsigned at;
    if (!whole(block)) return 0;
    for (at = 54; at + 18 <= 126; at += 18) {
        const uint8_t *d = block + at;
        if (d[0] || d[1] || d[3] != 0xfd) continue;
        *lowest = d[5] + (d[4] & 1 ? 255u : 0u);            /* the offsets of EDID 1.4 for rates above 255 */
        *highest = d[6] + (d[4] & 2 ? 255u : 0u);
        return 1;
    }
    return 0;
}
