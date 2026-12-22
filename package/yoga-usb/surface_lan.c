/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_lan.h"

static void copy(uint8_t *to, const uint8_t *from, uint32_t n) { for (uint32_t i = 0; i < n; ++i) to[i] = from[i]; }
static void zero(uint8_t *to, uint32_t n) { for (uint32_t i = 0; i < n; ++i) ((volatile uint8_t *)to)[i] = 0; }
static int same(const uint8_t *a, const uint8_t *b, uint32_t n) { for (uint32_t i = 0; i < n; ++i) if (a[i] != b[i]) return 0; return 1; }
static int none(const uint8_t *a, uint32_t n) { for (uint32_t i = 0; i < n; ++i) if (a[i]) return 0; return 1; }
static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }
static uint32_t add(uint32_t sum, const uint8_t *p, uint32_t n) { for (uint32_t i = 0; i < n; ++i) sum += i & 1u ? p[i] : (uint32_t)p[i] << 8; return sum; }
static uint32_t fold(uint32_t sum) { while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16); return ~sum & 0xffff; }

static void give(struct lan *l, uint32_t type, const uint8_t *packet, uint32_t bytes)
{
    uint8_t h[14];
    copy(h, l->host, 6);
    copy(h + 6, l->router, 6);
    put16(h + 12, type);
    l->to_host(l->ctx, h, packet, bytes);
}

void lan_link(struct lan *l, const struct mbim_addresses *a)
{
    l->up = l->has4 = l->has6 = 0;
    if (!a) return;
    l->servers = a->v4_servers;
    copy(l->dns[0], a->v4_dns[0], 8);
    l->mtu4 = a->v4_mtu >= 576 && a->v4_mtu < 1500 ? a->v4_mtu : 1500;
    l->mtu6 = a->v6_mtu >= 1280 && a->v6_mtu < 1500 ? a->v6_mtu : 1500;
    if (a->has_v4) {
        /* The network may name no router, or one outside the address's range; macOS wants one inside. Everything goes to the modem whatever it is
         * called, so the smallest range is taken in which the address and its neighbour are both ordinary. */
        const uint32_t own = be32(a->v4);
        uint32_t bits = 30, router = own ^ 1u;
        for (;; --bits) {
            const uint32_t low = ~0u >> bits;
            if ((own & low) && (own & low) != low && (router & low) && (router & low) != low) break;
            if (bits == 9) break;
        }
        const uint32_t low = ~0u >> bits;
        if (a->has_v4_gateway && !((be32(a->v4_gateway) ^ own) & ~low) && be32(a->v4_gateway) != own && be32(a->v4_gateway) & low && (be32(a->v4_gateway) & low) != low)
            router = be32(a->v4_gateway);
        copy(l->address, a->v4, 4);
        put32(l->gateway, router);
        put32(l->mask, ~low);
        l->has4 = 1;
    }
    l->has6 = a->has_v6;
    l->up = 1;
}

static void arp(struct lan *l, const uint8_t *p, uint32_t n)
{
    if (n < 28 || be32(p) != 0x00010800 || be16(p + 4) != 0x0604 || be16(p + 6) != 1) return;
    /* Not for the address itself, nor for a host that only looks whether an address is free. */
    if (none(p + 14, 4) || same(p + 24, l->address, 4) || same(p + 14, p + 24, 4)) return;
    uint8_t r[28];
    copy(r, p, 6);
    put16(r + 6, 2);
    copy(r + 8, l->router, 6);
    copy(r + 14, p + 24, 4);
    copy(r + 18, p + 8, 10);
    ++l->arp;
    give(l, 0x0806, r, 28);
}

static void header4(struct lan *l, uint8_t *b, uint32_t bytes, uint8_t protocol, const uint8_t *from, const uint8_t *to)
{
    zero(b, 20);
    b[0] = 0x45;
    put16(b + 2, bytes);
    put16(b + 4, ++l->id);
    b[8] = 64;
    b[9] = protocol;
    copy(b + 12, from, 4);
    copy(b + 16, to, 4);
    put16(b + 10, fold(add(0, b, 20)));
}

