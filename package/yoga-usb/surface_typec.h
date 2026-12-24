/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What the USB-C ports' controller tells about a plug: which way round it is, and whether the lanes carry USB 3, DisplayPort or both.
 *
 * On this SoC the ports are run by the power firmware on the SoC's control processor ("SoCCP"), not by the kernel. It speaks over a
 * message channel named PMIC_RTR_SOCCP_APPS (Linux glymur.dtsi and pmic_glink.c name it). Every message begins with three words:
 * owner, kind, code. The owner 32780 is the part that reports alternate modes. We send one request that switches its reports on, and
 * it then sends a report at every change, each of which has to be acknowledged with the port's number. The layout of the messages is
 * that of Linux's pmic_glink_altmode.c (usbc_write_req, usbc_notify); the same reports are read in the OPPO Pad Mini port
 * (Opd2515Dp.cpp, BSD-2-Clause-Patent).
 *
 * This file only builds and reads the messages. SurfaceDp.cpp owns the channel. tests/surface-typec.c */
#ifndef SURFACE_TYPEC_H
#define SURFACE_TYPEC_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SURFACE_TYPEC_CHANNEL "PMIC_RTR_SOCCP_APPS"
#define SURFACE_TYPEC_REQUEST_BYTES 24u
#define SURFACE_TYPEC_PORTS 2u

enum { SURFACE_TYPEC_NORMAL = 0, SURFACE_TYPEC_REVERSED = 1, SURFACE_TYPEC_NO_PLUG = 2 };
enum { SURFACE_TYPEC_NOTHING = 0, SURFACE_TYPEC_USB3 = 1, SURFACE_TYPEC_DP4 = 2, SURFACE_TYPEC_USB3_DP2 = 3, SURFACE_TYPEC_TUNNEL = 4 };

struct surface_typec_report {
    uint8_t port, orientation, lanes_use;   /* the enums above; an orientation above 2 is given as 2 */
    uint8_t display;                        /* 1: the report is about DisplayPort (the standard's number 0xff01) */
    uint8_t pin;                            /* DisplayPort pin assignment as a letter, 'C'..'F', or 0 */
    uint8_t sink, attention;                /* DisplayPort: a display is there (hot plug high); it asks to be looked at (hot plug pulse) */
    uint16_t mode;                          /* the alternate mode's number as sent */
};

/* The request that switches the reports on. Returns its length (SURFACE_TYPEC_REQUEST_BYTES). */
uint32_t surface_typec_enable(uint8_t out[SURFACE_TYPEC_REQUEST_BYTES]);
/* The acknowledgement of a report about this port. */
uint32_t surface_typec_acknowledge(uint8_t out[SURFACE_TYPEC_REQUEST_BYTES], uint8_t port);
/* 1: a report, in *out. 0: another message of this channel (the answer to a request, or another owner's): nothing to do.
 * -1: a report that is too short or names a port this machine does not have. */
int surface_typec_read(const uint8_t *bytes, uint32_t length, struct surface_typec_report *out);

/* What the DisplayPort side is to do after a report: lanes 0 (nothing: no display, or not DisplayPort), 2 or 4. */
struct surface_typec_plan { uint8_t lanes, reversed; };
struct surface_typec_plan surface_typec_plan(const struct surface_typec_report *report);

#ifdef __cplusplus
}
#endif
#endif
