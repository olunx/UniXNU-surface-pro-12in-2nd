/* SPDX-License-Identifier: MIT */
/* When an idle core waits in the firmware's retention state: the decision alone, without hardware (tests/surface-idle.c). */
#ifndef SURFACE_IDLE_H
#define SURFACE_IDLE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Linux's glymur.dtsi gives the one state of a core on this chip family (cpu_c4 "ret", arm,psci-suspend-param 0x00000004):
 * 180 us to enter, 320 us to leave, worth taking from 1000 us of rest. A retention state: bit 30 (power down) is clear. */
#define SURFACE_IDLE_STATE        0x00000004u
#define SURFACE_IDLE_ENTER_US     180u
#define SURFACE_IDLE_LEAVE_US     320u
#define SURFACE_IDLE_WORTH_US     1000u

struct surface_idle_core {
    uint64_t rests;        /* waits in the retention state */
    uint64_t rested;       /* ticks spent in them */
    uint64_t short_rests;  /* of them: ended before the state was worth taking */
    uint64_t timer_near;   /* not taken: the core's own timer was too near */
    uint64_t backed_off;   /* not taken: the last ones were short */
    uint32_t streak;       /* short rests in a row */
    uint32_t skip;         /* idle periods still to leave to WFI */
    uint32_t refused;      /* the firmware's refusals */
    int32_t last_refusal;
};

/* 1: take the retention state for this idle period. `mode` 0 off, 1 the other cores, 2 the boot core too.
 * `ticks_to_pop` is the time to the core's own next timer; `need` the least of it that is worth the state. */
int surface_idle_take(struct surface_idle_core *core, unsigned mode, int boot_core, uint64_t ticks_to_pop, uint64_t need);
/* After a wait of `ticks`: `worth` is the least that pays. After four short ones in a row the next 64 idle periods are WFI's. */
void surface_idle_done(struct surface_idle_core *core, uint64_t ticks, uint64_t worth);
/* After a refusal. 1: stop asking the firmware at all (eight refusals on this core). */
int surface_idle_refused(struct surface_idle_core *core, int32_t result);

#ifdef __cplusplus
}
#endif
#endif