static uint8_t *option(uint8_t *o, uint8_t code, const uint8_t *data, uint8_t n) { *o++ = code; *o++ = n; copy(o, data, n); return o + n; }

static void dhcp(struct lan *l, const uint8_t *d, uint32_t n)
{
    if (n < 240 || d[0] != 1 || d[1] != 1 || d[2] != 6 || be32(d + 236) != 0x63825363) return;
    uint8_t kind = 0, wanted[4];
    const uint8_t *server = 0;
    copy(wanted, d + 12, 4);
    for (uint32_t at = 240; at < n && d[at] != 255;) {
        if (!d[at]) { ++at; continue; }
        if (at + 2 > n || at + 2 + d[at + 1] > n) return;
        if (d[at] == 53 && d[at + 1] == 1) kind = d[at + 2];
        if (d[at] == 50 && d[at + 1] == 4) copy(wanted, d + at + 2, 4);
        if (d[at] == 54 && d[at + 1] == 4) server = d + at + 2;
        at += 2u + d[at + 1];
    }
    if ((kind != 1 && kind != 3 && kind != 8) || (kind == 3 && server && !same(server, l->gateway, 4))) return;
    const uint8_t type = kind == 1 ? 2 : kind == 3 && !same(wanted, l->address, 4) ? 6 : 5;
    uint8_t *b = l->out, *r = b + 28, *o = r + 240, number[4];
    zero(b, sizeof(l->out));
    r[0] = 2;
    r[1] = 1;
    r[2] = 6;
    copy(r + 4, d + 4, 4);
    copy(r + 10, d + 10, 2);
    if (type != 6) {
        if (kind != 1) copy(r + 12, d + 12, 4);
        if (kind != 8) copy(r + 16, l->address, 4);
    }
    copy(r + 28, d + 28, 16);
    put32(r + 236, 0x63825363);
    o = option(o, 53, &type, 1);
    o = option(o, 54, l->gateway, 4);
    if (type != 6) {
        put32(number, 3600);
        if (kind != 8) o = option(o, 51, number, 4);
        o = option(o, 1, l->mask, 4);
        o = option(o, 3, l->gateway, 4);
        if (l->servers) o = option(o, 6, l->dns[0], (uint8_t)(4 * (l->servers > 2 ? 2 : l->servers)));
        put16(number, l->mtu4);
        o = option(o, 26, number, 2);
    }
    *o++ = 255;
    uint32_t bytes = (uint32_t)(o - b);
    if (bytes < 328) bytes = 328;                                   /* BOOTP's smallest message */
    static const uint8_t all[4] = {255, 255, 255, 255};
    header4(l, b, bytes, 17, l->gateway, all);
    put16(b + 20, 67);
    put16(b + 22, 68);
    put16(b + 24, bytes - 20);
    put16(b + 26, fold(add(17 + bytes - 20, b + 12, bytes - 12)));
    ++l->dhcp;
    give(l, 0x0800, b, bytes);
}

static void ipv4(struct lan *l, const uint8_t *p, uint32_t n)
{
    if (n < 20 || p[0] >> 4 != 4) return;
    const uint32_t head = (p[0] & 15u) * 4, bytes = be16(p + 2);
    if (head < 20 || bytes < head || bytes > n) { ++l->odd; return; }
    if (p[9] == 17 && bytes >= head + 8 && be16(p + head) == 68 && be16(p + head + 2) == 67) { if (l->has4) dhcp(l, p + head + 8, bytes - head - 8); return; }
    const uint32_t to = be32(p + 16), low = ~be32(l->mask);
    if (!l->has4 || !same(p + 12, l->address, 4) || p[16] >= 224 || p[16] == 127 || !p[16] || (p[16] == 169 && p[17] == 254) ||
        (!((to ^ be32(l->address)) & ~low) && ((to & low) == low || !(to & low)))) { ++l->kept; return; }
    if (bytes > l->mtu4) {                                          /* fragmentation needed: says so, as a router would */
        ++l->too_big;
        if (p[9] == 1 && bytes > head && p[head] != 8) return;
        uint8_t *b = l->out;
        const uint32_t part = head + 8;
        zero(b, 28);
        b[20] = 3;
        b[21] = 4;
        put16(b + 26, l->mtu4);
        copy(b + 28, p, part);
        put16(b + 22, fold(add(0, b + 20, 8 + part)));
        header4(l, b, 28 + part, 1, l->gateway, l->address);
        give(l, 0x0800, b, 28 + part);
        return;
    }
    l->to_modem(l->ctx, p, bytes);
}

