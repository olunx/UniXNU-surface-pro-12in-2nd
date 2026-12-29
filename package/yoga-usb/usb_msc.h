/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdint.h>
#include "xhci.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YOGA_USB_SECTOR_BYTES 512u
#define YOGA_USB_READ_BYTES   65536u

struct yoga_usb_msc {
    struct xhci controller;
    struct xhci_device device;
    uint32_t in_endpoint, out_endpoint, tag, sectors, step;
    uint32_t burst[2];
    uint64_t read_commands, read_payload, read_status;
    uint8_t *command, *status, *buffer;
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
