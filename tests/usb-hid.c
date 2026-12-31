/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* usb_hid.c and xhci.c against a small model of an xHCI controller with a USB topology behind it: a high-speed dock hub, a second
 * hub behind it, a low-speed mouse, a full-speed keyboard with a wheel interface, and a high-speed USB stick (usb_storage.c).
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
/* The same kind of disk as a SuperSpeed device describes itself there: packets of 1024 bytes, sixteen in a burst. */
static const uint8_t fast_cfg[] = {9,2,44,0,1,1,0,0x80,50, 9,4,0,0,2,8,6,0x50,0, 7,5,0x81,2,0,4,0, 6,0x30,15,0,0,0, 7,5,2,2,0,4,0, 6,0x30,15,0,0,0};
enum { DOCK, INNER, MOUSE, KBD, DISK, FAST, DEVS };
/* The fast lanes of the port (usb_hid_lanes) and what is plugged into it: FAST is a SuperSpeed disk straight at the root port, in
 * place of the dock. It is on the USB 2 pins until the lanes are up the way round its plug is, its cable has the fast wires, and a
 * USB 2 reset has made it look again; then it is on the SuperSpeed root port, port 2. */
static int lanes_on, lanes_way, lanes_fail, lanes_ups, lanes_downs, cable_way, cable_fast = 1, fast_capable = 1, fast_on_ss, bos_asked;
static struct dev d[DEVS] = {
    [DOCK] = {.name="dock", .speed=3, .cls=9, .ports=4, .parent=-1, .port=1, .present=1, .config=hub_cfg, .config_len=25},
    [INNER] = {.name="inner", .speed=3, .cls=9, .ports=4, .parent=DOCK, .port=3, .present=1, .config=hub_cfg, .config_len=25},
    [MOUSE] = {.name="mouse", .speed=2, .parent=INNER, .port=2, .present=1, .config=mouse_cfg, .config_len=34, .hid={mouse_hid}, .hid_len={sizeof mouse_hid}, .stall_idle=1},
    [KBD] = {.name="kbd", .speed=1, .parent=DOCK, .port=1, .present=1, .config=kbd_cfg, .config_len=59, .hid={kbd_hid, media_hid}, .hid_len={sizeof kbd_hid, sizeof media_hid}},
    [DISK] = {.name="disk", .speed=3, .parent=DOCK, .port=4, .present=1, .config=disk_cfg, .config_len=32},
    [FAST] = {.name="fast", .speed=3, .parent=-1, .port=1, .present=0, .config=disk_cfg, .config_len=32},
};
static int root(void) { for (int i = 0; i < DEVS; i++) if (d[i].parent < 0 && d[i].present) return i; return -1; }
static uint64_t dequeue[64][32]; static int cycle[64][32], halted[64][32]; static uint64_t cmdptr; static int cmdcycle;
static uint32_t evi, evc; static int root_changed, bad_address;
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
        else if (type == 11 && bad_address) { bad_address--; code = 4; }
        else if (type == 11) {
            uint8_t *in = mem(par); uint32_t *sc = (uint32_t *)(in + CTX), *ep = (uint32_t *)(in + 2 * CTX);
            /* Find the device the route names. */
            int at = root(); assert(at >= 0); const int top = at;
            for (uint32_t route = sc[0] & 0xfffff; route; route >>= 4) { int f = -1; for (int i = 0; i < DEVS; i++) if (d[i].parent == at && d[i].port == (int)(route & 15)) f = i; at = f; assert(at >= 0); }
            assert(visible(at) && d[at].enabled && ((sc[0] >> 20) & 15) == (uint32_t)d[at].speed && ((sc[1] >> 16) & 255) == (top == FAST && fast_on_ss ? 2u : 1u));
            if (d[at].speed < 3) {     /* translated by the nearest high-speed hub */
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
                    if (by_slot(slot) == DISK) assert(((ep[1] >> 3) & 7) == (e & 1 ? 6u : 2u) && ep[1] >> 16 == 512);
                    else if (by_slot(slot) == FAST) assert(((ep[1] >> 3) & 7) == (e & 1 ? 6u : 2u) && ep[1] >> 16 == (fast_on_ss ? 1024u : 512u) && (ep[1] >> 8 & 255) == (fast_on_ss ? 15u : 0u)); else assert(((ep[1] >> 3) & 7) == 7 && (ep[0] >> 16 & 255) >= 3 && ep[4] >> 16 == ep[1] >> 16); assert((((uint32_t *)out)[0] >> 27) >= (uint32_t)e); }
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
    if (type == 0x80 && req == 6 && val >> 8 == 1) { uint8_t dd[18] = {18,1,0,2,d[i].cls,0,0,d[i].speed == 2 ? 8 : 64,0x6d,4,(uint8_t)(0x10 + i),0xc0,0,1,0,2,0,1};
        if (i == FAST) { dd[2] = fast_on_ss ? 0x20 : 0x10; dd[3] = fast_on_ss ? 3 : 2; if (fast_on_ss) dd[7] = 9; } memcpy(b, dd, n = 18); }
    else if (type == 0x80 && req == 6 && val >> 8 == 2 && i == FAST && fast_on_ss) { from = fast_cfg; n = sizeof fast_cfg; }
    else if (type == 0x80 && req == 6 && val >> 8 == 2) { from = d[i].config; n = d[i].config_len; }
    /* What else the device can do: only one of USB 2.01 or later is asked. Always the USB 2 extension; SuperSpeed when it is such a device. */
    else if (type == 0x80 && req == 6 && val >> 8 == 15 && i == FAST && !fast_on_ss) { if (len > 5) bos_asked++; const uint8_t all[22] = {5,15,22,0,2, 7,0x10,2,2,0,0,0, 10,0x10,3,0,0x0e,0,1,10,0xff,7};
        memcpy(b, all, 22); n = 22; if (!fast_capable) { b[2] = 12; b[4] = 1; n = 12; } }
    else if (type == 0x80 && req == 6 && val >> 8 == 3) { uint8_t s2[] = {12,3,'M',0,'o',0,'u',0,'s',0,'e',0}; memcpy(b, s2, n = 12); }
    else if (type == 0x00 && req == 9) d[i].configured = val;
    else if (type == 0x02 && req == 1) { const int e = (idx & 15) * 2 + (idx >> 7); assert(!val && halted[d[i].slot][e] == 2); }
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
/* The stick: 3 TiB in the model's eyes when `huge`, 64 MiB of memory otherwise; one command at a time, as the bulk-only specification says. */
#define FLASH (64u << 20)
static uint8_t flash[FLASH + 65536]; static int huge, not_ready, refuse, sensed, mute, wprot, silent_mode; static uint32_t synced;
static int stalls;   /* the stick stalls a data stage it has nothing for, instead of ending it empty */
static struct { int stage; uint32_t tag, length, left; int in, status; uint8_t cdb[16], reply[256]; uint32_t reply_len; uint64_t at; } bot;
static uint32_t b32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void w32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void scsi(const uint8_t *c)
{
    const uint8_t *cdb = c + 15; uint8_t *r = bot.reply; const uint32_t blocks = FLASH / 512;
    assert(c[0] == 'U' && c[1] == 'S' && c[2] == 'B' && c[3] == 'C' && !c[13]);
    memcpy(&bot.tag, c + 4, 4); memcpy(&bot.length, c + 8, 4); bot.in = c[12] >> 7; bot.status = 0; memset(r, 0, 256); bot.reply_len = 0; memcpy(bot.cdb, cdb, 16); bot.at = 0;
    if (refuse && (cdb[0] == 0x28 || cdb[0] == 0x2a)) { refuse--; sensed = 1; bot.status = 1; }
    else switch (cdb[0]) {
    case 0x12: assert(c[14] == 6 && cdb[4] == 36); r[1] = 0x80; memcpy(r + 8, "ACME    Stick \1 X       1.0 ", 28); bot.reply_len = 36; break;
    case 0x00: if (not_ready) { not_ready--; sensed = 1; bot.status = 1; } break;
    case 0x03: assert(sensed); sensed = 0; bot.reply_len = 18; break;
    case 0x25: w32(r, huge ? 0xffffffffu : blocks - 1); w32(r + 4, 512); bot.reply_len = 8; break;
    case 0x9e: assert(huge && cdb[1] == 0x10 && c[14] == 16); w32(r, 1); w32(r + 4, 0x7fffffff); w32(r + 8, 512); bot.reply_len = 32; break;
    case 0x1a: if (silent_mode) { sensed = 1; bot.status = 1; } else { r[0] = 3; r[2] = wprot ? 0x80 : 0; bot.reply_len = 4; } break;
    case 0x28: case 0x2a: { uint32_t lba = b32(cdb + 2), n = cdb[7] << 8 | cdb[8]; assert(n && n * 512 == bot.length && lba + n <= (huge ? 0xffffffffu : blocks)); bot.at = 1 + (uint64_t)lba * 512 % FLASH; bot.reply_len = n * 512; break; }
    case 0x88: case 0x8a: { uint32_t n = cdb[12] << 8 | cdb[13]; uint64_t lba = (uint64_t)b32(cdb + 2) << 32 | b32(cdb + 6); assert(huge && c[14] == 16 && n * 512 == bot.length && lba + n <= 0x180000000ull && lba + n > 0xffffffffull); bot.at = 1 + lba * 512 % FLASH; bot.reply_len = n * 512; break; }
    case 0x35: synced++; break;
    default: printf("scsi %02x\n", cdb[0]); abort();
    }
    bot.stage = bot.length ? 1 : 2;
}
static void stick(int slot, int e)
{
    uint64_t where; uint32_t *t; const int in = e & 1;
    if (mute) return;
    if (bot.stage == 0 && in) return;
    if (!(t = next(&dequeue[slot][e], &cycle[slot][e], &where))) return;
    const uint32_t length = t[2] & 0x1ffff; uint8_t *data = mem(r64(t)); uint32_t moved = length;
    if (bot.stage == 0) { assert(length == 31); scsi(data); }
    else if (bot.stage == 1) {
        assert(in == bot.in && length == bot.length); moved = bot.reply_len < length ? bot.reply_len : length;
        if (bot.at) { if (in) memcpy(data, flash + bot.at - 1, moved); else memcpy(flash + bot.at - 1, data, moved); }
        else if (in) memcpy(data, bot.reply, moved);
        bot.left = bot.length - moved; bot.stage = 2;
        if (!moved && stalls) { halted[slot][e] = 1; bot.left = bot.length; event(where, 6u << 24 | length, 32 << 10 | (uint32_t)e << 16 | (uint32_t)slot << 24); return; }
    } else { assert(in && length == 13); memcpy(data, "USBS", 4); memcpy(data + 4, &bot.tag, 4); const uint32_t left = bot.length ? bot.left : 0; memcpy(data + 8, &left, 4); data[12] = bot.status; bot.stage = 0; }
    event(where, (moved == length ? 1u : 13u) << 24 | (length - moved), 32 << 10 | (uint32_t)e << 16 | (uint32_t)slot << 24);
}
static void endpoint(int slot, int e)
{
    int i = by_slot(slot); if (i < 0) return;
    uint64_t where; uint32_t *t;
    if (halted[slot][e]) return;
    if ((i == DISK || i == FAST) && e != 1 && visible(i)) { stick(slot, e); return; }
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
static uint32_t portsc(void) { const int r = root() == FAST && fast_on_ss ? -1 : root(); uint32_t v = 1u << 9; if (r >= 0) v |= 1; if (r >= 0 && d[r].enabled) v |= 2 | 3u << 10; else if (r >= 0) v |= 1u << 10 | 7u << 5; if (root_changed) v |= 1u << 21; return v; }
/* The SuperSpeed root port: looking for a receiver (0x2a0) until the disk's link is up, then connected, enabled, 5 Gb/s, U0. */
static uint32_t portsc2(void) { return root() == FAST && fast_on_ss ? 1u << 9 | 1 | 2 | 4u << 10 : 0x2a0; }

uint32_t xhci_rd32(uintptr_t a)
{
    if (a == 0) return 0x01200020; if (a == 4) return 0x02000340; if (a == 8) return 0; if (a == 0x10) return 1 | 1 << 2; if (a == 0x14) return 0x2000; if (a == 0x18) return 0x1000;
    if (a == 0x24) return reg[0x20 / 4] & 1 ? 0 : 1; if (a == 0x28) return 1; if (a == 0x20 + 0x400) return portsc(); if (a == 0x20 + 0x410) return portsc2();
    return reg[a / 4];
}
void xhci_wr32(uintptr_t a, uint32_t v)
{
    if (a == 0x20 && (v & 2)) { memset(reg, 0, sizeof reg); evi = 0; evc = 1; memset(slot_used, 0, sizeof slot_used); for (int i = 0; i < DEVS; i++) { d[i].slot = 0; d[i].enabled = 0; } d[FAST].enabled = fast_on_ss; return; }
    if (a == 0x20 + 0x400) { const int r = root();
        if ((v & 16) && r == FAST && !fast_on_ss && lanes_on && lanes_way == cable_way && cable_fast && fast_capable) { fast_on_ss = 1; d[FAST].speed = 4; d[FAST].enabled = 1; root_changed = 1; }
        else if ((v & 16) && r >= 0 && !(r == FAST && fast_on_ss)) { d[r].enabled = 1; root_changed = 1; }
        if (v & (1u << 21)) root_changed = 0; return; }
    if (a == 0x20 + 0x410) return;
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

static struct usb_storage *stick_now; static int sticks, gone;
/* The platform's side of the fast lanes: only with the controller halted; taken down, a disk on them is back on the USB 2 pins. */
int usb_hid_lanes(int on, uint32_t other_way)
{
    assert(!(reg[0x20 / 4] & 1));
    if (!on) { lanes_downs++; lanes_on = 0; if (fast_on_ss) { fast_on_ss = 0; d[FAST].speed = 3; d[FAST].enabled = 0; } return 0; }
    lanes_ups++; if (lanes_fail) return 1;
    lanes_on = 1; lanes_way = (int)other_way; return 0;
}
static void pull(void) { d[FAST].present = 0; d[FAST].enabled = 0; d[FAST].speed = 3; fast_on_ss = 0; bot.stage = 0; }
void *usb_storage_attach(struct usb_storage *s, uint32_t vendor, uint32_t product)
{ if (!quiet) printf("  stick %04x:%04x '%s' '%s' '%s' %llu blocks of %u, protected %u\n", vendor, product, s->vendor, s->product, s->revision, (unsigned long long)s->blocks, s->block, s->protected_); sticks++; stick_now = s; return s; }
void usb_storage_detach(void *client) { assert(client == stick_now); stick_now = NULL; gone++; }
static struct usb_hid h; static void spin(int n);
static void replug(int i) { d[i].present = 0; d[i].enabled = 0; d[i].changed |= 1; bot.stage = 0; spin(400); assert(!stick_now || i != DISK); d[i].present = 1; d[i].changed |= 1; spin(1200); }
static void spin(int n) { while (n--) { uint32_t us = usb_hid_service(&h); assert(us); now += us; } }
static void send(int i, int k, const uint8_t *r, int n) { memcpy(d[i].report[k], r, n); d[i].report_len[k] = n; endpoint(d[i].slot, k ? 5 : 3); }
int main(void)
{
    assert(usb_hid_input_length(mouse_hid, sizeof mouse_hid) == 4 && usb_hid_input_length(kbd_hid, sizeof kbd_hid) == 8 && usb_hid_input_length(media_hid, sizeof media_hid) == 16);
    /* What is published: input devices. A display's brightness control (Monitor page), its sensors, a maker's own page alone: not. */
    static const uint8_t monitor_hid[] = {5,0x80,9,1,0xa1,1,0x85,1,5,0x82,9,0x10,0x15,0,0x27,0xff,0xff,0,0,0x75,32,0x95,1,0xb1,2,0xc0};
    static const uint8_t maker_hid[] = {6,0,0xff,9,1,0xa1,1,0x75,8,0x95,63,0x81,2,0xc0};
    static const uint8_t light_hid[] = {5,0x20,9,0x41,0xa1,1,0x0a,0xd1,4,0x75,16,0x95,1,0x81,2,0xc0};
    static const uint8_t long_hid[] = {0x0b,6,0,1,0,0xa1,1,0xc0};          /* the usage in four bytes: Generic Desktop, keyboard */
    static const uint8_t key_hid[] = {6,0xd0,0xf1,9,1,0xa1,1,0x75,8,0x95,64,0x81,2,0xc0};
    assert(usb_hid_for_input(mouse_hid, sizeof mouse_hid) && usb_hid_top_usage(mouse_hid, sizeof mouse_hid) == 0x10002);
    assert(usb_hid_for_input(kbd_hid, sizeof kbd_hid) && usb_hid_top_usage(kbd_hid, sizeof kbd_hid) == 0x10006);
    assert(usb_hid_for_input(media_hid, sizeof media_hid) && usb_hid_top_usage(media_hid, sizeof media_hid) == 0xc0001);
    assert(!usb_hid_for_input(monitor_hid, sizeof monitor_hid) && usb_hid_top_usage(monitor_hid, sizeof monitor_hid) == 0x800001);
    assert(!usb_hid_for_input(maker_hid, sizeof maker_hid) && usb_hid_top_usage(maker_hid, sizeof maker_hid) == 0xff000001);
    assert(!usb_hid_for_input(light_hid, sizeof light_hid) && usb_hid_top_usage(light_hid, sizeof light_hid) == 0x200041);
    assert(usb_hid_for_input(long_hid, sizeof long_hid) && usb_hid_for_input(key_hid, sizeof key_hid));
    assert(!usb_hid_for_input(kbd_hid, 3) && !usb_hid_for_input(NULL, 0));  /* cut short: nothing named, nothing published */
    usb_hid_prepare(&h, 0, arena, BUS, sizeof arena);
    not_ready = 3;
    spin(20);
    assert(attached == 3 && !detached && sticks == 1 && stick_now && stick_now->blocks == FLASH / 512 && !strcmp(stick_now->product, "Stick   X") && !stick_now->protected_ && stick_now->removable);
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
    /* Just plugged in, it does not answer at first (as the owner's stick on 2026-12-24): tried again. */
    bad_address = 3; d[DOCK].present = 1; for (int i = 0; i < DEVS; i++) d[i].enabled = 0; spin(400); assert(attached == 3 && !bad_address);
    puts("the stick");
    struct usb_storage *s = stick_now; assert(s);
    for (uint32_t n = 0; n < USB_STORAGE_BYTES; n++) s->buffer[n] = (uint8_t)(n * 7 + (n >> 8));
    assert(!usb_storage_move(s, 1000, 128, 0) && flash[1000 * 512 + 777] == (uint8_t)(777 * 7 + 3) && !usb_storage_sync(s) && synced == 1);
    memset(s->buffer, 0, USB_STORAGE_BYTES);
    assert(!usb_storage_move(s, 1001, 1, 1) && s->buffer[5] == (uint8_t)(517 * 7 + 2) && !s->buffer[512]);
    assert(!usb_storage_move(s, s->blocks - 1, 1, 1));
    assert(usb_storage_move(s, s->blocks, 1, 1) == 1 && usb_storage_move(s, s->blocks - 1, 2, 1) == 1 && usb_storage_move(s, 0, 129, 1) == 1 && usb_storage_move(s, 0, 0, 1) == 1);
    /* Refused once: reported, its reason fetched, and the next command works. The mouse goes on meanwhile. */
    refuse = 1; const uint32_t refused = s->refused; assert(usb_storage_move(s, 5, 8, 1) == 1 && !sensed && s->refused == refused + 1 && !usb_storage_move(s, 5, 8, 1));
    inputs = 0; send(MOUSE, 0, move, 4); spin(1); assert(inputs == 1);
    stalls = 1; for (int n = 0; n < 200; n++) { refuse = 1; assert(usb_storage_move(s, 5, 8, 1) == 1 && !usb_storage_move(s, 5, 8, 1)); }
    /* Stops answering: given up in time, started anew, then works again. */
    { const uint64_t before = now; mute = 1; assert(usb_storage_move(s, 5, 8, 1) == -1 && now - before < 10000000); mute = 0; bot.stage = 0; s->broken = 1; const int had = sticks; spin(800); assert(sticks == had + 1 && gone && stick_now && !usb_storage_move(stick_now, 1000, 1, 1)); }
    huge = 1; silent_mode = 1; replug(DISK); s = stick_now; assert(s && s->blocks == 0x180000000ull && !s->protected_ && !sensed);
    assert(!usb_storage_move(s, 0x100000000ull, 16, 0) && !usb_storage_move(s, 0xfffffffeull, 1, 1) && !usb_storage_move(s, 0xfffffff8ull, 16, 1));
    huge = silent_mode = 0; wprot = 1; replug(DISK); assert(stick_now && stick_now->protected_); wprot = 0;
    { const int had = sticks; not_ready = 100; replug(DISK); assert(sticks == had && !stick_now); not_ready = 0; sensed = 0; }      /* a reader without a card */
    /* 2026-12-28, the fast lanes for a SuperSpeed disk plugged in while running. Not wanted: nobody is asked anything more, and the dock
     * with the switch on is as before (a hub is not asked). */
    puts("the fast lanes"); quiet = 1;
    d[DOCK].present = 0; d[DOCK].enabled = 0; spin(400); assert(!stick_now && !h.root_port);
    { const int had = sticks; d[FAST].present = 1; spin(400); assert(sticks == had + 1 && stick_now && !bos_asked && !lanes_ups && !h.lanes); pull(); spin(400); assert(!stick_now); }
    h.fast_wanted = 1;
    { const int had = sticks; d[DOCK].present = 1; spin(400); assert(sticks == had + 1 && !bos_asked && !lanes_ups && attached); d[DOCK].present = 0; d[DOCK].enabled = 0; spin(400); assert(!stick_now); }
    /* A SuperSpeed disk, its plug the other way round: found on the USB 2 pins, asked what it can do, the lanes tried one way and then
     * the other, the link on the second root port, and the disk there with a SuperSpeed disk's endpoints (the model checks them). */
    { const int had = sticks; cable_way = 1; d[FAST].present = 1; spin(600);
      assert(sticks == had + 1 && stick_now && bos_asked == 1 && lanes_ups == 2 && !lanes_downs && h.lanes && fast_on_ss && h.fast_links == 1 && h.root_port == 2);
      struct usb_storage *f = stick_now; for (uint32_t n = 0; n < USB_STORAGE_BYTES; n++) f->buffer[n] = (uint8_t)(n * 5 + 1);
      assert(!usb_storage_move(f, 2000, 128, 0) && flash[2000 * 512 + 300] == (uint8_t)(300 * 5 + 1) && !usb_storage_move(f, 2001, 1, 1) && f->buffer[7] == (uint8_t)(519 * 5 + 1)); }
    /* The controller starts anew for another reason (the disk stopped answering): the lanes stay, the disk is found on them again. */
    { const int had = sticks; stick_now->broken = 1; spin(800); assert(sticks == had + 1 && stick_now && lanes_ups == 2 && !lanes_downs && h.lanes && h.root_port == 2); }
    /* In use for a while, then taken out: the lanes go down, and the next device starts on the USB 2 pins. */
    now += 20000000; pull(); spin(400); assert(!stick_now && lanes_downs == 1 && !lanes_on && !h.lanes && !h.fast_lost);
    /* The same disk on a cable without the fast wires: both ways tried once, then it is used where it is, and not asked again. */
    { const int had = sticks; cable_fast = 0; d[FAST].present = 1; spin(600);
      assert(sticks == had + 1 && stick_now && lanes_ups == 4 && lanes_downs == 2 && !h.lanes && !fast_on_ss && h.fast_misses == 1 && h.root_port == 1 && bos_asked == 2);
      spin(2000); assert(lanes_ups == 4 && bos_asked == 2 && stick_now && !usb_storage_move(stick_now, 2000, 1, 1)); }
    /* Out, and in again two seconds later or more: that is a new device, asked again. */
    pull(); spin(400); assert(!stick_now); spin(40);
    { cable_fast = 1; cable_way = 0; d[FAST].present = 1; spin(600); assert(stick_now && lanes_ups == 5 && h.lanes && h.fast_links == 2 && h.root_port == 2); }
    now += 20000000; pull(); spin(400); spin(40); assert(lanes_downs == 3);
    /* A USB 2.1 device that names no SuperSpeed: asked, and that is all. The lanes' PHY that does not come up: both ways, then USB 2. */
    { fast_capable = 0; d[FAST].present = 1; spin(600); assert(stick_now && lanes_ups == 5 && bos_asked == 4 && h.root_port == 1); pull(); spin(400); spin(40); fast_capable = 1; }
    { lanes_fail = 1; d[FAST].present = 1; spin(600); assert(stick_now && lanes_ups == 7 && lanes_downs == 4 && !h.lanes && h.root_port == 1 && h.fast_misses == 2); pull(); spin(400); spin(40); lanes_fail = 0; }
    /* A link that is lost right after it came, three times running: no more of it; the disk is used on the USB 2 pins. */
    /* Lanes that are up with nothing on them (a device taken out before it was found there) do not stay up. */
    { const int downs = lanes_downs; h.lanes = 1; lanes_on = 1; spin(100); assert(!h.lanes && !lanes_on && lanes_downs == downs + 1 && !h.fast_lost); spin(40); }
    for (int n = 0; n < 3; n++) { d[FAST].present = 1; for (int k = 0; k < 600 && !stick_now; k++) spin(1); assert(stick_now && h.lanes && h.fast_wanted); pull(); spin(400); spin(40); assert(h.fast_lost == (uint32_t)n + 1); }
    assert(!h.fast_wanted);
    { const uint32_t ups = lanes_ups; d[FAST].present = 1; spin(600); assert(stick_now && lanes_ups == (int)ups && h.root_port == 1 && !h.lanes); pull(); spin(400); }
    quiet = 0;
    printf("PASS: %u starts, %llu reports, %llu errors; the fast lanes: %u links, %u without one\n", h.starts, (unsigned long long)h.reports, (unsigned long long)h.errors, h.fast_links, h.fast_misses);
}
