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
#ifdef __cplusplus
}
#endif
