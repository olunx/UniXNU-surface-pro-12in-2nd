/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-dp-link.c package/yoga-usb/surface_dp_link.c */
/* surface_dp_link.c against numbers known from elsewhere: the owner's display (Apple Studio Display: 3840 x 2160 at 59.998 Hz,
 * 529190 kHz, four lanes at 5.4 Gbit/s), the clock and stream words Linux's drivers arrive at for common pictures, and the
 * transfer units the OPPO Pad Mini port measured on its machine. */
#include "surface_dp_link.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    assert(surface_dp_rate_of(0x14) == 540 && surface_dp_rate_of(0x1e) == 810 && !surface_dp_rate_of(0x15) && surface_dp_code_of(270) == 0x0a && !surface_dp_code_of(300));
    /* The owner's picture: four lanes at 5.4 carry it, two do not, and 8.1 on two just does; 2.7 on four does not. */
    assert(surface_dp_fits(529190, 540, 4) && !surface_dp_fits(529190, 540, 2) && surface_dp_fits(529190, 810, 2) && !surface_dp_fits(529190, 270, 4));
    assert(surface_dp_lowest_rate(529190, 540, 4) == 540 && surface_dp_lowest_rate(148500, 540, 4) == 162 && !surface_dp_lowest_rate(529190, 270, 4));
    assert(!surface_dp_fits(0, 540, 4) && !surface_dp_fits(1000, 540, 0) && !surface_dp_fits(1000, 541, 4));

    /* Training. Four lanes: the clock found on all, then on three; equalised with and without the lanes aligned. */
    uint8_t s[6] = {0x11, 0x11, 0, 0, 0, 0};
    assert(surface_dp_clock_locked(s, 4) && surface_dp_clock_locked(s, 2) && !surface_dp_equalized(s, 4));
    s[1] = 0x01;
    assert(!surface_dp_clock_locked(s, 4) && surface_dp_clock_locked(s, 3) && !surface_dp_clock_locked(s, 0));
    memcpy(s, (uint8_t[6]){0x77, 0x77, 0x01, 0, 0, 0}, 6);
    assert(surface_dp_equalized(s, 4));
    s[2] = 0x80;
    assert(!surface_dp_equalized(s, 4));
    /* What is asked for: lane 0 swing 1, lane 1 swing 2 with emphasis 1, lane 3 emphasis 3: the highest of each, emphasis held to 3 - swing. */
    memcpy(s, (uint8_t[6]){0, 0, 0, 0, 0x61, 0xc0}, 6);
    uint8_t v = 9, p = 9;
    surface_dp_asked_levels(s, 4, &v, &p);
    assert(v == 2 && p == 1);
    surface_dp_asked_levels(s, 2, &v, &p);
    assert(v == 2 && p == 1);
    assert(surface_dp_level_byte(0, 0) == 0 && surface_dp_level_byte(2, 1) == 0x0a && surface_dp_level_byte(3, 0) == 0x07 && surface_dp_level_byte(0, 3) == 0x38);
    /* Falling back: no clock at 5.4 on four lanes: 2.7; at the lowest rate with the clock on two of four: two lanes at the highest. */
    uint32_t rate = 540;
    unsigned lanes = 4;
    memset(s, 0, 6);
    assert(surface_dp_fall_back(0, s, &rate, 540, &lanes) && rate == 270 && lanes == 4);
    rate = 162;
    s[0] = 0x11;
    assert(surface_dp_fall_back(0, s, &rate, 540, &lanes) && rate == 540 && lanes == 2);
    rate = 162;
    lanes = 1;
    assert(!surface_dp_fall_back(0, s, &rate, 540, &lanes));
    /* The clock held and the second pattern failed: fewer lanes at the highest rate; the clock lost meanwhile: a lower rate. */
    rate = 540; lanes = 4;
    memcpy(s, (uint8_t[6]){0x11, 0x11, 0, 0, 0, 0}, 6);
    assert(surface_dp_fall_back(1, s, &rate, 540, &lanes) && rate == 540 && lanes == 2);
    rate = 540; lanes = 4; s[1] = 0;
    assert(surface_dp_fall_back(1, s, &rate, 540, &lanes) && rate == 270 && lanes == 4);
    rate = 300;
    assert(!surface_dp_fall_back(0, s, &rate, 540, &lanes));

    /* The pixel clock. 148.5 MHz out of 1350: 11/100 exactly, the divider's three registers as the clock driver writes them. */
    struct surface_dp_clock c;
    surface_dp_pixel_clock(148500, 1350000, &c);
    assert(c.m == 11 && c.n == 100 && c.divided && c.m_reg == 11 && c.n_reg == (~89u & 0xffff) && c.d_reg == (~100u & 0xffff));
    uint32_t mvid, nvid;
    surface_dp_stream_clock(&c, 540, 1350000, 0, &mvid, &nvid);          /* 148.5 / 540 = 55 / 200, scaled up: 327 times */
    assert(mvid == 55u * 327 && nvid == 200u * 327 && (uint64_t)mvid * 540000 == (uint64_t)nvid * 148500);
    surface_dp_stream_clock(&c, 270, 1350000, 0, &mvid, &nvid);
    assert((uint64_t)mvid * 270000 == (uint64_t)nvid * 148500);
    surface_dp_stream_clock(&c, 810, 1350000, 0, &mvid, &nvid);
    assert((uint64_t)mvid * 810000 == (uint64_t)nvid * 148500);
    surface_dp_pixel_clock(148500, 810000, &c);                         /* the lowest rate: its source is 810 MHz */
    surface_dp_stream_clock(&c, 162, 810000, 0, &mvid, &nvid);
    assert(c.m == 11 && c.n == 60 && (uint64_t)mvid * 162000 == (uint64_t)nvid * 148500);
    /* The owner's picture: 52919/135000 has no 16-bit form; the nearest is within one part in a million, and the stream words say the same. */
    surface_dp_pixel_clock(529190, 1350000, &c);
    assert(c.divided && c.m <= 0xffff && c.n <= 0xffff && c.m < c.n);
    const double is = 1350000.0 * c.m / c.n;
    assert(is > 529190 - 0.6 && is < 529190 + 0.6);
    surface_dp_stream_clock(&c, 540, 1350000, 0, &mvid, &nvid);
    assert(nvid >= 0x8000 && (double)mvid / nvid > 0.97998 && (double)mvid / nvid < 0.97999);          /* 529.19 / 540 */
    uint32_t wide_m, wide_n;
    surface_dp_pixel_clock(529190 / 2, 1350000, &c);
    surface_dp_stream_clock(&c, 540, 1350000, 1, &wide_m, &wide_n);
    assert((double)wide_m / wide_n > 0.97998 && (double)wide_m / wide_n < 0.97999);
    /* No divider when the clock is the source itself, and nothing sensible asked for. */
    surface_dp_pixel_clock(1350000, 1350000, &c);
    assert(!c.divided && c.m == 1 && c.n == 1);
    surface_dp_pixel_clock(0, 1350000, &c);
    assert(!c.divided);

    /* The plain estimate of the transfer unit against what Linux arrives at for pictures that need no second boundary. */
    uint32_t tu, boundary;
    surface_dp_transfer_unit(529190, 3840, 540, 4, &tu, &boundary);
    assert(tu >= 31 && tu <= 63 && (boundary & 0xffff) && (boundary & 0xffff) <= tu + 1);
    printf("the owner's picture, estimated: tu %u, valid %u, delay %u (Linux: 33, 25, 17)\n", tu, boundary & 0xffff, boundary >> 16);
    surface_dp_transfer_unit(0, 3840, 540, 4, &tu, &boundary);
    assert(tu == 63 && !boundary);

    /* The timing words of the owner's picture: 3920 x 2250 in all, sync 32 and 8 lines, front 8 and 12, horizontal sync positive. */
    const struct surface_dp_picture owner = {529190, 3840, 2160, 80, 90, 8, 32, 12, 8, 1, 0, 0, 59998};
    struct surface_dp_timing t;
    surface_dp_timing(&owner, &t);
    assert(t.total == (2250u << 16 | 3920) && t.start == (78u << 16 | 72) && t.sync == (1u << 31 | 8u << 16 | 32) && t.active == (2160u << 16 | 3840));
    assert(t.hsync_ctl == (3920u << 16 | 32) && t.vsync_period == 2250u * 3920 && t.vsync_pulse == 8u * 3920);
    assert(t.display_hctl == ((3920u - 8 - 1) << 16 | 72) && t.v_start == 78u * 3920 + 72 && t.v_end == (2250u - 12) * 3920 - 1 - 8);
    /* As Linux words it: the last line of the picture ends 8 pixels before the line's end, 12 lines before the frame's. */
    assert(t.v_end - t.v_start + 1 == 2160u * 3920 - 80);
    assert(surface_dp_link_word(4, 1, 0) == (2u << 13 | 0x100 | 7 | 3u << 4 | 0x40) && surface_dp_link_word(2, 0, 1) == (2u << 13 | 0x100 | 7 | 1u << 4 | 0x400));
    puts("PASS: DisplayPort link arithmetic: rates, training rules, the pixel clock's fraction, stream words, timing words");
    return 0;
}
