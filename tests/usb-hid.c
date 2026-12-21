/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* usb_hid.c and xhci.c against a small model of an xHCI controller with a USB topology behind it: a high-speed dock hub, a second
 * hub behind it, a low-speed mouse, a full-speed keyboard with a wheel interface, and a high-speed disk that is not ours.
 * The model reads rings and contexts from "DMA" memory as the specification lays them out, and checks what the driver wrote. */
#include "../package/yoga-usb/usb_hid.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BUS 0x880000000ull
static uint8_t arena[1024 * 1024] __attribute__((aligned(65536)));
static uint32_t reg[0x8000 / 4];
static uint64_t now = 1000;
#define CTX 64
static void *mem(uint64_t bus) { assert(bus >= BUS && bus < BUS + sizeof arena); return arena + (bus - BUS); }
static uint64_t r64(const void *p) { uint64_t v; memcpy(&v, p, 8); return v; }

struct dev { const char *name; int speed, cls, ports, parent, port, present, enabled, changed, address, slot, configured, stall_idle; const uint8_t *config; int config_len;
    const uint8_t *hid[2]; int hid_len[2]; uint8_t report[2][16]; int report_len[2]; };
static const uint8_t mouse_hid[] = {5,1,9,2,0xa1,1,9,1,0xa1,0,5,9,0x19,1,0x29,3,0x15,0,0x25,1,0x95,3,0x75,1,0x81,2,0x95,1,0x75,5,0x81,3,
    5,1,9,0x30,9,0x31,9,0x38,0x15,0x81,0x25,0x7f,0x75,8,0x95,3,0x81,6,0xc0,0xc0};
static const uint8_t kbd_hid[] = {5,1,9,6,0xa1,1,5,7,0x19,0xe0,0x29,0xe7,0x15,0,0x25,1,0x75,1,0x95,8,0x81,2,0x95,1,0x75,8,0x81,1,
    0x95,6,0x75,8,0x15,0,0x25,0x65,0x19,0,0x29,0x65,0x81,0,0xc0};
static const uint8_t media_hid[] = {5,0xc,9,1,0xa1,1,0x85,1,0x75,16,0x95,1,0x81,0,0xc0,6,0,0xff,9,1,0xa1,1,0x85,2,0x75,8,0x95,15,0x81,2,0xc0};
static const uint8_t mouse_cfg[] = {9,2,34,0,1,1,0,0xa0,50, 9,4,0,0,1,3,1,2,0, 9,0x21,0x11,1,0,1,0x22,sizeof mouse_hid,0, 7,5,0x81,3,4,0,10};
static const uint8_t kbd_cfg[] = {9,2,59,0,2,1,0,0xa0,50, 9,4,0,0,1,3,1,1,0, 9,0x21,0x11,1,0,1,0x22,sizeof kbd_hid,0, 7,5,0x81,3,8,0,8,
    9,4,1,0,1,3,0,0,0, 9,0x21,0x11,1,0,1,0x22,sizeof media_hid,0, 7,5,0x82,3,16,0,4};
static const uint8_t hub_cfg[] = {9,2,25,0,1,1,0,0xe0,0, 9,4,0,0,1,9,0,0,0, 7,5,0x81,3,1,0,12};
static const uint8_t disk_cfg[] = {9,2,32,0,1,1,0,0x80,50, 9,4,0,0,2,8,6,0x50,0, 7,5,0x81,2,0,2,0, 7,5,2,2,0,2,0};
enum { DOCK, INNER, MOUSE, KBD, DISK, DEVS };
static struct dev d[DEVS] = {
    [DOCK] = {.name="dock", .speed=3, .cls=9, .ports=4, .parent=-1, .port=1, .present=1, .config=hub_cfg, .config_len=25},
    [INNER] = {.name="inner", .speed=3, .cls=9, .ports=4, .parent=DOCK, .port=3, .present=1, .config=hub_cfg, .config_len=25},
    [MOUSE] = {.name="mouse", .speed=2, .parent=INNER, .port=2, .present=1, .config=mouse_cfg, .config_len=34, .hid={mouse_hid}, .hid_len={sizeof mouse_hid}, .stall_idle=1},
    [KBD] = {.name="kbd", .speed=1, .parent=DOCK, .port=1, .present=1, .config=kbd_cfg, .config_len=59, .hid={kbd_hid, media_hid}, .hid_len={sizeof kbd_hid, sizeof media_hid}},
    [DISK] = {.name="disk", .speed=3, .parent=DOCK, .port=4, .present=1, .config=disk_cfg, .config_len=32},
};
static uint64_t dequeue[64][32]; static int cycle[64][32], halted[64][32]; static uint64_t cmdptr; static int cmdcycle;
static uint32_t evi, evc; static int root_changed;
static int slot_used[64];

