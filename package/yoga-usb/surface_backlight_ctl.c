/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The panel's brightness as a sysctl value, 0 to 100 (SurfaceBacklight.cpp does the work). Reading is open to all, changing needs root:
 *     sysctl kern.surface_brightness
 *     sudo sysctl kern.surface_brightness=40
 * It reads -1, and a change is refused (ENXIO), in a boot whose entry does not let the brightness be set or where the output was not
 * found as expected. Built with the BSD side's flags, as surface_cell_ctl.c is.
 *
 * Round 82, for the display driver (scripts/build-yoga-display.py): how many pixels across macOS draws at, as the menu bar tool knows
 * it after a size was chosen there (any user may write it; the display driver takes it at the next frame if it is one of its sizes):
 *     sysctl kern.surface_display_draws=3512
 * After a sleep macOS can change the size it draws at without naming it to the driver: on waking it names the first size, which the
 * driver does not follow (round 77), and a later choice of that first size is then no news to macOS's display side, so no naming
 * comes. Boot 61 of 2026-12-23: 100% in use, a sleep, 125% chosen, and the panel showed the upper left of the larger picture.
 *
 * Round 84: whether the panel's light goes out when macOS puts the display to sleep (SurfaceSleep.cpp, surface_sleep_light), 1 at
 * the start:
 *     sudo sysctl kern.surface_display_off=0   as before round 84: the light stays at its least */
#include <sys/param.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern int surface_backlight_get(void);
extern int surface_backlight_ask(int percent);
volatile uint32_t surface_display_asked;                   /* pixels across; taken and cleared by the display driver */
static uint32_t surface_display_last;
int surface_display_off = 1;

static int
surface_display_draws SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = (int)surface_display_last;
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value < 640 || value > 8192) {
		return EINVAL;
	}
	surface_display_last = (uint32_t)value;
	surface_display_asked = (uint32_t)value;
	return 0;
}

/*
 * 2026-12-27, switch turn: which way up an upright size is shown (SurfaceScale.h turned). 0: the picture's top at the panel's left
 * edge; 1: at its right edge. The display driver reads it at every frame and the touch screen at every touch, so a change shows
 * with the next picture. Any user may set it (the menu bar tool's switch). The upright size is offered by default since the owner
 * used it on the machine (build e534c46, 2026-12-28: the picture upright, touches in place); with surface-turn=0 the size is not
 * offered and this value does not exist.
 */
volatile uint32_t surface_turn_way;
volatile uint32_t surface_display_turned;                  /* 1 while macOS draws an upright size; set by the display driver */
extern unsigned surface_switch_get(const char *name, unsigned otherwise);

static int
surface_turn SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = (int)surface_turn_way;
	if (surface_switch_get("turn", 1) == 0) {
		return ENXIO;
	}
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value < 0 || value > 1) {
		return EINVAL;
	}
	surface_turn_way = (uint32_t)value;
	return 0;
}

static int
surface_brightness SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_backlight_get();
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	if (value < 0 || value > 100) {
		return EINVAL;
	}
	return surface_backlight_ask(value) ? ENXIO : 0;
}

SYSCTL_PROC(_kern, OID_AUTO, surface_display_draws, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, surface_display_draws, "I", "Pixels across that macOS draws at, as the menu bar tool knows it");
SYSCTL_PROC(_kern, OID_AUTO, surface_turn, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, surface_turn, "I", "Which way up an upright display size is shown: 0 or 1");
SYSCTL_PROC(_kern, OID_AUTO, surface_brightness, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_brightness, "I", "Panel brightness, 0 to 100");
SYSCTL_INT(_kern, OID_AUTO, surface_display_off, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_display_off, 0, "Panel light out when macOS puts the display to sleep (1) or kept at its least (0)");
