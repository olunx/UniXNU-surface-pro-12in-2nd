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
// The same class as one of Apple's touchpads: the system's own driver takes it, with its gestures and its pane in System Settings.
struct hid_mt2;
void *surface_trackpad_publish(const struct hid_mt2 *geometry, uint32_t location);
// A touch screen that is part of the built-in display (surface_screen.h): waits up to `wait_ms` for the display's driver and its
// identifier, and publishes the device under it ("displayUUID"), built in and display integrated. Null without a display.
void *surface_screen_publish(const char *name, uint32_t vendor, uint32_t product, uint32_t location, const uint8_t *descriptor, uint32_t length,
                             uint32_t longest, uint32_t wait_ms);
// What macOS built on it: bit 0 an event driver came, bit 1 it says display integrated, bit 2 built in, bit 3 it takes finger collections,
// bit 4 it carries the display's identifier.
uint32_t surface_screen_state(void);
uint32_t surface_trackpad_stack(void *client);             // 1 interface, 2 Apple's driver, 4 another, 8 its device, 16 a reader of the touches

// The cover's touchpad (SurfaceTrackpad.cpp). All on the cover's thread. nullptr: not a touchpad this can use, show it as it is.
struct surface_trackpad_io {
    int (*get)(void *ctx, uint8_t id, uint8_t *bytes, uint32_t room, uint32_t *got);        // a feature report, 0: read
    int (*set)(void *ctx, const uint8_t *bytes, uint32_t length);
    void *ctx;
};
void *surface_trackpad_open(const struct surface_trackpad_io *io, const uint8_t *descriptor, uint32_t length);
bool surface_trackpad_is(const void *client);
void surface_trackpad_input(const uint8_t *report, uint32_t length, uint64_t now_us);
bool surface_trackpad_tick(uint64_t now_us);               // true: something is under way, come back soon
void surface_trackpad_key(uint64_t now_us);                // a key was pressed: no taps for a moment
void surface_trackpad_woke(void);                          // the system is back from sleep: set the pad up again (any thread)
void surface_trackpad_close(void);
void surface_trackpad_report(void);

// The battery for the menu bar and the power daemon (SurfaceBattery.cpp).
struct sam_battery;
void surface_battery_update(const struct sam_battery *b);

// The keyboard cover and the battery's state (surface-cover=0: without). The touchscreen (surface-touch=0: without); surface-touch-map turns it.
void surface_input_probe(void);
void surface_input_report(void);
#ifdef __cplusplus
}
#endif
