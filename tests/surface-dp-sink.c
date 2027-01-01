/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-dp-sink.c package/yoga-usb/surface_dp_sink.c */
/* surface_dp_sink.c: the abilities of a 1.4 display on four fast lanes and of an old one, values the standard does not know; the
 * identity and preferred picture of a made-up 1920x1080 and a 3840x2160 display, a wrong checksum, a wrong header, a block without a
 * name or a picture. */
#include "surface_dp_sink.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void timing(uint8_t *d, uint32_t khz, unsigned w, unsigned hb, unsigned h, unsigned vb, unsigned hf, unsigned hs, unsigned vf, unsigned vs, uint8_t flags)
{
    d[0] = (uint8_t)(khz / 10); d[1] = (uint8_t)(khz / 10 >> 8);
    d[2] = (uint8_t)w; d[3] = (uint8_t)hb; d[4] = (uint8_t)((w >> 8) << 4 | hb >> 8);
    d[5] = (uint8_t)h; d[6] = (uint8_t)vb; d[7] = (uint8_t)((h >> 8) << 4 | vb >> 8);
    d[8] = (uint8_t)hf; d[9] = (uint8_t)hs; d[10] = (uint8_t)((vf & 15) << 4 | (vs & 15));
    d[11] = (uint8_t)((hf >> 8) << 6 | (hs >> 8) << 4 | (vf >> 4) << 2 | vs >> 4);
    d[12] = 0x58; d[13] = 0x2c; d[14] = 0x21;              /* 600 x 300 mm */
    d[17] = flags;
}
static void finish(uint8_t *b)
{
    uint8_t sum = 0;
    for (unsigned n = 0; n < 127; ++n) sum = (uint8_t)(sum + b[n]);
    b[127] = (uint8_t)(0 - sum);
}
static void base(uint8_t *b)
{
    static const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    memset(b, 0, 128);
    memcpy(b, header, 8);
    b[8] = 0x10; b[9] = 0xac;                               /* "DEL" */
    b[10] = 0x34; b[11] = 0x12;
    b[12] = 0xde; b[13] = 0xad; b[14] = 0xbe; b[15] = 0xef; /* a serial number: must not come out anywhere */
    b[18] = 1; b[19] = 4; b[21] = 60; b[22] = 34;
}

