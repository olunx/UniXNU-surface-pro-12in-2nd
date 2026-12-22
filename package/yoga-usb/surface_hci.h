/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Bluetooth half of the WCN7850 over its serial line: version, the patch and settings its ROM waits for, reset, and a short count of what advertises
 * nearby. The commands are Qualcomm's (values as in Linux btqca.h) and the Bluetooth specification's. Hardware independent; SurfaceInput.cpp has the line,
 * tests/surface-hci.c a simulated chip. Nothing of what other devices send is kept or logged, only how many reports came. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct hci {
    void *ctx;
    int (*send)(void *ctx, const uint8_t *bytes, uint32_t length);                  /* 0: sent */
    uint32_t (*receive)(void *ctx, uint8_t *bytes, uint32_t room);                  /* what is there; room is at least 64 */
    void (*wait_ms)(void *ctx, uint32_t ms);
    uint32_t have, commands, events, reports, skipped;
    uint8_t buffer[600];
};
struct hci_version { uint32_t product, soc; uint16_t patch, rom, board; };

enum { HCI_OK = 0, HCI_LINE = -1, HCI_SILENT = -2, HCI_REFUSED = -3, HCI_FILE = -4 };
/* A command and its completion event; the answer without the event's own header, at most `room` bytes, *got of them. */
int hci_command(struct hci *h, uint16_t opcode, const uint8_t *bytes, uint8_t length, uint32_t ms, uint8_t *answer, uint32_t room, uint32_t *got);
int hci_version_get(struct hci *h, struct hci_version *v);
int hci_board_get(struct hci *h, struct hci_version *v);
/* file: a patch (first byte 1) or settings (2, or 4 around them). Settings are changed in place: 115200 baud kept, no sleeping, as nothing here wakes it. */
int hci_load(struct hci *h, uint8_t *file, uint32_t size);
int hci_ready(struct hci *h, uint8_t version[8]);                                   /* the chip's log off, reset, version of the running firmware */
int hci_listen(struct hci *h, uint32_t ms);                                         /* counts advertising reports in h->reports */

#ifdef __cplusplus
}
#endif
