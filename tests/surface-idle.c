/* SPDX-License-Identifier: MIT */
/* cc -Wall -Wextra -Werror -Ipackage/yoga-usb tests/surface-idle.c package/yoga-usb/surface_idle.c -o /tmp/surface-idle && /tmp/surface-idle */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "surface_idle.h"

int main(void)
{
    struct surface_idle_core c;
    const uint64_t need = 2000, worth = 1000;
    memset(&c, 0, sizeof(c));
    /* Off, and the boot core only with mode 2. */
    assert(!surface_idle_take(&c, 0, 0, ~0ull, need) && !surface_idle_take(&c, 3, 0, ~0ull, need));
    assert(!surface_idle_take(&c, 1, 1, ~0ull, need) && surface_idle_take(&c, 2, 1, ~0ull, need));
    assert(c.timer_near == 0 && c.backed_off == 0);
    /* The core's own timer too near: WFI, counted. */
    assert(!surface_idle_take(&c, 1, 0, need - 1, need) && c.timer_near == 1);
    assert(surface_idle_take(&c, 1, 0, need, need));
    /* Long rests never back off. */
    for (int i = 0; i < 100; ++i) surface_idle_done(&c, worth, worth);
    assert(c.rests == 100 && c.rested == 100 * worth && c.short_rests == 0 && c.skip == 0);
    /* Three short ones and a long one: no back-off; four in a row: the next 64 idle periods are left to WFI. */
    for (int i = 0; i < 3; ++i) surface_idle_done(&c, worth - 1, worth);
    surface_idle_done(&c, worth, worth);
    assert(c.skip == 0 && c.streak == 0 && c.short_rests == 3);
    for (int i = 0; i < 4; ++i) surface_idle_done(&c, 10, worth);
    assert(c.skip == 64 && c.short_rests == 7);
    for (int i = 0; i < 64; ++i) assert(!surface_idle_take(&c, 1, 0, ~0ull, need));
    assert(c.backed_off == 64 && surface_idle_take(&c, 1, 0, ~0ull, need));
    /* A timer that is too near does not use up the back-off. */
    for (int i = 0; i < 4; ++i) surface_idle_done(&c, 10, worth);
    assert(!surface_idle_take(&c, 1, 0, 1, need) && c.skip == 64);
    /* The firmware's refusals: the eighth says stop. */
    for (int i = 0; i < 7; ++i) assert(!surface_idle_refused(&c, -2));
    assert(surface_idle_refused(&c, -3) && c.last_refusal == -3 && c.refused == 8);
    assert((SURFACE_IDLE_STATE & 0x40000000u) == 0);          /* a retention state: the core is not powered down */
    printf("PASS: idle rest: mode and boot core, the timer's distance, back-off after four short rests, eight refusals\n");
    return 0;
}
