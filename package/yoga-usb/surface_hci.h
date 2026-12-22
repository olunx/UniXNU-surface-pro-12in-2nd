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

/* The address, first byte first as people write it; the chip answers with an event of its own. Then it is read back: 0 if it is that. */
int hci_address_set(struct hci *h, const uint8_t address[6]);

/* One direction of the serial line once macOS uses it: whole packets go through as they are, what lies between packets (the chip's sleep marks) is
 * taken out. Told about each packet by its beginning, at most 8 bytes from the type on: enough for a command's number and an answer's status. */
struct hci_stream {
    void *ctx;
    void (*packet)(void *ctx, const uint8_t *begin, uint32_t have, uint32_t length);
    uint32_t at, length, packets, dropped;
    uint8_t begin[8];
    /* Of the dropped bytes, the chip's sleep marks (Linux hci_qca.c: HCI_IBS_WAKE_IND 0xfd, HCI_IBS_SLEEP_IND 0xfe): the chip says its
     * sender sleeps, and before it sends again it asks to be heard, again and again, until the other side answers 0xfc. */
    uint32_t wake_asks, sleeps;
};
uint32_t hci_stream_pass(struct hci_stream *s, uint8_t *bytes, uint32_t length);    /* in place; what is left of it */

/* Which commands macOS sends and how the chip answers: numbers and results alone, nothing out of the packets' contents. */
struct hci_ledger { struct { uint16_t opcode; uint16_t sent, answered; uint8_t status, told; } entry[96]; uint32_t count, lost, last_sent; };
/* The entry a packet belongs to, or -1 (data, or an event that answers nothing). */
int hci_ledger_note(struct hci_ledger *l, const uint8_t *begin, uint32_t have);

#ifdef __cplusplus
}
#endif
