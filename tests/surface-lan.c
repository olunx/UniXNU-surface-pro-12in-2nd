/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-lan.c package/yoga-usb/surface_lan.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_lan.h"

static uint8_t h[2000], out[2000];
static uint32_t hn, on, hosts, outs;
static uint32_t b16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t sum(uint32_t s, const uint8_t *p, uint32_t n) { for (uint32_t i = 0; i < n; ++i) s += i & 1 ? p[i] : p[i] * 256u; while (s >> 16) s = (s & 0xffff) + (s >> 16); return s; }
static void host(void *c, const uint8_t head[14], const uint8_t *p, uint32_t n) { (void)c; ++hosts; memcpy(h, head, 14); memcpy(h + 14, p, n); hn = 14 + n; assert(!memcmp(h, "\2HOST!", 6) && !memcmp(h + 6, "\2ROUTE", 6)); }
static void modem(void *c, const uint8_t *p, uint32_t n) { (void)c; ++outs; memcpy(out, p, n); on = n; }
static const uint8_t *opt(const uint8_t *d, uint32_t n, uint8_t code) { for (uint32_t at = 240; at < n && d[at] != 255; at += 2u + d[at + 1]) if (d[at] == code) return d + at + 1; return 0; }
static struct lan l;
static void send(uint32_t type, const uint8_t *p, uint32_t n) { uint8_t *f = malloc(14 + n); memset(f, 0xff, 12); f[12] = (uint8_t)(type >> 8); f[13] = (uint8_t)type; memcpy(f + 14, p, n); lan_from_host(&l, f, 14 + n); free(f); }
static void check4(const uint8_t *p) { assert(sum(0, p, 20) == 0xffff); }
static uint32_t v4(uint8_t *p, const char *from, const char *to, uint8_t proto, uint32_t n) { memset(p, 0, n); p[0] = 0x45; p[2] = (uint8_t)(n >> 8); p[3] = (uint8_t)n; p[8] = 64; p[9] = proto; memcpy(p + 12, from, 4); memcpy(p + 16, to, 4); return n; }
static uint32_t ask(uint8_t *p, uint8_t kind, const char *want, const char *server)
{
    v4(p, "\0\0\0\0", "\377\377\377\377", 17, 300);
    p[21] = 68; p[23] = 67;
    uint8_t *d = p + 28, *o = d + 240;
    d[0] = d[1] = 1; d[2] = 6; memcpy(d + 4, "xid!", 4); memcpy(d + 28, "\2HOST!", 6); memcpy(d + 236, "\x63\x82\x53\x63", 4);
    *o++ = 53; *o++ = 1; *o++ = kind;
    if (want) { *o++ = 50; *o++ = 4; memcpy(o, want, 4); o += 4; }
    if (server) { *o++ = 54; *o++ = 4; memcpy(o, server, 4); o += 4; }
    *o = 255;
    return 300;
}
int main(void)
{
    uint8_t p[2000];
    struct mbim_addresses a = {.v4 = {10, 1, 2, 3}, .v4_dns = {{8, 8, 8, 8}, {1, 1, 1, 1}}, .v4_servers = 2, .v4_mtu = 1428, .v6_mtu = 1420, .has_v4 = 1, .has_v6 = 1};
    l = (struct lan){.to_host = host, .to_modem = modem, .host = "\2HOST!", .router = "\2ROUTE"};
    send(0x0800, p, ask(p, 1, 0, 0)); assert(!hosts);               /* no connection: silence */
    for (unsigned last = 0; last < 256; ++last) for (unsigned third = 0; third < 256; third += 5) {      /* any address gets a usable range */
        a.v4[2] = (uint8_t)third; a.v4[3] = (uint8_t)last;
        lan_link(&l, &a);
        uint32_t own = 0, gate = 0, mask = 0;
        for (unsigned k = 0; k < 4; ++k) { own = own << 8 | l.address[k]; gate = gate << 8 | l.gateway[k]; mask = mask << 8 | l.mask[k]; }
        assert(own != gate && (own & mask) == (gate & mask) && (own & ~mask) && (own | mask) != ~0u && (gate & ~mask) && (gate | mask) != ~0u);
    }
    a.v4[2] = 2; a.v4[3] = 5; memcpy(a.v4_gateway, "\12\1\2\6", 4); a.has_v4_gateway = 1;
    lan_link(&l, &a);
    assert(!memcmp(l.gateway, "\12\1\2\6", 4) && !memcmp(l.mask, "\377\377\377\370", 4));
    /* DHCP: the usual four messages, a wrong wish, another server's */
    send(0x0800, p, ask(p, 1, 0, 0));
    const uint8_t *d = h + 14 + 28;
    assert(hosts == 1 && hn >= 342 && b16(h + 12) == 0x800 && opt(d, hn - 42, 53)[1] == 2 && !memcmp(d + 16, l.address, 4) && !memcmp(d + 4, "xid!", 4) && !memcmp(opt(d, hn - 42, 3) + 1, l.gateway, 4));
    assert(opt(d, hn - 42, 6)[0] == 8 && b16(opt(d, hn - 42, 26) + 1) == 1428);
    check4(h + 14);
    assert(sum(17 + b16(h + 14 + 24), h + 14 + 12, hn - 14 - 12) == 0xffff);
    send(0x0800, p, ask(p, 3, "\12\1\2\5", "\12\1\2\6")); assert(hosts == 2 && opt(d, hn - 42, 53)[1] == 5);
    send(0x0800, p, ask(p, 3, "\300\250\1\7", 0)); assert(hosts == 3 && opt(d, hn - 42, 53)[1] == 6);
    send(0x0800, p, ask(p, 3, "\12\1\2\5", "\1\2\3\4")); assert(hosts == 3);
    /* ARP */
    memcpy(p, "\0\1\10\0\6\4\0\1\2HOST!\12\1\2\5\0\0\0\0\0\0\12\1\2\6", 28);
    send(0x0806, p, 28); assert(hosts == 4 && b16(h + 14 + 6) == 2 && !memcmp(h + 14 + 8, "\2ROUTE\12\1\2\6\2HOST!\12\1\2\5", 20));
    memcpy(p + 24, "\12\1\2\5", 4); send(0x0806, p, 28); memset(p + 14, 0, 4); send(0x0806, p, 28); assert(hosts == 4);
    /* what goes out and what stays */
    send(0x0800, p, v4(p, "\12\1\2\5", "\1\1\1\1", 6, 1400)); assert(outs == 1 && on == 1400);
    static const char *stay[] = {"\340\0\0\373", "\377\377\377\377", "\12\1\2\7", "\12\1\2\0", "\177\0\0\1", "\251\376\1\1"};
    for (unsigned k = 0; k < 6; ++k) send(0x0800, p, v4(p, "\12\1\2\5", stay[k], 17, 60));
    send(0x0800, p, v4(p, "\251\376\7\7", "\1\1\1\1", 6, 60)); assert(outs == 1 && hosts == 4 && l.kept == 7);
    v4(p, "\12\1\2\5", "\1\1\1\1", 6, 1500); send(0x0800, p, 1500);
    assert(outs == 1 && hosts == 5 && h[34] == 3 && h[35] == 4 && b16(h + 40) == 1428 && !memcmp(h + 42, p, 28) && sum(0, h + 34, hn - 34) == 0xffff); check4(h + 14);
    /* IPv6: a router question goes out, a neighbour question is answered, a check whether an address is free is not */
    memset(p, 0, sizeof(p)); p[0] = 0x60; p[5] = 16; p[6] = 58; p[7] = 255; p[8] = 0xfe; p[9] = 0x80; p[23] = 9; p[24] = 0xff; p[25] = 2; p[39] = 2; p[40] = 133;
    send(0x86dd, p, 56); assert(outs == 2 && on == 56);
    p[5] = 24; p[40] = 135; p[48] = 0xfe; p[49] = 0x80; p[63] = 1;
    send(0x86dd, p, 64); assert(hosts == 6 && h[54] == 136 && !memcmp(h + 62, p + 48, 16) && !memcmp(h + 80, "\2ROUTE", 6) && h[21] == 255 && sum(58 + 32, h + 22, 32 + 32) == 0xffff);
    memset(p + 8, 0, 16); send(0x86dd, p, 64); assert(hosts == 6 && outs == 2);
    p[8] = 0x20; p[9] = 1; p[24] = 0x26; p[6] = 6; p[4] = 1420 >> 8; p[5] = 1420 & 255;
    send(0x86dd, p, 1460); assert(hosts == 7 && h[54] == 2 && b16(h + 60) == 1420 && sum(58 + 520, h + 22, 32 + 520) == 0xffff && outs == 2);
    p[4] = 0; p[5] = 20; send(0x86dd, p, 60); assert(outs == 3);
    p[24] = 0xff; send(0x86dd, p, 60); assert(outs == 3);
    /* from the modem */
    lan_from_modem(&l, p, 60); assert(hosts == 8 && b16(h + 12) == 0x86dd && hn == 74);
    lan_from_modem(&l, p, 10); p[0] = 0; lan_from_modem(&l, p, 60); assert(hosts == 8);
    srand(2);                                                       /* and anything */
    for (unsigned n = 0; n < 500000; ++n) {
        const uint32_t size = 1 + (uint32_t)rand() % 400;
        uint8_t *q = malloc(size + 330);
        for (uint32_t k = 0; k < size; ++k) q[k] = (uint8_t)rand();
        const unsigned kind = (unsigned)rand() % 4;
        if (kind == 0 && size >= 300) { ask(q, (uint8_t)(rand() % 9), 0, 0); for (unsigned k = 0; k < 4; ++k) q[268 + rand() % 32] = (uint8_t)rand(); }
        if (kind == 1) { q[0] = 0x45; if (size > 20) { q[2] = 0; q[3] = (uint8_t)size; memcpy(q + 12, l.address, 4); } }
        if (kind == 2) { q[0] = 0x60; if (size > 44) { q[4] = 0; q[5] = (uint8_t)(size - 40); q[6] = 58; q[40] = (uint8_t)(133 + rand() % 3); } }
        uint8_t *tight = realloc(q, size);
        send(kind == 2 ? 0x86dd : kind == 3 ? 0x806 : 0x800, tight, size);
        lan_from_modem(&l, tight, size);
        free(tight);
    }
    lan_link(&l, 0); const uint32_t was = hosts; send(0x0806, p, 28); lan_from_modem(&l, p, 60); assert(hosts == was);
    puts("PASS: network side: addresses for macOS, ARP, neighbours, packet size, nothing local goes out, 500000 broken packets");
    return 0;
}
