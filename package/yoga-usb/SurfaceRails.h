// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Requests to the always-on processor (SurfaceRails.cpp). They wait by spinning, a few milliseconds at most, and need no other driver.
#ifdef __cplusplus
extern "C" {
#endif
// A supply rail of the power chips on, at full strength, at this voltage; with 0 millivolts a clock output of theirs ("C6A_E0"), which has
// no voltage. name as in the command database ("L2F_E0"). 0, or the step that failed.
int surface_rail_on(const char *name, unsigned millivolt);
// This processor's request for the rail withdrawn; the rail goes off when nobody else asks for it.
int surface_rail_off(const char *name);
// A shared supply of the chip ("mxc.lvl") at least at this level (Linux's numbers: 64 low, 256 nominal), or its highest below that.
int surface_level_on(const char *name, unsigned level);
// This processor's request for it withdrawn, if surface_level_on was called for it once only since the start: the request is one for all
// drivers here, and a second call is another driver's (the cameras ask for "mxc.lvl" and keep it). 0 withdrawn, 1 kept, or the step that failed.
int surface_level_off(const char *name);
// Up to four voters of the way to memory ("MM0", "SH0", "MC0") asked for all they have. There is no way back but the next start: what the
// firmware had asked for cannot be read, and less than that could stop the machine. 0, or the step that failed.
int surface_bus_on(const char *const *names, unsigned count);
// One text message ("{class: gpu, res: acd, val: 1}") to its mailbox. 0, or the step that failed. Threads only.
int surface_aoss_send(const char *text);
#ifdef __cplusplus
}
#endif
