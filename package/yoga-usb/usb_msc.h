/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdint.h>
#include "xhci.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YOGA_USB_SECTOR_BYTES 512u
#define YOGA_USB_READ_BYTES   65536u
/* The longest READ(10) when its data goes to a place of the caller's (in, below): two TRBs. */
#define YOGA_USB_LONG_BYTES   131072u

struct yoga_usb_msc {
    struct xhci controller;
    struct xhci_device device;
    uint32_t in_endpoint, out_endpoint, tag, sectors, step;
    uint32_t burst[2];
    uint64_t read_commands, read_payload, read_status;
    uint8_t *command, *status, *buffer;
    /* Where a READ(10)'s data goes, and how much of it at most. yoga_usb_msc_start sets the buffer above and YOGA_USB_READ_BYTES. A caller
     * may name memory of its own instead, which the controller must have been told of (xhci's far), and a length up to YOGA_USB_LONG_BYTES;
     * `arrived` is then called after the data of each read came in, before anything looks at it: for memory the processor caches. All
     * three are to be set again after every start. Everything else, writes too, stays in `buffer`. */
    uint8_t *in;
    uint32_t in_bytes;
    void (*arrived)(const uint8_t *data, uint32_t bytes);
};

/* Milliseconds the next start waits for a SuperSpeed link before it takes the disk on USB 2. */
extern uint32_t yoga_usb_msc_fast_ms;
int yoga_usb_msc_start(struct yoga_usb_msc *msc, uintptr_t mmio, uint8_t *dma,
                       uint64_t dma_bus, uint64_t dma_size);
int yoga_usb_msc_read(struct yoga_usb_msc *msc, uint32_t lba, uint32_t sectors);
int yoga_usb_msc_write(struct yoga_usb_msc *msc, uint32_t lba, uint32_t sectors);
int yoga_usb_msc_sync(struct yoga_usb_msc *msc);
void yoga_usb_msc_clear(struct yoga_usb_msc *msc);
/* The disk's link to rest for a sleep of the system, after its cache is written out, and back. 0, or the step that failed. */
int yoga_usb_msc_rest(struct yoga_usb_msc *msc);
int yoga_usb_msc_wake(struct yoga_usb_msc *msc);

#ifdef __cplusplus
}
#endif
