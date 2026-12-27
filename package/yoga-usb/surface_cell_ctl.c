/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The owner's switches for the 5G data connection while the system runs, and its counters, as sysctl values (SurfaceModem.cpp does the
 * work). Reading is open to all. Changing was root's until round 81; since then any user of this machine may (the owner, 2026-12-23: the
 * password at every switch is to go unless the system demands it, and it does not: who may write these values is this file's choice):
 *     sysctl kern.surface_cell_data kern.surface_cell_roaming kern.surface_cell_state kern.surface_cell_rx_bytes kern.surface_cell_tx_bytes
 *     sysctl kern.surface_cell_roaming=1
 * state: registered (0 no, 1 home, 2 roaming) + 16 if connected + 256 times the signal (0 to 31, 99 unknown) + 65536 times the
 * generation (2 to 5: 4 LTE, 5 5G; 0 not known). The switches exist only in a
 * boot whose entry starts the data connection; elsewhere a change is refused (ENXIO). Built with the BSD side's flags, as UniXNU-sheng's
 * package/BootDiagExport.c is, which declares its sysctl values the same way.
 *
 * The networks around (round 80), for the menu bar tool's "运营商":
 *     sysctl kern.surface_cell_scan             0 never looked, 1 asked, 2 looking, 3 done, 4 failed; -1 without the connection
 *     sysctl kern.surface_cell_scan=1           look for networks now (any user: it changes nothing but takes a minute or three)
 *     sysctl kern.surface_cell_operators        the list of the last look, a network a line: number, state, signal, name (tabs between)
 *     sysctl kern.surface_cell_operator         "auto 52501 0 0": mode, the network's number, the last choice's state and status
 *     sysctl kern.surface_cell_operator=52501          register with that network by hand; =auto lets the modem choose again
 *     sysctl kern.surface_cell_name             the name of the network it is registered with, as the modem gives it; empty: not known */
#include <sys/param.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/systm.h>

extern int surface_cellular_set(int what, int value);
extern uint64_t surface_cellular_get(int what);
extern int surface_cellular_scan(int start);
extern int surface_cellular_operators(char *out, int room);
extern int surface_cellular_operator_now(char *out, int room);
extern int surface_cellular_operator(const char *id);
extern int surface_cellular_name(char *out, int room);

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
	int value = (int)(surface_cellular_get(2) | surface_cellular_get(3) << 4 | (surface_cellular_get(4) & 0xff) << 8 | (surface_cellular_get(7) & 0xf) << 16);
	return sysctl_handle_int(oidp, &value, 0, req);
}

static int
surface_cell_bytes SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
	uint64_t value = surface_cellular_get(arg2);
	return sysctl_handle_quad(oidp, &value, 0, req);
}

static int
surface_cell_scan SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	int value = surface_cellular_scan(0);
	const int error = sysctl_handle_int(oidp, &value, 0, req);
	if (error || !req->newptr) {
		return error;
	}
	return surface_cellular_scan(1) < 0 ? ENXIO : 0;
}

static int
surface_cell_operators SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char text[1408];
	const int bytes = surface_cellular_operators(text, (int)sizeof(text));
	return SYSCTL_OUT(req, text, (size_t)bytes + 1);
}

static int
surface_cell_name SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
	char text[64];
	const int bytes = surface_cellular_name(text, (int)sizeof(text));
	return SYSCTL_OUT(req, text, (size_t)bytes + 1);
}

static int
surface_cell_operator SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
	char text[64];
	(void)surface_cellular_operator_now(text, (int)sizeof(text));
	const int error = sysctl_handle_string(oidp, text, (int)sizeof(text), req);
	if (error || !req->newptr) {
		return error;
	}
	return surface_cellular_operator(text) ? EINVAL : 0;
}

SYSCTL_PROC(_kern, OID_AUTO, surface_cell_scan, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, surface_cell_scan, "I", "5G: look for networks (1), and how that went");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_operators, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, surface_cell_operators, "A", "5G: the networks of the last look");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_operator, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, surface_cell_operator, "A", "5G: the network it is registered with; auto or a number to choose");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_name, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, surface_cell_name, "A", "5G: the name of the network it is registered with");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_data, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, surface_cell_switch, "I", "5G mobile data: 1 on, 0 off");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_roaming, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 1, surface_cell_switch, "I", "5G data when roaming: 1 yes, 0 no");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_state, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, surface_cell_state, "I", "5G: registered, connected, signal");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_rx_bytes, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 5, surface_cell_bytes, "Q", "5G bytes received since the start");
SYSCTL_PROC(_kern, OID_AUTO, surface_cell_tx_bytes, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 6, surface_cell_bytes, "Q", "5G bytes sent since the start");
