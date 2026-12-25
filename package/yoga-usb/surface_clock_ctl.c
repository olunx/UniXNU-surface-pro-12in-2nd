/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A clock that goes on through a sleep, for the kernel's calendar (round 84).
 *
 * This kernel is built without Apple's always-on hardware clock, so at a wake it works out how long it slept in one of two ways
 * (osfmk/kern/clock.c, clock_wakeup_calendar_legacy): from a real-time clock asked through the platform expert, which this port has
 * none of, or from "kern.monotonicclock_usecs", a sysctl that a driver provides on machines that have such a clock: microseconds
 * that only ever go up, with the system time (mach_absolute_time) at the same moment. Without either the time of day stood still
 * while the machine slept: boot 61 of 2026-12-23 slept 105 s and its clock was 105 s behind afterwards.
 *
 * The processor's counter is such a clock here: this board's sleep leaves it running (the sleep driver measures the sleep by it),
 * while mach_absolute_time is set back at every wake to where it stopped. The kernel looks for the name once, when it sets up its
 * calendar at the start of IOKit, and this sysctl is registered before that with the kernel's own (CTLFLAG_KERN: the kernel itself
 * reads it, which a sysctl without that flag refuses). The kernel requires the
 * monotonic clock never to be behind the system time: the system time is read first, and a second is added.
 * Since round 89 the name is our own, kern.surface_clock_usecs, here and in the kernel (patches/xnu/surface-own-clock-name.patch): macOS's time
 * library took Apple's name for a clock chip that is not here, and the location service ended itself over it at every start.
 * Built with the BSD side's flags, as surface_cell_ctl.c is. */
#include <kern/clock.h>
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern uint64_t ml_get_hwclock(void);                   /* osfmk/arm64/machine_routines.c: the counter, in mach_absolute_time's units */

struct surface_latched_time {                           /* osfmk/kern/clock.c: struct latched_time */
	uint64_t monotonic_time_usec;
	uint64_t mach_time;
};

static int
surface_monotonic_clock SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	struct surface_latched_time now;
	uint64_t nanoseconds = 0;

	now.mach_time = mach_absolute_time();
	absolutetime_to_nanoseconds(ml_get_hwclock(), &nanoseconds);
	now.monotonic_time_usec = nanoseconds / 1000 + 1000000;
	return SYSCTL_OUT(req, &now, sizeof(now));
}

SYSCTL_PROC(_kern, OID_AUTO, surface_clock_usecs, CTLTYPE_STRUCT | CTLFLAG_RD | CTLFLAG_KERN | CTLFLAG_LOCKED, NULL, 0, surface_monotonic_clock, "S,latched_time",
    "Microseconds that go on through a sleep, with the system time at the same moment");