static int visible(int i) { for (; i >= 0; i = d[i].parent) { if (!d[i].present) return 0; } return 1; }
static void event(uint64_t parameter, uint32_t status, uint32_t control)
{
    uint8_t *erst = mem((uint64_t)reg[(0x1000 + 0x20 + 0x10) / 4] | (uint64_t)reg[(0x1000 + 0x20 + 0x14) / 4] << 32);
    uint32_t *trb = mem(r64(erst) + 16 * evi);
    trb[0] = (uint32_t)parameter; trb[1] = parameter >> 32; trb[2] = status; trb[3] = control | evc;
    if (++evi == 64) { evi = 0; evc ^= 1; }
}
static uint32_t *next(uint64_t *at, int *cyc, uint64_t *where)
{
    for (;;) {
        uint32_t *t = mem(*at);
        if ((t[3] & 1) != (uint32_t)*cyc) return NULL;
        if (((t[3] >> 10) & 63) == 6) { if (t[3] & 2) *cyc ^= 1; *at = (uint64_t)t[0] | (uint64_t)t[1] << 32; continue; }
        *where = *at; *at += 16; return t;
    }
}
static int by_slot(int slot) { for (int i = 0; i < DEVS; i++) if (d[i].slot == slot) return i; return -1; }
static uint8_t *outctx(int slot) { uint64_t *dcbaa = mem((uint64_t)reg[(0x20 + 0x30) / 4] | (uint64_t)reg[(0x20 + 0x34) / 4] << 32); return mem(dcbaa[slot]); }