static void icmp6(struct lan *l, const uint8_t *from, const uint8_t *to, uint32_t n)
{
    uint8_t *b = l->out;
    zero(b, 40);
    b[0] = 0x60;
    put16(b + 4, n);
    b[6] = 58;
    b[7] = 255;
    copy(b + 8, from, 16);
    copy(b + 24, to, 16);
    b[42] = b[43] = 0;
    put16(b + 42, fold(add(add(58 + n, b + 8, 32), b + 40, n)));
    give(l, 0x86dd, b, 40 + n);
}

static void ipv6(struct lan *l, const uint8_t *p, uint32_t n)
{
    if (n < 40 || p[0] >> 4 != 6) return;
    const uint32_t bytes = 40 + be16(p + 4);
    if (bytes > n) { ++l->odd; return; }
    const uint8_t *to = p + 24, *i = p + 40;
    if (!l->has6) { ++l->kept; return; }
    if (p[6] == 58 && bytes >= 48 && i[0] == 135) {                 /* who has this address? The router, unless it is a check whether it is free. */
        if (bytes < 64 || none(p + 8, 16) || same(i + 8, p + 8, 16)) return;
        uint8_t target[16], *b = l->out;
        copy(target, i + 8, 16);
        b[40] = 136;
        b[41] = 0;
        put32(b + 44, 0xe0000000);
        copy(b + 48, target, 16);
        b[64] = 2;
        b[65] = 1;
        copy(b + 66, l->router, 6);
        ++l->neighbours;
        icmp6(l, target, p + 8, 32);
        return;
    }
    const int asks = p[6] == 58 && bytes >= 48 && i[0] == 133;      /* the question for the network's prefix does go out */
    if (!asks && (to[0] == 0xff || (to[0] == 0xfe && (to[1] & 0xc0) == 0x80) || (p[8] == 0xfe && (p[9] & 0xc0) == 0x80) || none(to, 15) || (to[0] & 0xfe) == 0xfc)) {
        ++l->kept;
        return;
    }
    if (bytes > l->mtu6) {
        ++l->too_big;
        if (p[6] == 58 && i[0] < 128) return;
        uint8_t from[16], *b = l->out;
        copy(from, to, 16);
        zero(b + 40, 8);
        b[40] = 2;
        put32(b + 44, l->mtu6);
        copy(b + 48, p, 512);
        icmp6(l, from, p + 8, 8 + 512);
        return;
    }
    l->to_modem(l->ctx, p, bytes);
}

void lan_from_host(struct lan *l, const uint8_t *f, uint32_t n)
{
    if (!l->up || n < 14) return;
    const uint32_t type = be16(f + 12);
    if (type == 0x0806 && l->has4) arp(l, f + 14, n - 14);
    else if (type == 0x0800) ipv4(l, f + 14, n - 14);
    else if (type == 0x86dd) ipv6(l, f + 14, n - 14);
    else ++l->kept;
}

void lan_from_modem(struct lan *l, const uint8_t *p, uint32_t n)
{
    if (!l->up || n < 20 || n > 1500) { ++l->odd; return; }
    if (p[0] >> 4 == 4) give(l, 0x0800, p, n);
    else if (p[0] >> 4 == 6 && n >= 40) give(l, 0x86dd, p, n);
    else ++l->odd;
}
