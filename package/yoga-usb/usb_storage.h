/* SPDX-License-Identifier: MIT */
/* USB sticks and disks ("bulk only": class 8, SCSI commands, protocol 0x50) on the polled controller of the USB-C port that does not
 * carry the system disk. usb_hid.c finds the device and owns the controller; everything here runs on its thread and waits by polling.
 * The transport is usb_msc.c's (the system disk's driver, after Snapintosh-X1E a33e9de7, q1n1/platform/uefi/usb-msc-log.c), for a
 * device of any size and for a controller that others use as well. tests/usb-hid.c */
#pragma once
#include "xhci.h"
#ifdef __cplusplus
extern "C" {
#endif

#define USB_STORAGE_BYTES 65536u        /* the buffer, and the longest transfer */

struct usb_storage {
    struct xhci *x;
    struct xhci_device *device;
    uint8_t *command, *status, *buffer; /* in the controller's memory; shared by all sticks, which take turns */
    uint32_t in, out, tag, block, step;
    uint64_t blocks;
    uint8_t protected_, removable;
    char vendor[9], product[17], revision[5];
    uint64_t moved[2];                  /* bytes read, written */
    uint32_t refused, broken;           /* broken: set by the platform after a -1, the device is started anew */
    void *client;                       /* the platform's disk, NULL: not a stick */
};

struct usb_storage_endpoints { uint32_t configuration, dci[2], packet[2], burst[2]; };   /* 0: out, 1: in */
/* The first interface of a configuration that is such a disk. 1: found. */
int usb_storage_find(const uint8_t *config, uint32_t bytes, uint32_t speed, struct usb_storage_endpoints *out);
/* The configured device: its names and its size. 0, or a negative step; the device may take seconds to get ready. */
int usb_storage_open(struct usb_storage *s);
/* `count` blocks from or to s->buffer. 0: done. 1: the device refused (its reason was asked for, which clears it). -1: the transport is
 * broken; the device has to be started anew. */
int usb_storage_move(struct usb_storage *s, uint64_t block, uint32_t count, int reading);
int usb_storage_sync(struct usb_storage *s);

/* Platform hooks: the disk is there, and is gone (its transfers end with an error). */
void *usb_storage_attach(struct usb_storage *s, uint32_t vendor, uint32_t product);
void usb_storage_detach(void *client);
#ifdef __cplusplus
}
#endif
