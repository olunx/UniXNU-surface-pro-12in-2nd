/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Surface controller (SAM) and what hangs on it: the keyboard cover's keyboard and touchpad, and the battery's state. The wire
 * format and the command numbers are those documented by Linux (Documentation/driver-api/surface_aggregator, serial_hub.h,
 * surface_hid.c, surface_aggregator_hub.c, surface_battery.c); no code copied. Everything runs on one thread, polled. Hardware
 * independent: tests/surface-sam.c runs it against a model of the controller. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define SAM_PAYLOAD 256u            /* longest command payload taken; a HID descriptor slice has 128 bytes */
#define SAM_DEVICES 4u
#define SAM_DESCRIPTOR 2048u

enum { SAM_OK = 0, SAM_NO_ACK = -1, SAM_NO_ANSWER = -2, SAM_LINK = -3, SAM_TOO_LONG = -4, SAM_REFUSED = -5 };

struct sam_io {
    void *ctx;
    int (*send)(void *ctx, const uint8_t *bytes, uint32_t length);          /* 0 = sent */
    uint32_t (*receive)(void *ctx, uint8_t *bytes, uint32_t room);
    uint64_t (*now_us)(void *ctx);
    void (*sleep_us)(void *ctx, uint32_t us);
    /* The platform's HID devices. attach returns NULL when it takes none. */
    void *(*attach)(void *ctx, uint32_t instance, uint32_t vendor, uint32_t product, const uint8_t *descriptor, uint32_t length);
    void (*input)(void *ctx, void *client, const uint8_t *bytes, uint32_t length);
    void (*detach)(void *ctx, void *client);
    void (*log)(void *ctx, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
};

struct sam_device { uint8_t target, instance; uint16_t vendor, product; void *client; uint64_t reports; };

/* As ACPI _STA, _BIX, _BST and _PSR give them. unit: 0 the capacities are mWh and the rate mW, 1 mAh and mA. */
struct sam_battery { uint32_t present, state, rate, remaining, voltage, design, full, cycles, unit, external, fresh; };

struct sam {
    struct sam_io io;
    uint8_t in[1024];
    uint32_t have;
    uint8_t seq, seen[8], seen_at, seen_count;
    uint16_t request;
    struct { uint8_t waiting_ack, acked, refused, seq, waiting_answer, answered; uint16_t request; uint32_t length; uint8_t bytes[SAM_PAYLOAD]; } pending;
    struct { uint64_t frames, bad, repeated, events, unknown, resent; } count;
    struct sam_device device[SAM_DEVICES];
    uint32_t version, cover, scan;              /* cover: 0 unknown, 1 off, 2 on; scan: look at the cover's devices again */
    uint64_t scan_at, battery_at, asked_at;
    uint32_t tries, down;
    struct sam_battery battery;
    uint8_t descriptor[SAM_DESCRIPTOR];
};

uint16_t sam_crc(const uint8_t *bytes, uint32_t length);
void sam_init(struct sam *s, const struct sam_io *io);
/* Everything that has arrived: frames are checked and acknowledged, input reports handed over. Returns the frames taken. */
uint32_t sam_service(struct sam *s);
/* One command. answer may be NULL when the controller sends none. Returns the answer's length or a SAM_ error. */
int sam_command(struct sam *s, uint8_t category, uint8_t target, uint8_t instance, uint8_t command, const uint8_t *payload, uint32_t length,
                uint8_t *answer, uint32_t room);
/* First words with the controller: its version, that the system is awake, and that it should say when the cover comes and goes. */
int sam_open(struct sam *s);
/* Hearing only, for the wait of a sleep, when nothing answers: the start of every message, and whose it is. `keys` counts the reports of the cover's
 * keys and pad, `others` every other message, `last` the category of the last of those. Returns `keys`. */
struct sam_listen { uint8_t head[16]; uint32_t have, bytes, keys, others, last; };
uint32_t sam_listen(struct sam_listen *l, const uint8_t *bytes, uint32_t length);

/* Tells the controller that the display is off (0) or on again (1). 0: told and taken; below: sam_command's error; above: its refusal. */
int sam_display(struct sam *s, int on);
/* One pass of everything. Returns the microseconds the caller may sleep. */
uint32_t sam_run(struct sam *s);
/* An output (type 2) or feature (type 3) report of one device, its identifier first. On the servicing thread only. */
int sam_set_report(struct sam *s, void *client, uint32_t type, const uint8_t *bytes, uint32_t length);
/* The same for a device of the cover by its instance, which `attach` may already use: a feature report read (its length, or an error) and written. */
int sam_get_feature(struct sam *s, uint32_t instance, uint8_t id, uint8_t *bytes, uint32_t room);
int sam_set_feature(struct sam *s, uint32_t instance, const uint8_t *bytes, uint32_t length);

#ifdef __cplusplus
}
#endif
