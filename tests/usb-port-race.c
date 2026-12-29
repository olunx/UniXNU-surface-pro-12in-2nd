/* SPDX-License-Identifier: MIT
 * Which port the system disk is taken on while it moves from the slow one to the fast one (xhci_wait_port, package/yoga-usb/xhci.c). The port
 * figures are those of the starts that needed a second try on the machine: ports 0x2202a0 0x2a1203 (port 1 empty after its reset, port 2 with
 * its link up). Built and run by tests/usb-port-race.sh. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "xhci.h"

static uint64_t now, slow_at, slow_gone, fast_at, reset_done;
static int resets, slow_answers;
void xhci_delay_us(uint64_t us) { now += us; }
uint64_t xhci_now_us(void) { return ++now; }
uint32_t xhci_rd32(uintptr_t a)
{
    if (a == 0x400) {                                                   /* port 1, USB 2 */
        if (now < slow_at || now >= slow_gone) return 0x2202a0;
        return reset_done && now >= reset_done ? 0x200e03 : 0x206e1;
    }
    if (a == 0x410) return now >= fast_at ? 0x2a1203 : 0x2a0;           /* port 2, SuperSpeed */
    return 0;
}
void xhci_wr32(uintptr_t a, uint32_t v)
{
    if (a == 0x400 && (v & 16)) { resets++; if (slow_answers) reset_done = now + 10000; }
    assert(a != 0x410 || !(v & (1u << 4 | 1u << 31)));                    /* a link that is up is never reset */
}
uint64_t xhci_rd64(uintptr_t a) { (void)a; return 0; }
void xhci_wr64(uintptr_t a, uint64_t v) { (void)a; (void)v; }

static uint32_t look(uint64_t slow, uint64_t gone, uint64_t fast, int answers, uint64_t *took)
{
    static uint32_t events[4 * XHCI_EVENT_TRBS];
    struct xhci x; memset(&x, 0, sizeof x); memset(events, 0, sizeof events);
    x.max_ports = 2; x.event = (void *)events; x.event_cycle = 1;
    now = 0; slow_at = slow; slow_gone = gone; fast_at = fast; slow_answers = answers; resets = 0; reset_done = 0;
    const uint32_t port = xhci_wait_port(&x, 3000);
    *took = now; return port;
}
int main(void)
{
    const uint64_t never = ~0ull; uint64_t took;
    assert(look(never, never, 50000, 0, &took) == 2 && took < 100000 && !resets);                  /* the usual start */
    assert(look(20000, 60000, 90000, 0, &took) == 2 && took < 150000 && resets == 1);              /* taken on the slow port while it moves: 0.1 s, not 1.5 and a failure */
    assert(look(20000, 60000, 2000000, 0, &took) == 2 && took < 2100000);                          /* the fast port late: looked at again after the reset gave up */
    assert(look(20000, never, never, 1, &took) == 1 && took < 150000 && resets == 1);              /* a cable without the fast wires: the slow port, as before */
    assert(look(never, never, never, 0, &took) == 0 && took >= 3000000 && took < 3100000);         /* no disk */
    assert(look(20000, 60000, never, 0, &took) == 0 && took < 4600000);
    puts("The system disk is found while it moves to the fast port: passed");
}
