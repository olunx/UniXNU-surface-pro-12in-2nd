/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Between an Ethernet interface, which macOS knows how to configure by itself, and a modem that takes and gives bare IP packets: answers ARP and IPv6
 * neighbour questions for a router that does not exist, hands the network's address out by DHCP, and lets nothing else that is meant for a local network
 * out to the operator. Hardware independent; tests/surface-lan.c. */
#pragma once
#include "surface_mbim.h"
#ifdef __cplusplus
extern "C" {
#endif

struct lan {
    void *ctx;
    void (*to_host)(void *ctx, const uint8_t header[14], const uint8_t *packet, uint32_t bytes);
    void (*to_modem)(void *ctx, const uint8_t *packet, uint32_t bytes);
    uint8_t host[6], router[6];                                     /* the interface's address, the made-up router's */
    /* private */
    uint8_t up, has4, has6, address[4], gateway[4], mask[4], dns[2][4];
    uint32_t servers, mtu4, mtu6;
    uint32_t arp, dhcp, neighbours, too_big, kept, odd;             /* counters */
    uint16_t id;
    uint8_t out[640];
};

void lan_link(struct lan *l, const struct mbim_addresses *a);       /* 0: down */
void lan_from_host(struct lan *l, const uint8_t *frame, uint32_t bytes);
void lan_from_modem(struct lan *l, const uint8_t *packet, uint32_t bytes);

#ifdef __cplusplus
}
#endif
