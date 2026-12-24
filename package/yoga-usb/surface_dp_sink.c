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
