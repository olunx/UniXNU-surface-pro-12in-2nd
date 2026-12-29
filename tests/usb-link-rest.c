/* SPDX-License-Identifier: MIT
 * The system disk's link to rest and back (xhci_link_rest, xhci_link_wake, package/yoga-usb/xhci.c) against a small model of a controller: one
 * SuperSpeed port, the command ring and the event ring. Built and run by tests/usb-link-rest.sh. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "xhci.h"

#define OP 0x1000u
#define DB 0x3000u
#define IR 0x2000u
#define PORT2 (OP + 0x410u)
static uint64_t now, settles;
static uint32_t state, wanted, stopped, clears, slow, stuck, refuse, enabled = 1;
static uint32_t runs = 1u << 1 | 1u << 3 | 1u << 4, already;         /* the endpoints that run; stops answered "stopped already" */
static uint8_t arena[8192] __attribute__((aligned(64)));
static struct xhci x;
static uint32_t events, cycle = 1;
void xhci_delay_us(uint64_t us) { now += us; }
uint64_t xhci_now_us(void) { return ++now; }
uint64_t xhci_rd64(uintptr_t a) { (void)a; return 0; }
void xhci_wr64(uintptr_t a, uint64_t v) { (void)a; (void)v; }
uint32_t xhci_rd32(uintptr_t a)
{
    if (a == PORT2) {
        if (state != wanted && now >= settles && !stuck) state = wanted;
        return 1u | (enabled ? 2u : 0u) | state << 5 | 1u << 9 | 5u << 10;
    }
    return 0x2a0;
}
static void post(uint64_t trb, uint32_t code)
{
    uint32_t *e = (uint32_t *)(x.event + 16 * events);
    e[0] = (uint32_t)trb; e[1] = (uint32_t)(trb >> 32); e[2] = code << 24; e[3] = 33u << 10 | cycle;
    if (++events == XHCI_EVENT_TRBS) { events = 0; cycle ^= 1; }
}
void xhci_wr32(uintptr_t a, uint32_t v)
{
    if (a == PORT2) {
        assert(!(v & 2u) && !(v & 1u << 4) && !(v & 1u << 31));        /* never disabled, never reset */
        if (v & 1u << 16) { wanted = v >> 5 & 15; settles = now + slow; if (wanted == 3) assert(stopped == 3 && !runs); }
        if (v & 1u << 22) ++clears;
    }
    if (a == DB && !v) {                                                /* one command each time */
        static uint32_t taken;
        const uint32_t *c = (const uint32_t *)(x.cmd.base + 16 * taken);
        assert((c[3] >> 10 & 63) == 15 && c[3] >> 23 & 1 && c[3] >> 24 == 7);
        const uint32_t dci = c[3] >> 16 & 31;
        assert(dci == (stopped == 0 ? 1u : stopped == 1 ? 4u : 3u));
        ++stopped;
        /* A real controller stops an endpoint that runs, and refuses with 19 (context state error) to stop one that is stopped. */
        const uint32_t code = refuse ? 5 : runs >> dci & 1 ? 1 : 19;
        if (code == 19) ++already;
        if (code == 1) runs &= ~(1u << dci);
        post(x.dma_bus_base + (uint64_t)((const uint8_t *)c - x.dma), code);
        if (++taken == x.cmd.count - 1) taken = 0;
    }
}

int main(void)
{
    x.op = OP; x.db = DB; x.ir0 = IR; x.max_ports = 2; x.dma = arena; x.dma_bus_base = 0x800000000ull; x.dma_size = sizeof arena;
    x.cmd = (struct xhci_ring){arena, XHCI_CMD_TRBS, 0, 1}; x.event = arena + 4096; x.event_cycle = 1;
    struct xhci_device d; memset(&d, 0, sizeof d); d.slot = 7; d.port = 2;
    const uint32_t dci[3] = {1, 4, 3};
    for (int n = 0; n < 50; ++n) {                                      /* past the end of both rings */
        slow = 300u * (n % 5); stopped = 0;
        assert(!xhci_link_rest(&x, &d, dci, 3) && state == 3 && stopped == 3);
        now += 3600ull * 1000000;                                       /* an hour */
        assert(!xhci_link_wake(&x, &d) && state == 0);
        runs |= n % 2 ? 1u << 3 | 1u << 4 : 1u << 4;                    /* what was used meanwhile: never the control endpoint, as on the machine */
    }
    assert(already == 25 * 2 + 24);                                       /* and those left stopped did not keep the link up */
    assert(clears == 100);
    assert(!xhci_link_wake(&x, &d) && clears == 100);                   /* awake already: nothing is written */
    stopped = 0; refuse = 1; assert(xhci_link_rest(&x, &d, dci, 3) == -2 && state == 0); refuse = 0;     /* any other refusal: the link stays up */
    stopped = 0; assert(!xhci_link_rest(&x, &d, dci, 3));               /* does not come back: said, within a second or so */
    { const uint64_t t = now; stuck = 1; assert(xhci_link_wake(&x, &d) == -1 && now - t < 1100000); stuck = 0; }
    assert(!xhci_link_wake(&x, &d));
    stopped = 0; assert(!xhci_link_rest(&x, &d, dci, 3)); enabled = 0; assert(xhci_link_wake(&x, &d) == -2);         /* the disk was taken out */
    assert(xhci_link_rest(&x, &d, dci, 3) == -1);
    puts("The system disk's link: to rest and back, refused, stuck, gone: passed");
}
