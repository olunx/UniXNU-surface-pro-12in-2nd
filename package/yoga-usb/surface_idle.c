/* SPDX-License-Identifier: MIT */
/* cc -Wall -Wextra -Werror -Ipackage/yoga-usb tests/surface-idle.c package/yoga-usb/surface_idle.c -o /tmp/surface-idle && /tmp/surface-idle */
#include "surface_idle.h"

int surface_idle_take(struct surface_idle_core *core, unsigned mode, int boot_core, uint64_t ticks_to_pop, uint64_t need)
{
    if (mode == 0 || mode > 2 || (boot_core && mode < 2)) return 0;
    if (ticks_to_pop < need) {
        core->timer_near++;
        return 0;
    }
    if (core->skip) {
        core->skip--;
        core->backed_off++;
        return 0;
    }
    return 1;
}

void surface_idle_done(struct surface_idle_core *core, uint64_t ticks, uint64_t worth)
{
    core->rests++;
    core->rested += ticks;
    if (ticks >= worth) {
        core->streak = 0;
        return;
    }
    core->short_rests++;
    if (++core->streak >= 4) {
        core->streak = 0;
        core->skip = 64;
    }
}

int surface_idle_refused(struct surface_idle_core *core, int32_t result)
{
    core->last_refusal = result;
    return ++core->refused >= 8;
}
