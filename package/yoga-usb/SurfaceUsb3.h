// SPDX-License-Identifier: MIT
#pragma once
// The SuperSpeed lanes of the two USB-C ports (SurfaceUsb3.cpp). index: 0 the controller at 0x0a600000, 1 the one at 0x0a800000.
#ifdef __cplusplus
extern "C" {
#endif
// Boot argument surface-usb3: bit 0 for the system disk's port, bit 1 for the other one.
unsigned surface_usb3_wanted(void);
// Boot argument surface-usb3plug=N: with bit 0, wait up to N seconds (at most 120) for the system disk's cable to be taken out and put
// back, half of them with the lanes set one way round and half the other; 0 without it. Every trial before round 64 had a disk that was there before the lanes
// were, and such a disk may have given up on SuperSpeed until it loses power.
unsigned surface_usb3_plug_seconds(void);
// Log what the clocks, the lane PHY and the controller are set to. Reads only, and only what is powered and clocked.
void surface_usb3_describe(unsigned index, const char *when);
// Set the lane PHY up as Linux does, for the cable one way round or the other. The controller must be stopped, and must be reset (HCRST)
// by the caller afterwards. 0 when the PHY reports ready; otherwise the step that failed, and the controller is left to run without it.
int surface_usb3_start(unsigned index, unsigned reversed);
// Let the controller run on its USB 2 clock again, with the lanes off.
void surface_usb3_stop(unsigned index);
// Which way round the firmware had set the port, 0 or 1: the order in which to try.
unsigned surface_usb3_orientation(unsigned index);

// ---- The DisplayPort side of the same PHY (branch optim; SurfaceDp.cpp) ----
// Enough of it for DisplayPort's side channel: the PHY's DisplayPort part out of reset and its side-channel circuit set up, as Linux's
// qmp_combo_com_init and qmp_v8_dp_aux_init do (values: SurfaceDpTables.h). The lanes are not touched.
// A PHY that is powered and clocked is not reset: DisplayPort is added beside whatever it does (*cold = 0). One that is off is brought
// up from reset for DisplayPort alone, or with lanes == 2 for USB 3 and DisplayPort side by side with USB 3 left in reset (*cold = 1);
// the controller of the port is not touched either way. 0, or the step that failed.
int surface_usb3_dp_aux(unsigned index, unsigned reversed, unsigned lanes, unsigned *cold);
// The side-channel circuit off again. The mode the PHY was put in stays.
void surface_usb3_dp_off(unsigned index);
// Log the DisplayPort side's registers. Reads only, and only when the PHY is powered and clocked.
void surface_usb3_dp_describe(unsigned index, const char *when);
#ifdef __cplusplus
}
#endif
