/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The control protocol of USB and PCIe modems (USB-IF, Mobile Broadband Interface Model 1.0), as much of it as a data connection needs, and its packet
 * blocks. A state machine: mbim_tick decides what to ask next, mbim_message takes the answers. It never sends a PIN, never asks for device or
 * subscriber numbers, and nothing it says contains one, nor an address or a name. Hardware independent; tests/surface-mbim.c.
 *
 * Operators (round 80, the owner's wish: choosing the network by hand when the automatic choice does not connect). Only when asked:
 * mbim_scan has the modem look for the networks it can see (MBIM_CID_VISIBLE_PROVIDERS, a full scan; minutes, and the modem may drop its
 * connection meanwhile), mbim_choose registers with one of them by its number, or automatically again (MBIM_CID_REGISTER_STATE set).
 * What is found is kept in this structure for the owner's menu: each network's number, name, state and signal. None of that is ever
 * given to `say`: the log gets counts and status numbers only. */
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
enum { MBIM_OPERATORS = 16 };
/* A network the modem sees. id: its number, 5 or 6 digits. state: 1 home, 2 forbidden, 4 preferred, 8 visible, 16 registered here.
 * signal: 0 to 31, 99 unknown. name: UTF-8, no control characters. */
struct mbim_operator { char id[8]; uint32_t state, signal; char name[48]; };
enum { MBIM_SCAN_NONE = 0, MBIM_SCAN_ASKED = 1, MBIM_SCAN_RUNS = 2, MBIM_SCAN_DONE = 3, MBIM_SCAN_FAILED = 4 };
enum { MBIM_CHOICE_NONE = 0, MBIM_CHOICE_ASKED = 1, MBIM_CHOICE_SENT = 2, MBIM_CHOICE_TAKEN = 3, MBIM_CHOICE_REFUSED = 4 };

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
    uint32_t register_mode;                                         /* 1 the modem chooses the network, 2 chosen by hand, 0 not known */
    char operator_now[8];                                           /* the number of the network it is registered with; empty: not known */
    char provider_now[48];                                          /* that network's name as the modem gives it, UTF-8; empty: not known. For the
                                                                     * owner's menu only: never said */
    uint32_t data_class;                                            /* the data class in use (packet service); 0: not known */
    /* The 5G extension (MBIMEx 2.0), only where `extension_wanted` is set before mbim_begin: without it the modem takes this host
     * for one that knows no 5G and calls a 5G connection LTE. extension: what the modem took, 0x0200 for 2.0; 0: none. */
    uint32_t extension_wanted, extension;
    /* operators: written by the modem's thread; `scan` and `choice` say when the rest may be read */
    volatile uint32_t scan, choice;                                 /* MBIM_SCAN_*, MBIM_CHOICE_* */
    uint32_t scan_status, choice_status, found;
    struct mbim_operator operators[MBIM_OPERATORS];
    char chosen[8];                                                 /* the number to register with; empty: automatic */
    /* private */
    uint32_t transaction, waiting, waiting_since, asked, open, tries, attempt, not_before, polled, said[4], refused;
    uint32_t patience, waiting_for;                                 /* ms this answer may take (0: the usual minute); 1 the scan, 2 the choice */
    uint8_t up, roaming_said, count, ours, version_step, version_tries, over;
    struct mbim_name stored[3];
    uint32_t parts, part, filled;
    uint8_t whole[4096];
};

void mbim_begin(struct mbim *m);
/* 0 not known, 2, 3, 4 (LTE) or 5 (5G, with or without an LTE anchor): the generation of the data class in use, or, before the
 * packet service is attached, of the best the network here offers. */
unsigned mbim_generation(const struct mbim *m);
void mbim_tick(struct mbim *m, uint32_t now_ms);
void mbim_message(struct mbim *m, const uint8_t *data, uint32_t bytes, uint32_t now_ms);
void mbim_name_from(struct mbim_name *name, const char *text);
/* From another thread than the modem's: only a word is set, the modem's thread does the rest at its next tick. */
void mbim_scan(struct mbim *m);                                     /* look for networks; nothing while a scan is under way */
int mbim_choose(struct mbim *m, const char *id);                    /* "" automatic, 5 or 6 digits by hand; -1: neither, or a choice is under way */

enum { NTB_HEADER = 28 };
/* The 28 bytes before one packet in a block of its own. */
void ntb_header(uint8_t *out, uint32_t packet_bytes, uint16_t sequence);
/* Every packet of session 0 in a block. How many; -1: not a block. */
int ntb_packets(const uint8_t *block, uint32_t bytes, void (*packet)(void *ctx, const uint8_t *data, uint32_t bytes), void *ctx);

#ifdef __cplusplus
}
#endif