static void commands(void)
{
    uint64_t where; uint32_t *t;
    while ((t = next(&cmdptr, &cmdcycle, &where))) {
        const uint32_t type = (t[3] >> 10) & 63; int slot = t[3] >> 24, code = 1; const uint64_t par = (uint64_t)t[0] | (uint64_t)t[1] << 32;
        if (type == 9) { for (slot = 1; slot < 64 && slot_used[slot]; slot++) {} assert(slot < 64); slot_used[slot] = 1; }
        else if (type == 10) { int i = by_slot(slot); if (i >= 0) d[i].slot = 0; slot_used[slot] = 0; }
        else if (type == 11) {
            uint8_t *in = mem(par); uint32_t *sc = (uint32_t *)(in + CTX), *ep = (uint32_t *)(in + 2 * CTX);
            /* Find the device the route names. */
            int at = -1; for (int i = 0; i < DEVS; i++) if (d[i].parent < 0) at = i;
            for (uint32_t route = sc[0] & 0xfffff; route; route >>= 4) { int f = -1; for (int i = 0; i < DEVS; i++) if (d[i].parent == at && d[i].port == (int)(route & 15)) f = i; at = f; assert(at >= 0); }
            assert(visible(at) && d[at].enabled && ((sc[0] >> 20) & 15) == (uint32_t)d[at].speed && ((sc[1] >> 16) & 255) == 1);
            if (d[at].speed != 3) {     /* translated by the nearest high-speed hub */
                int hub = d[at].parent, port = d[at].port; while (d[hub].speed != 3) { port = d[hub].port; hub = d[hub].parent; }
                assert((int)(sc[2] & 255) == d[hub].slot && (int)((sc[2] >> 8) & 255) == port);
            } else assert(!(sc[2] & 0xffff));
            if (d[at].parent >= 0) { uint32_t *p = (uint32_t *)outctx(d[d[at].parent].slot); assert(p[0] >> 26 & 1); assert(p[1] >> 24 == (uint32_t)d[d[at].parent].ports); }
            d[at].slot = slot; d[at].configured = 0;
            memcpy(outctx(slot), in + CTX, 2 * CTX);
            dequeue[slot][1] = r64(ep + 2) & ~15ull; cycle[slot][1] = ep[2] & 1; halted[slot][1] = 0;
        } else if (type == 12 || type == 13) {
            uint8_t *in = mem(par); uint32_t add = ((uint32_t *)in)[1]; uint8_t *out = outctx(slot);
            if (type == 12 && (add & 1)) memcpy(out, in + CTX, 32);
            for (int e = 1; e < 32; e++) if (add >> e & 1) {
                memcpy(out + e * CTX, in + (e + 1) * CTX, 32);
                uint32_t *ep = (uint32_t *)(in + (e + 1) * CTX);
                if (type == 12) { dequeue[slot][e] = r64(ep + 2) & ~15ull; cycle[slot][e] = ep[2] & 1; halted[slot][e] = 0;
                    assert(((ep[1] >> 3) & 7) == 7 && (ep[0] >> 16 & 255) >= 3 && ep[4] >> 16 == ep[1] >> 16); assert((((uint32_t *)out)[0] >> 27) >= (uint32_t)e); }
                else assert(ep[1] >> 16 == 64);
            }
        } else if (type == 14) { int e = t[3] >> 16 & 31; if (!halted[slot][e]) code = 19; halted[slot][e] = 2; }
        else if (type == 16) { int e = t[3] >> 16 & 31; assert(halted[slot][e] == 2); halted[slot][e] = 0; dequeue[slot][e] = par & ~15ull; cycle[slot][e] = par & 1; }
        else { printf("command %u\n", type); abort(); }
        event(where, code << 24, 33 << 10 | (uint32_t)slot << 24);
    }
}
static int setup(int i, const uint8_t *s, uint8_t *data)   /* bytes answered, or -1 to stall */
{
    const int type = s[0], req = s[1], val = s[2] | s[3] << 8, idx = s[4] | s[5] << 8, len = s[6] | s[7] << 8;
    static uint8_t b[512]; int n = 0; const uint8_t *from = b;
    if (type == 0x80 && req == 6 && val >> 8 == 1) { uint8_t dd[18] = {18,1,0,2,d[i].cls,0,0,d[i].speed == 2 ? 8 : 64,0x6d,4,(uint8_t)(0x10 + i),0xc0,0,1,0,2,0,1}; memcpy(b, dd, n = 18); }
    else if (type == 0x80 && req == 6 && val >> 8 == 2) { from = d[i].config; n = d[i].config_len; }
    else if (type == 0x80 && req == 6 && val >> 8 == 3) { uint8_t s2[] = {12,3,'M',0,'o',0,'u',0,'s',0,'e',0}; memcpy(b, s2, n = 12); }
    else if (type == 0x00 && req == 9) d[i].configured = val;
    else if (type == 0xa0 && req == 6 && d[i].cls == 9) { uint8_t h[9] = {9,0x29,(uint8_t)d[i].ports,0x20,0,50,0,0,0xff}; memcpy(b, h, n = 9); }
    else if (type == 0x23 && d[i].cls == 9) { for (int c = 0; c < DEVS; c++) if (d[c].parent == i && d[c].port == idx) { if (req == 3 && val == 4 && d[c].present) { d[c].enabled = 1; d[c].changed |= 16; } if (req == 1) d[c].changed &= ~(1 << (val - 16)); } }
    else if (type == 0xa3 && d[i].cls == 9) { memset(b, 0, 4); b[1] = 1; n = 4; for (int c = 0; c < DEVS; c++) if (d[c].parent == i && d[c].port == idx) { if (d[c].present) b[0] |= 1; if (d[c].enabled && d[c].present) { b[0] |= 2; b[1] |= d[c].speed == 2 ? 2 : d[c].speed == 3 ? 4 : 0; } b[2] = d[c].changed; } }
    else if (type == 0x21 && req == 10) { if (d[i].stall_idle) return -1; }
    else if (type == 0x21 && req == 11) {}
    else if (type == 0x21 && req == 9) { printf("  output report to %s: %02x\n", d[i].name, data[0]); }
    else if (type == 0x81 && req == 6 && val == 0x2200) { from = d[i].hid[idx]; n = d[i].hid_len[idx]; }
    else { printf("setup %02x %02x %04x %04x to %s\n", type, req, val, idx, d[i].name); abort(); }
    if (n > len) n = len;
    if (n) memcpy(data, from, n);
    return n;
}
static void endpoint(int slot, int e)
{
    int i = by_slot(slot); if (i < 0) return;
    uint64_t where; uint32_t *t;
    if (halted[slot][e]) return;
    if (e == 1) {
        while ((t = next(&dequeue[slot][1], &cycle[slot][1], &where))) {
            assert(((t[3] >> 10) & 63) == 2); uint8_t s[8]; memcpy(s, t, 8);
            uint8_t data[4096]; int length = s[6] | s[7] << 8; uint32_t *dt = NULL; uint64_t dw = 0;
            if (length) { dt = next(&dequeue[slot][1], &cycle[slot][1], &dw); assert(((dt[3] >> 10) & 63) == 3 && (int)dt[2] == length); if (!(s[0] & 0x80)) memcpy(data, mem(r64(dt)), length); }
            t = next(&dequeue[slot][1], &cycle[slot][1], &where); assert(((t[3] >> 10) & 63) == 4);
            if (!visible(i)) { event(where, 4u << 24, 32 << 10 | 1 << 16 | (uint32_t)slot << 24); halted[slot][1] = 1; return; }
            int n = setup(i, s, data);
            if (n < 0) { event(where, 6u << 24, 32 << 10 | 1 << 16 | (uint32_t)slot << 24); halted[slot][1] = 1; return; }
            if (dt && (s[0] & 0x80)) memcpy(mem(r64(dt)), data, n);
            event(where, 1u << 24, 32 << 10 | 1 << 16 | (uint32_t)slot << 24);
        }
        return;
    }
    int k = e == 3 ? 0 : 1;
    if (!visible(i)) { if ((t = next(&dequeue[slot][e], &cycle[slot][e], &where))) { halted[slot][e] = 1; event(where, 4u << 24 | t[2], 32 << 10 | (uint32_t)e << 16 | (uint32_t)slot << 24); } return; }
    if (!d[i].report_len[k]) return;
    if (!(t = next(&dequeue[slot][e], &cycle[slot][e], &where))) return;
    /* A transfer longer than the report ends early only on a short packet. */
    const int packet = ((uint32_t *)(outctx(slot) + e * CTX))[1] >> 16;
    assert((int)(t[2] & 0x1ffff) == d[i].report_len[k] || d[i].report_len[k] % packet);
    memcpy(mem(r64(t)), d[i].report[k], d[i].report_len[k]);
    event(where, ((int)(t[2] & 0x1ffff) == d[i].report_len[k] ? 1u : 13u) << 24 | ((t[2] & 0x1ffff) - d[i].report_len[k]), 32 << 10 | (uint32_t)e << 16 | (uint32_t)slot << 24);
    d[i].report_len[k] = 0;
}
static uint32_t portsc(void) { uint32_t v = 1u << 9; if (d[DOCK].present) v |= 1; if (d[DOCK].present && d[DOCK].enabled) v |= 2 | 3u << 10; else if (d[DOCK].present) v |= 1u << 10 | 7u << 5; if (root_changed) v |= 1u << 21; return v; }

