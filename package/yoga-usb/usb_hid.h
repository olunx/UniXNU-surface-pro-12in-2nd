/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* USB 2 hubs, HID devices (mice, keyboards) and disks (usb_storage.h) on one polled xHCI controller. Surface Pro 12-inch 2nd Edition: the USB-C port
 * that does not carry the system disk. Everything runs on the caller's thread; nothing here waits for an interrupt. */
#pragma once
#include "xhci.h"
#include "usb_storage.h"

#ifdef __cplusplus
extern "C" {
#endif

#define USB_HID_NODES 16           /* hubs and devices together */
#define USB_HID_INTERFACES 4       /* HID interfaces of one device */
#define USB_HID_REPORT 1024        /* longest input report and control buffer unit */
#define USB_HID_DESCRIPTOR 4096    /* longest configuration or report descriptor */

struct usb_hid_interface {
    uint32_t number, dci, packet, length;   /* interface number, endpoint, its packet size, longest input report */
    uint32_t subclass, protocol;            /* 1/1 boot keyboard, 1/2 boot mouse */
    uint8_t *buffer;
    void *client;                           /* the platform's object, NULL when it took none */
};

struct usb_hid_node {
    struct xhci_device device;
    uint32_t used, hub, ports, depth, parent, parent_port, failed;
    uint32_t vendor, product, interfaces;
    uint8_t connected[16];                  /* hub: 1 a node was made for the port, 2 tried and given up until it is unplugged */
    struct usb_hid_interface interface[USB_HID_INTERFACES];
    char name[48];
    struct usb_storage storage;             /* its client is set while the node is a disk */
};

struct usb_hid {
    struct xhci controller;
    struct usb_hid_node node[USB_HID_NODES];
    uintptr_t base;
    uint8_t *dma, *scratch, *bulk;          /* bulk: the disks' buffer, with their command and status behind it */
    uint64_t bus, bytes, scanned;
    uint32_t running, root_port, step, starts;
    uint32_t rejected_port;                 /* root port whose device was given up, until it is unplugged */
    uint32_t root_tries;                    /* how often the device there now was started; a stick just plugged in may fail at first */
    uint64_t root_again;
    uint32_t broken;                        /* disks that stopped answering since something was last plugged in */
    uint64_t reports, errors;
    /* The fast lanes (2026-12-28): a SuperSpeed device plugged in while running comes up on the USB 2 pins, because nothing has set
     * the port's lanes up; it is then given them (usb_hid_lanes) and found again on the SuperSpeed root port. */
    uint32_t fast_wanted;                   /* set by the platform after usb_hid_prepare */
    uint32_t fast_step;                     /* 1, 2: the lanes are tried with the next start, the way round found and then the other; 3: taken down */
    uint32_t lanes;                         /* up, started here */
    uint32_t fast_tried;                    /* for what is plugged in now: not asked a second time */
    uint32_t fast_links, fast_misses, fast_lost;
    uint64_t fast_since, empty_since;
    uint8_t report[USB_HID_REPORT];
};

void usb_hid_prepare(struct usb_hid *h, uintptr_t base, uint8_t *dma, uint64_t bus, uint64_t bytes);
/* One pass: starts the controller when it is down, looks at ports now and then, hands finished input reports over.
 * Returns the time in microseconds the caller may sleep, or 0 when starting the controller failed (see step). */
uint32_t usb_hid_service(struct usb_hid *h);
/* Everything plugged in given up and the controller halted, for another driver to take the port; usb_hid_service starts it anew. */
void usb_hid_release(struct usb_hid *h);
/* An output or feature report, on the servicing thread only. 0 = done. */
int usb_hid_set_report(struct usb_hid *h, void *client, uint32_t type, uint32_t id, const uint8_t *bytes, uint32_t length);

/* The longest input report a HID report descriptor describes, in bytes, its identifier included. 0 = none. */
uint32_t usb_hid_input_length(const uint8_t *descriptor, uint32_t length);
/* Whether a HID report descriptor has a collection of its own that a person gives input with (pointer, keys, buttons, touch, a
 * security key), and the first usage it names for one, as page << 16 | usage. A display's controls and sensors are neither. */
int usb_hid_for_input(const uint8_t *descriptor, uint32_t length);
uint32_t usb_hid_top_usage(const uint8_t *descriptor, uint32_t length);

/* Platform hooks. */
void *usb_hid_attach(const struct usb_hid_node *node, const struct usb_hid_interface *interface,
                     const uint8_t *descriptor, uint32_t length);
void usb_hid_input(void *client, const uint8_t *bytes, uint32_t length);
void usb_hid_detach(void *client);
void usb_hid_log(const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
/* The port's fast lanes on (`other_way`: 0 the way round found, 1 the other) or off, with the controller halted. 0 = done. */
int usb_hid_lanes(int on, uint32_t other_way);

#ifdef __cplusplus
}
#endif
