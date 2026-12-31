/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-typec.c package/yoga-usb/surface_typec.c */
/* surface_typec.c: the two requests byte for byte, and reports of a display on all four lanes, a dock with two, a display that
 * leaves, a disk, an empty port, other messages on the channel, and malformed ones. */
#include "surface_typec.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t report(uint8_t *m, uint8_t port, uint8_t way, uint8_t use, uint16_t mode, uint8_t data)
{
    static const uint8_t head[12] = {0x0c, 0x80, 0, 0, 2, 0, 0, 0, 0x16, 0, 0, 0};
    memset(m, 0, 32);
    memcpy(m, head, 12);
    m[12] = port; m[13] = way; m[14] = use;
    m[16] = 0x5e; m[17] = 0x04;                             /* the maker's number: not used */
    m[18] = (uint8_t)mode; m[19] = (uint8_t)(mode >> 8);
    m[20] = data;
    return 32;
}

int main(void)
{
    uint8_t m[40];
    struct surface_typec_report r;
    struct surface_typec_plan p;

    static const uint8_t on[24] = {0x0c, 0x80, 0, 0, 1, 0, 0, 0, 0x15, 0, 0, 0, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    static const uint8_t ack[24] = {0x0c, 0x80, 0, 0, 1, 0, 0, 0, 0x15, 0, 0, 0, 0x11, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    assert(surface_typec_enable(m) == 24 && !memcmp(m, on, 24));
    assert(surface_typec_acknowledge(m, 1) == 24 && !memcmp(m, ack, 24));

    /* a display on all four lanes, plug reversed, pin assignment C, hot plug high */
    assert(surface_typec_read(m, report(m, 1, 1, 2, 0xff01, 3 | 0x40), &r) == 1);
    assert(r.port == 1 && r.orientation == SURFACE_TYPEC_REVERSED && r.lanes_use == SURFACE_TYPEC_DP4 && r.display && r.pin == 'C' && r.sink && !r.attention);
    p = surface_typec_plan(&r);
    assert(p.lanes == 4 && p.reversed);
    /* the same display asks to be looked at */
    assert(surface_typec_read(m, report(m, 1, 1, 2, 0xff01, 3 | 0xc0), &r) == 1 && r.attention && surface_typec_plan(&r).lanes == 4);
    /* a dock: two lanes of each, pin assignment D, the other way round */
    assert(surface_typec_read(m, report(m, 0, 0, 3, 0xff01, 4 | 0x40), &r) == 1 && r.pin == 'D');
    p = surface_typec_plan(&r);
    assert(p.lanes == 2 && !p.reversed);
    /* the adapter is in, no display behind it yet */
    assert(surface_typec_read(m, report(m, 0, 0, 2, 0xff01, 3), &r) == 1 && !r.sink && surface_typec_plan(&r).lanes == 0);
    /* DisplayPort ended: the lanes are nobody's */
    assert(surface_typec_read(m, report(m, 0, 0, 0, 0xff01, 0), &r) == 1 && r.display && !r.pin && surface_typec_plan(&r).lanes == 0);
    /* a disk: USB 3, no alternate mode */
    assert(surface_typec_read(m, report(m, 0, 1, 1, 0, 0x40), &r) == 1 && !r.display && !r.sink && r.lanes_use == SURFACE_TYPEC_USB3 && surface_typec_plan(&r).lanes == 0);
    /* nothing in the port; an orientation number that does not exist reads as no plug */
    assert(surface_typec_read(m, report(m, 1, 2, 0, 0, 0), &r) == 1 && r.orientation == SURFACE_TYPEC_NO_PLUG);
    assert(surface_typec_read(m, report(m, 1, 7, 2, 0xff01, 3 | 0x40), &r) == 1 && r.orientation == SURFACE_TYPEC_NO_PLUG && surface_typec_plan(&r).lanes == 0);
    /* a pin assignment that does not exist */
    assert(surface_typec_read(m, report(m, 1, 0, 2, 0xff01, 9 | 0x40), &r) == 1 && !r.pin);

    /* the code as this machine's control processor sends it (ff000016: build ff69f2d's log): a report all the same */
    (void)report(m, 1, 1, 2, 0xff01, 3 | 0x40);
    m[11] = 0xff;
    assert(surface_typec_read(m, 32, &r) == 1 && r.port == 1 && r.display && r.sink && surface_typec_plan(&r).lanes == 4);
    m[8] = 0x15;                                            /* ff000015 is no report */
    assert(surface_typec_read(m, 32, &r) == 0);
    /* the answer to our request, the battery part's message, a short message: not reports */
    (void)report(m, 0, 0, 0, 0, 0);
    m[4] = 1; m[8] = 0x15;
    assert(surface_typec_read(m, 16, &r) == 0);
    (void)report(m, 0, 0, 0, 0, 0);
    m[0] = 0x0a;
    assert(surface_typec_read(m, 32, &r) == 0);
    assert(surface_typec_read(m, 8, &r) == 0);
    /* malformed: a report cut short, a port this machine does not have */
    assert(surface_typec_read(m, report(m, 0, 0, 2, 0xff01, 3) - 4, &r) == -1);
    assert(surface_typec_read(m, report(m, 2, 0, 2, 0xff01, 3), &r) == -1);
    puts("PASS: USB-C reports: both requests, a display on four lanes, a dock on two, attention, leaving, a disk, an empty port, other and malformed messages");
    return 0;
}