uint32_t xhci_rd32(uintptr_t a)
{
    if (a == 0) return 0x01200020; if (a == 4) return 0x02000340; if (a == 8) return 0; if (a == 0x10) return 1 | 1 << 2; if (a == 0x14) return 0x2000; if (a == 0x18) return 0x1000;
    if (a == 0x24) return reg[0x20 / 4] & 1 ? 0 : 1; if (a == 0x28) return 1; if (a == 0x20 + 0x400) return portsc(); if (a == 0x20 + 0x410) return 0x2a0;
    return reg[a / 4];
}
void xhci_wr32(uintptr_t a, uint32_t v)
{
    if (a == 0x20 && (v & 2)) { memset(reg, 0, sizeof reg); evi = 0; evc = 1; memset(slot_used, 0, sizeof slot_used); for (int i = 0; i < DEVS; i++) { d[i].slot = 0; d[i].enabled = 0; } return; }
    if (a == 0x20 + 0x400) { if (v & 16) { d[DOCK].enabled = d[DOCK].present; root_changed = 1; } if (v & (1u << 21)) root_changed = 0; return; }
    reg[a / 4] = v;
    if (a == 0x20 && (v & 1)) { cmdptr = ((uint64_t)reg[0x38 / 4] | (uint64_t)reg[0x3c / 4] << 32) & ~63ull; cmdcycle = 1; }
    if (a == 0x2000) commands();
    else if (a > 0x2000 && a < 0x2000 + 4 * 65) endpoint((a - 0x2000) / 4, v);
}
uint64_t xhci_rd64(uintptr_t a) { return reg[a / 4] | (uint64_t)reg[a / 4 + 1] << 32; }
void xhci_wr64(uintptr_t a, uint64_t v) { reg[a / 4] = (uint32_t)v; reg[a / 4 + 1] = v >> 32; }
void xhci_delay_us(uint64_t us) { now += us; }
uint64_t xhci_now_us(void) { return ++now; }

