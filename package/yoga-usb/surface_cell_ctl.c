/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The owner's switches for the 5G data connection while the system runs, and its counters, as sysctl values (SurfaceModem.cpp does the
 * work). Reading is open to all, changing needs root:
 *     sysctl kern.surface_cell_data kern.surface_cell_roaming kern.surface_cell_state kern.surface_cell_rx_bytes kern.surface_cell_tx_bytes
 *     sudo sysctl kern.surface_cell_roaming=1
 * state: registered (0 no, 1 home, 2 roaming) + 16 if connected + 256 times the signal (0 to 31, 99 unknown). The switches exist only in a
 * boot whose entry starts the data connection; elsewhere a change is refused (ENXIO). Built with the BSD side's flags, as UniXNU-sheng's
 * package/BootDiagExport.c is, which declares its sysctl values the same way. */
#include <sys/param.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern int surface_cellular_set(int what, int value);
extern uint64_t surface_cellular_get(int what);

static int
surface_cell_switch SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
	int value = (int)surface_cellular_get(arg2);
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	return surface_cellular_set(arg2, value != 0) ? ENXIO : 0;
}

static int
surface_cell_state SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = (int)(surface_cellular_get(2) | surface_cellular_get(3) << 4 | (surface_cellular_get(4) & 0xff) << 8);
	return sysctl_handle_int(oidp, &value, 0, req);
}

static int
surface_cell_bytes SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
	uint64_t value = surface_cellular_get(arg2);
	return sysctl_handle_quad(oidp, &value, 0, req);
}

SYSCTL_PROC(_kern, OID_AUTO, surface_cell_data, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, surface_cell_switch, "I", "5G mobile data: 1 on, 0 off");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_roaming, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 1, surface_cell_switch, "I", "5G data when roaming: 1 yes, 0 no");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_state, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, surface_cell_state, "I", "5G: registered, connected, signal");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_rx_bytes, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 5, surface_cell_bytes, "Q", "5G bytes received since the start");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_tx_bytes, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 6, surface_cell_bytes, "Q", "5G bytes sent since the start");
