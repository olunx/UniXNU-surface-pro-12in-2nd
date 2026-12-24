/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Switches of branch optim that can be thrown while the system runs, each the way back from something new:
 *     sudo sysctl kern.surface_touch_fingers=0   the touchscreen makes the one pointer again (1: fingers to macOS as a touch screen;
 *                                                SurfaceInput.cpp, surface_screen.h)
 *     sudo sysctl kern.surface_cpu_governor=0    the processor at its ceiling again (1: its speed follows the load; SurfacePerf.cpp,
 *                                                SurfaceGovernor.h)
 *     sudo sysctl kern.surface_dp=N              how far the external display goes (SurfaceDp.cpp): below 2 the ports' reports are
 *                                                logged and acknowledged, 2 a display that is plugged in is asked what it is. The start's value
 *                                                is the boot switch's (surface-dp, or dp:N in surface-on); with that at 0 nothing
 *                                                runs and this does nothing.
 * Built with the BSD side's flags, as surface_cell_ctl.c is. */
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

int surface_touch_fingers = 1;
int surface_cpu_governor = 1;
int surface_dp_stage = 0;

SYSCTL_INT(_kern, OID_AUTO, surface_touch_fingers, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_touch_fingers, 0, "Touchscreen fingers to macOS as a touch screen (1) or as one pointer (0)");
SYSCTL_INT(_kern, OID_AUTO, surface_dp, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_dp_stage, 0, "External display: 1 log the ports' reports, 2 ask the display");
SYSCTL_INT(_kern, OID_AUTO, surface_cpu_governor, CTLFLAG_RW | CTLFLAG_LOCKED, &surface_cpu_governor, 0, "Processor speed follows the load (1) or stays at its ceiling (0)");