static int attached, detached, inputs, quiet; static uint8_t last[64]; static uint32_t last_len; static void *clients[16];
void *usb_hid_attach(const struct usb_hid_node *n, const struct usb_hid_interface *i, const uint8_t *desc, uint32_t len)
{ if (!quiet) printf("  attach %04x:%04x '%s' interface %u, descriptor %u, report %u\n", n->vendor, n->product, n->name, i->number, len, i->length); assert(desc[0] == 5); clients[attached] = (void *)(uintptr_t)(100 + attached); return clients[attached++]; }
void usb_hid_input(void *c, const uint8_t *b, uint32_t n) { (void)c; inputs++; last_len = n; memcpy(last, b, n); }
void usb_hid_detach(void *c) { (void)c; detached++; }
void usb_hid_log(const char *w, uint32_t a, uint32_t b, uint32_t c, uint32_t e) { if (!quiet) printf("  log: %s: %u %u %u %u\n", w, a, b, c, e); }

static struct usb_hid h;
static void spin(int n) { while (n--) { uint32_t us = usb_hid_service(&h); assert(us); now += us; } }
static void send(int i, int k, const uint8_t *r, int n) { memcpy(d[i].report[k], r, n); d[i].report_len[k] = n; endpoint(d[i].slot, k ? 5 : 3); }
int main(void)
{
    assert(usb_hid_input_length(mouse_hid, sizeof mouse_hid) == 4 && usb_hid_input_length(kbd_hid, sizeof kbd_hid) == 8 && usb_hid_input_length(media_hid, sizeof media_hid) == 16);
    usb_hid_prepare(&h, 0, arena, BUS, sizeof arena);
    spin(20);
    assert(attached == 3 && !detached && !d[DISK].slot);
    /* Low speed, 10 ms: 2^(6)*125 us = 8 ms. */
    assert((((uint32_t *)(outctx(d[MOUSE].slot) + 3 * CTX))[0] >> 16 & 255) == 6);
    const uint8_t move[4] = {1, 5, 0xfb, 0}, key[8] = {2, 0, 4}, media[3] = {1, 0xe9, 0};
    for (int n = 0; n < 500; n++) { send(MOUSE, 0, move, 4); spin(1); assert(inputs == n + 1 && last_len == 4 && !memcmp(last, move, 4)); }
    send(KBD, 0, key, 8); spin(1); assert(last_len == 8 && last[2] == 4);
    send(KBD, 1, media, 3); spin(1); assert(last_len == 3 && last[1] == 0xe9);
    const uint8_t led = 2; assert(!usb_hid_set_report(&h, clients[0], 2, 0, &led, 1));
    puts("mouse unplugged and plugged"); inputs = 0;
    d[MOUSE].present = 0; d[MOUSE].enabled = 0; d[MOUSE].changed |= 1; endpoint(d[MOUSE].slot, 3); spin(400); assert(detached == 1);
    d[MOUSE].present = 1; d[MOUSE].changed |= 1; spin(400); assert(attached == 4); send(MOUSE, 0, move, 4); spin(1); assert(inputs == 1);
    puts("150 replugs, past the arena"); quiet = 1;
    for (int n = 0; n < 150; n++) { d[MOUSE].present = 0; d[MOUSE].enabled = 0; d[MOUSE].changed |= 1; spin(400); d[MOUSE].present = 1; d[MOUSE].changed |= 1; attached = 0; spin(800); assert(attached >= 1); }
    inputs = 0; send(MOUSE, 0, move, 4); spin(1); assert(inputs == 1 && h.starts > 1);
    quiet = 0; puts("dock unplugged and plugged"); attached = detached = 0;
    d[DOCK].present = 0; d[DOCK].enabled = 0; spin(400); assert(detached == 3 && !h.root_port);
    d[DOCK].present = 1; for (int i = 0; i < DEVS; i++) d[i].enabled = 0; spin(400); assert(attached == 3);
    printf("PASS: %u starts, %llu reports, %llu errors\n", h.starts, (unsigned long long)h.reports, (unsigned long long)h.errors);
}
