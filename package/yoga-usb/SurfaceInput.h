// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// One output report (a keyboard's LEDs) for the thread that owns the device. false: the last one is still waiting.
typedef bool (*surface_hid_output_t)(void *context, void *client, const uint8_t *bytes, uint32_t length);
// A HID device of the system's own HID family (SurfaceUsbInput.cpp has the class). nullptr: not published.
void *surface_hid_publish(const char *name, uint32_t vendor, uint32_t product, uint32_t location, const uint8_t *descriptor, uint32_t length,
                          uint32_t longest, surface_hid_output_t output, void *context);
bool surface_hid_report(void *client, const uint8_t *bytes, uint32_t length);
void surface_hid_withdraw(void *client);

// The battery for the menu bar and the power daemon (SurfaceBattery.cpp).
struct sam_battery;
void surface_battery_update(const struct sam_battery *b);

// surface-cover=1: the keyboard cover and the battery's state. surface-touch=1: the touchscreen; surface-touch-map turns it.
void surface_input_probe(void);
void surface_input_report(void);
#ifdef __cplusplus
}
#endif
