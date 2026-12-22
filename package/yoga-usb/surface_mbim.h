/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The control protocol of USB and PCIe modems (USB-IF, Mobile Broadband Interface Model 1.0), as much of it as a data connection needs, and its packet
 * blocks. A state machine: mbim_tick decides what to ask next, mbim_message takes the answers. It never sends a PIN, never asks for device or
 * subscriber numbers, and nothing it says contains one, nor an address or a name. Hardware independent; tests/surface-mbim.c. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct mbim_addresses {
    uint8_t v4[4], v4_gateway[4], v4_dns[2][4], v6[16];
    uint32_t v4_prefix, v4_servers, v4_mtu, v6_mtu;
    uint8_t has_v4, has_v4_gateway, has_v6;
};
struct mbim_name { uint16_t bytes; uint8_t text[96]; };             /* an access point's name in UTF-16LE */

enum { MBIM_LOOK = 0, MBIM_CONNECT = 1, MBIM_ROAM = 2 };            /* ask only; connect at home; connect when roaming, too */

struct mbim {
    void *ctx;
    int (*send)(void *ctx, const uint8_t *message, uint32_t bytes);                         /* 0: taken */
    void (*say)(void *ctx, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
    void (*link)(void *ctx, const struct mbim_addresses *addresses);                        /* 0: no connection any more */
    unsigned mode;
    struct mbim_name wanted;                                        /* the owner's access point; empty: what the modem has stored, then none */
    /* status, as the protocol numbers it; ~0: not known */
    uint32_t radio_hardware, radio_software, ready, pin, pin_state, registered, classes, packet, signal, active, network_error;
    /* private */
    uint32_t transaction, waiting, waiting_since, asked, open, tries, attempt, not_before, polled, said[4], refused;
    uint8_t up, roaming_said, count, ours;
    struct mbim_name stored[3];
    uint32_t parts, part, filled;
    uint8_t whole[4096];
};

void mbim_begin(struct mbim *m);
void mbim_tick(struct mbim *m, uint32_t now_ms);
void mbim_message(struct mbim *m, const uint8_t *data, uint32_t bytes, uint32_t now_ms);
void mbim_name_from(struct mbim_name *name, const char *text);

enum { NTB_HEADER = 28 };
/* The 28 bytes before one packet in a block of its own. */
void ntb_header(uint8_t *out, uint32_t packet_bytes, uint16_t sequence);
/* Every packet of session 0 in a block. How many; -1: not a block. */
int ntb_packets(const uint8_t *block, uint32_t bytes, void (*packet)(void *ctx, const uint8_t *data, uint32_t bytes), void *ctx);

#ifdef __cplusplus
}
#endif