int main(void)
{
    struct surface_dp_abilities a;
    uint8_t dpcd[16] = {0x14, 0x1e, 0xc4, 0x81, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80, 0};
    surface_dp_abilities(dpcd, &a);
    assert(a.valid && a.revision == 0x14 && a.rate == 0x1e && a.lanes == 4 && a.enhanced_framing && a.pattern3 && a.pattern4 && a.spread && a.more);
    const uint8_t old[16] = {0x11, 0x0a, 0x02, 0};
    surface_dp_abilities(old, &a);
    assert(a.valid && a.rate == 0x0a && a.lanes == 2 && !a.enhanced_framing && !a.pattern3 && !a.pattern4 && !a.more);
    dpcd[1] = 0x0c;                                         /* a rate the standard does not know */
    surface_dp_abilities(dpcd, &a);
    assert(!a.valid);
    dpcd[1] = 0x14; dpcd[2] = 0x83;                         /* three lanes */
    surface_dp_abilities(dpcd, &a);
    assert(!a.valid);
    memset(dpcd, 0, sizeof(dpcd));                          /* nothing answered */
    surface_dp_abilities(dpcd, &a);
    assert(!a.valid);

    uint8_t b[128];
    struct surface_dp_identity e;
    base(b);
    timing(b + 54, 148500, 1920, 280, 1080, 45, 88, 44, 4, 5, 0x1e);
    static const uint8_t name[18] = {0, 0, 0, 0xfc, 0, 'T', 'e', 's', 't', ' ', '2', '4', 0x0a, ' ', ' ', ' ', ' ', ' '};
    memcpy(b + 72, name, 18);
    b[126] = 1;
    finish(b);
    surface_dp_identity(b, &e);
    assert(e.valid && !strcmp(e.maker, "DEL") && e.product == 0x1234 && !strcmp(e.name, "Test 24") && e.version == 1 && e.revision == 4);
    assert(e.width_cm == 60 && e.height_cm == 34 && e.more_blocks == 1 && e.has_picture);
    assert(e.picture.pixel_khz == 148500 && e.picture.width == 1920 && e.picture.height == 1080 && e.picture.h_blank == 280 && e.picture.v_blank == 45);
    assert(e.picture.h_front == 88 && e.picture.h_sync == 44 && e.picture.v_front == 4 && e.picture.v_sync == 5);
    assert(e.picture.h_positive && e.picture.v_positive && !e.picture.interlaced && e.picture.refresh_mhz == 60000);

    base(b);                                                /* 3840x2160 at 60 Hz with reduced blanking; the name first, 13 characters without an end */
    static const uint8_t wide[18] = {0, 0, 0, 0xfc, 0, 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M'};
    memcpy(b + 54, wide, 18);
    timing(b + 72, 533250, 3840, 160, 2160, 62, 48, 32, 3, 5, 0x1a);
    timing(b + 90, 148500, 1920, 280, 1080, 45, 88, 44, 4, 5, 0x1e);
    finish(b);
    surface_dp_identity(b, &e);
    assert(e.valid && !strcmp(e.name, "ABCDEFGHIJKLM") && e.picture.width == 3840 && e.picture.height == 2160 && e.picture.pixel_khz == 533250);
    assert(e.picture.h_positive && !e.picture.v_positive && e.picture.refresh_mhz > 59900 && e.picture.refresh_mhz < 60100 && e.picture.v_sync == 5 && e.picture.v_front == 3);

    b[40] ^= 1;                                             /* one bit wrong */
    surface_dp_identity(b, &e);
    assert(!e.valid && !e.has_picture && !e.maker[0]);
    b[40] ^= 1;
    b[1] = 0; b[127] = (uint8_t)(b[127] + 0xff);            /* the sum is right again, the header is not */
    surface_dp_identity(b, &e);
    assert(!e.valid);

    base(b);                                                /* neither a name nor a picture */
    finish(b);
    surface_dp_identity(b, &e);
    assert(e.valid && !e.has_picture && !e.name[0] && !e.more_blocks);
    /* Every timing, as a laptop's panel has them: two in the base block (the second the faster rate), a range, and extensions. */
    {
        struct surface_dp_picture p[8];
        uint32_t low = 0, high = 0;
        uint8_t x[128];
        base(b);
        timing(b + 54, 208000, 2196, 160, 1464, 7, 48, 32, 3, 4, 0x1a);
        timing(b + 72, 312000, 2196, 160, 1464, 7, 48, 32, 3, 4, 0x1a);
        b[90 + 3] = 0xfd; b[90 + 5] = 48; b[90 + 6] = 90;
        finish(b);
        assert(surface_dp_pictures(b, 0, p, 8) == 2 && p[0].width == 2196 && p[0].height == 1464 && p[0].pixel_khz == 208000 && p[1].pixel_khz == 312000);
        assert(p[0].refresh_mhz / 1000 == 60 && p[1].refresh_mhz / 1000 == 90);
        assert(surface_dp_pictures(b, 0, p, 1) == 1 && surface_dp_rates(b, &low, &high) && low == 48 && high == 90);
        b[60] ^= 1;
        assert(surface_dp_pictures(b, 0, p, 8) == 0 && !surface_dp_rates(b, &low, &high));
        memset(x, 0, sizeof(x));                            /* CTA with one timing behind four bytes of other data */
        x[0] = 2; x[1] = 3; x[2] = 8;
        timing(x + 8, 312000, 2196, 160, 1464, 7, 48, 32, 3, 4, 0x1a);
        finish(x);
        assert(surface_dp_pictures(x, 1, p, 8) == 1 && p[0].pixel_khz == 312000);
        x[2] = 0;                                           /* no timings at all */
        finish(x);
        assert(surface_dp_pictures(x, 1, p, 8) == 0);
        memset(x, 0, sizeof(x));                            /* DisplayID: another block first, then one timing of each kind */
        x[0] = 0x70; x[1] = 0x20; x[2] = 6 + 23 + 23;
        x[5] = 0x2b; x[7] = 3;
        for (unsigned k = 0; k < 2; ++k) {
            uint8_t *d = x + 11 + 23 * k, *q = d + 3;
            const uint32_t clock = k ? 312000 - 1 : 31200 - 1, w[8] = {2195, 159, 47 | 0x8000, 31, 1463, 6, 2, 3};
            d[0] = k ? 0x22 : 0x03; d[2] = 20;
            q[0] = (uint8_t)clock; q[1] = (uint8_t)(clock >> 8); q[2] = (uint8_t)(clock >> 16);
            for (unsigned n = 0; n < 8; ++n) { q[4 + 2 * n] = (uint8_t)w[n]; q[5 + 2 * n] = (uint8_t)(w[n] >> 8); }
        }
        finish(x);
        assert(surface_dp_pictures(x, 1, p, 8) == 2);
        for (unsigned k = 0; k < 2; ++k)
            assert(p[k].pixel_khz == 312000 && p[k].width == 2196 && p[k].h_blank == 160 && p[k].h_front == 48 && p[k].h_sync == 32 && p[k].height == 1464 && p[k].v_blank == 7 &&
                   p[k].v_front == 3 && p[k].v_sync == 4 && p[k].h_positive && !p[k].v_positive && p[k].refresh_mhz / 1000 == 90);
        x[2] = 200;                                         /* a length that runs out of the block */
        finish(x);
        assert(surface_dp_pictures(x, 1, p, 8) == 2);
        x[0] = 0x40;                                        /* an extension of another kind */
        finish(x);
        assert(surface_dp_pictures(x, 1, p, 8) == 0);
    }
    {   /* pictures by number: 97, 95, this display's own 16 (144), one that is not among the four, and a sound block between */
        struct surface_dp_picture p[8];
        uint8_t x[128] = {2, 3, 17, 0, 0x23, 9, 7, 7, 0x40 | 5, 97, 95, 144, 5, 4};
        x[14] = 0x42; x[15] = 97; x[16] = 97;
        finish(x);
        assert(surface_dp_numbered(x, p, 8) == 6 && p[0].pixel_khz == 594000 && p[0].refresh_mhz == 60000 && p[1].pixel_khz == 297000 && p[1].refresh_mhz == 30000 && p[1].height == 2160);
        assert(p[2].width == 1920 && p[2].refresh_mhz == 60000 && p[3].width == 1280 && p[3].refresh_mhz == 60000 && surface_dp_numbered(x, p, 2) == 2);
        x[14] = 0x43;                                       /* a block that runs out of the collection */
        finish(x);
        assert(surface_dp_numbered(x, p, 8) == 4);
        x[20] ^= 1;
        assert(!surface_dp_numbered(x, p, 8));
    }
    puts("PASS: display's answers: abilities of a new and an old display, unknown values, identity and preferred picture of two displays, a wrong sum, a wrong header, an empty block");
    return 0;
}
