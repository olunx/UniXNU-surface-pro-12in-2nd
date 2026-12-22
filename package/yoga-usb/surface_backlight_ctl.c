/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The panel's brightness as a sysctl value, 0 to 100 (SurfaceBacklight.cpp does the work). Reading is open to all, changing needs root:
 *     sysctl kern.surface_brightness
 *     sudo sysctl kern.surface_brightness=40
 * It reads -1, and a change is refused (ENXIO), in a boot whose entry does not let the brightness be set or where the output was not
 * found as expected. Built with the BSD side's flags, as surface_cell_ctl.c is. */
#include <sys/param.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern int surface_backlight_get(void);
extern int surface_backlight_ask(int percent);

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

SYSCTL_PROC(_kern, OID_AUTO, surface_brightness, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_brightness, "I", "Panel brightness, 0 to 100");
