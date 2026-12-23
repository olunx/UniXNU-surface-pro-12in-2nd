// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
// The modem's Ethernet interface (en1), a second controller of YogaEthernet.cpp's class, which is the only place that knows the network stack's types.
extern "C" {
int surface_cellular_attach(uint8_t mac[6]);                        // once; 0: there, with its address
int surface_cellular_unit(void);                                    // the number in its name (1 for en1), -1 not named yet, -2 none
void surface_cellular_link(int up);
uint32_t surface_cellular_take(uint8_t *frame, uint32_t room);      // the next frame macOS wants sent; 0: none
void surface_cellular_sleep(uint32_t us);                           // until there is one, or so long
void surface_cellular_wake(void);                                   // ends such a wait now
void surface_cellular_give(const uint8_t header[14], const uint8_t *packet, uint32_t bytes);
void surface_cellular_flush(void);                                  // after some of these
int surface_cellular_set(int what, int value);                      // SurfaceModem.cpp: the owner's switches, see there
uint64_t surface_cellular_get(int what);
}
