// SPDX-License-Identifier: BSD-2-Clause-Patent
// The cover's touchpad (SurfaceTrackpad.cpp with package/snap-touchpad) with a model of the pad and of the system's HID family; tests/surface-trackpad.sh.
#include "SurfaceInput.h"
#include "hid-mt2.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

static const char *boot = "";
static std::vector<uint8_t> pad;                            // a Precision Touchpad's descriptor
static uint8_t mode, refuse, silent, noApple;
static uint32_t stack, live, apples, mice, wheel, sideways, buttons;
static int32_t movedX, movedY, turned;
static uint8_t last[HID_MT2_MAX_REPORT];
static uint32_t lastLength;
static int appleClient, mouseClient;

extern "C" {
void IOLog(const char *f, ...) { if (!getenv("PAD_LOG")) return; va_list a; va_start(a, f); vfprintf(stderr, f, a); va_end(a); }
void *IOMallocZero(size_t n) { ++live; return calloc(1, n); }
void IOFree(void *p, size_t) { --live; free(p); }
bool PE_parse_boot_argn(const char *name, void *value, int) { const char *s = strstr(boot, name); if (!s || s[strlen(name)] != '=') return false; *static_cast<unsigned *>(value) = unsigned(atoi(s + strlen(name) + 1)); return true; }
bool PE_parse_boot_arg_str(const char *, char *, int) { return false; }
void *surface_hid_publish(const char *, uint32_t, uint32_t, uint32_t, const uint8_t *, uint32_t, uint32_t longest, surface_hid_output_t, void *) { assert(longest == 7); ++live; return &mouseClient; }
void *surface_trackpad_publish(const hid_mt2 *, uint32_t) { if (noApple) return nullptr; ++live; return &appleClient; }
uint32_t surface_trackpad_stack(void *) { return stack; }
void surface_hid_withdraw(void *) { --live; }
bool surface_hid_report(void *c, const uint8_t *b, uint32_t n)
{
    if (c == &appleClient) { ++apples; assert(n <= sizeof(last)); memcpy(last, b, lastLength = n); return true; }
    assert(c == &mouseClient && n == 7);
    ++mice; buttons = b[0];
    movedX += int16_t(b[1] | b[2] << 8); movedY += int16_t(b[3] | b[4] << 8);
    turned += int8_t(b[5]); wheel += b[5] != 0; sideways += b[6] != 0;
    return true;
}
}
static void add(std::initializer_list<int> l) { for (int v : l) pad.push_back(uint8_t(v)); }
// Report 4: five fingers of 5 bytes, scan time, count, button. 100 x 60 mm, 0..2000 by 0..1200. Features: 2 contacts, 3 mode, 5 switches, 8 blob.
static void describe()
{
    add({0x05, 0x0d, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x04});
    for (int n = 0; n < 5; ++n)
        add({0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02, 0x09, 0x47, 0x09, 0x42, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 2, 0x81, 2, 0x95, 2, 0x81, 3, 0x09, 0x51, 0x25, 5, 0x75, 4, 0x95, 1, 0x81, 2,
             0x05, 1, 0x09, 0x30, 0x55, 0x0e, 0x65, 0x11, 0x26, 0xd0, 0x07, 0x35, 0, 0x46, 0xe8, 0x03, 0x75, 0x10, 0x95, 1, 0x81, 2, 0x09, 0x31, 0x46, 0x58, 0x02, 0x26, 0xb0, 0x04, 0x81, 2, 0xc0});
    add({0x05, 0x0d, 0x09, 0x56, 0x55, 0x0c, 0x66, 1, 0x10, 0x47, 0xff, 0xff, 0, 0, 0x27, 0xff, 0xff, 0, 0, 0x75, 0x10, 0x95, 1, 0x81, 2, 0x09, 0x54, 0x25, 5, 0x75, 8, 0x81, 2,
         0x05, 9, 0x09, 1, 0x25, 1, 0x75, 1, 0x95, 1, 0x81, 2, 0x95, 7, 0x81, 3,
         0x05, 0x0d, 0x09, 0x55, 0x09, 0x59, 0x25, 0x0f, 0x75, 4, 0x95, 2, 0x85, 2, 0xb1, 2,
         0x06, 0, 0xff, 0x09, 0xc5, 0x26, 0xff, 0, 0x75, 8, 0x96, 0, 1, 0x85, 8, 0xb1, 2, 0xc0,
         0x05, 0x0d, 0x09, 0x0e, 0xa1, 1, 0x85, 3, 0x09, 0x22, 0xa1, 2, 0x09, 0x52, 0x25, 0x0a, 0x75, 8, 0x95, 1, 0xb1, 2, 0xc0,
         0x09, 0x22, 0xa1, 0, 0x85, 5, 0x09, 0x57, 0x09, 0x58, 0x75, 1, 0x95, 2, 0x25, 1, 0xb1, 2, 0x95, 6, 0xb1, 3, 0xc0, 0xc0});
}
static int get(void *, uint8_t id, uint8_t *b, uint32_t room, uint32_t *got)
{
    if (silent) return 1;
    const uint32_t n = id == 8 ? 257 : 2;
    assert(room >= n);
    memset(b, 0, n); b[0] = id;
    if (id == 2) b[1] = 5;
    if (id == 3) b[1] = mode;
    *got = n;
    return 0;
}
static int set(void *, const uint8_t *b, uint32_t n) { assert(n == 2); if (refuse) return 1; if (b[0] == 3) mode = b[1]; else assert(b[0] == 5 && b[1] == 3); return 0; }
static const surface_trackpad_io io = {get, set, nullptr};

struct Finger { int id, x, y, down; };
static uint64_t t = 1000000;
static uint16_t scan;
static void frame(std::initializer_list<Finger> f, int button = 0)
{
    uint8_t r[30] = {4};
    int n = 0;
    for (const Finger &v : f) { uint8_t *p = r + 1 + 5 * n++; p[0] = uint8_t(1 | v.down << 1 | v.id << 4); p[1] = uint8_t(v.x); p[2] = uint8_t(v.x >> 8); p[3] = uint8_t(v.y); p[4] = uint8_t(v.y >> 8); }
    scan += 80; r[26] = uint8_t(scan); r[27] = uint8_t(scan >> 8); r[28] = uint8_t(n); r[29] = uint8_t(button);
    t += 8000;
    surface_trackpad_input(r, sizeof(r), t);
    (void)surface_trackpad_tick(t + 100);
}
static void rest(unsigned ms) { for (unsigned n = 0; n < ms; ++n) { t += 1000; (void)surface_trackpad_tick(t); } }
static void zero() { apples = mice = wheel = sideways = 0; movedX = movedY = turned = 0; }

int main()
{
    describe();
    boot = "surface-trackpad=0";
    assert(!surface_trackpad_open(&io, pad.data(), uint32_t(pad.size())) && !live && !mode);
    boot = "";
    refuse = 1;                                             // stays a mouse: shown as it is
    assert(!surface_trackpad_open(&io, pad.data(), uint32_t(pad.size())) && !live);
    refuse = 0;
    const uint8_t keyboard[] = {5, 1, 9, 6, 0xa1, 1, 0x85, 1, 5, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2, 0xc0};
    assert(!surface_trackpad_open(&io, keyboard, sizeof(keyboard)) && !live);

    void *p = surface_trackpad_open(&io, pad.data(), uint32_t(pad.size()));
    assert(p && surface_trackpad_is(p) && !surface_trackpad_is(nullptr) && mode == 3 && live == 3);
    // Nobody reads the touches yet: the plain mouse moves, scrolls and clicks. Empty frames make Apple's driver build its device.
    stack = 3;
    rest(3000);
    assert(apples >= 2 && apples <= 4 && lastLength >= 12 && last[0] == HID_MT2_REPORT_ID && last[8] == HID_MT2_FRAME_ID && !mice);
    zero();
    for (int n = 0; n < 60; ++n) frame({{0, 400 + 10 * n, 500 + 5 * n, 1}});
    frame({{0, 1000, 800, 0}});
    assert(movedX > 250 && movedY > 100 && movedX > movedY && !wheel && apples >= 60);
    rest(100); zero();
    for (int n = 0; n < 60; ++n) frame({{1, 600, 300 + 8 * n, 1}, {2, 1000, 300 + 8 * n, 1}});
    frame({{1, 600, 780, 0}, {2, 1000, 780, 0}});
    assert(wheel > 5 && turned < 0 && /* the system turns a wheel round (natural scrolling), and with it the fingers */ !movedX && !movedY && !sideways);
    rest(3500); zero();
    frame({{3, 700, 700, 1}}); frame({{3, 700, 700, 1}}, 1);
    rest(60); assert(buttons == 1);
    frame({{3, 700, 700, 1}}); frame({{3, 700, 700, 0}});
    rest(60); assert(buttons == 0);
    // Held when the reader comes: let go; from then on only the frames go out.
    frame({{4, 700, 700, 1}}, 1); rest(20); assert(buttons == 1);
    stack = 31;
    rest(300);
    assert(buttons == 0);
    zero();
    for (int n = 0; n < 60; ++n) frame({{5, 600, 300 + 8 * n, 1}, {6, 1000, 300 + 8 * n, 1}});
    assert(!mice && apples >= 60 && lastLength == HID_MT2_HEADER_BYTES + HID_MT2_FRAME_HEADER + 2 * HID_MT2_CONTACT_BYTES);
    frame({{5, 600, 780, 0}, {6, 1000, 780, 0}});
    rest(3500);
    assert(!mice && lastLength == HID_MT2_HEADER_BYTES + HID_MT2_FRAME_HEADER && !surface_trackpad_tick(t));
    // Back from sleep, the pad a mouse again (the owner's pointer stood still until a press, boot 32): it is set up as at the start and
    // Apple's driver gets a frame to go on from. A pad that does not answer breaks nothing.
    zero(); mode = 0;
    surface_trackpad_woke(); rest(5);
    assert(mode == 3 && apples >= 1 && !mice && buttons == 0 && lastLength == HID_MT2_HEADER_BYTES + HID_MT2_FRAME_HEADER);
    rest(3500); zero();
    surface_trackpad_woke(); silent = 1; rest(5); silent = 0;
    assert(mode == 3 && !mice);
    for (int n = 0; n < 5; ++n) frame({{7, 600 + 9 * n, 500, 1}});
    assert(apples >= 5 && !mice);
    frame({{7, 640, 500, 0}}); rest(3500);
    // The pad is pressed while Apple's driver reads: the plain mouse sends the button and no movement; the frames carry no press.
    zero();
    frame({{8, 700, 700, 1}}); frame({{8, 700, 700, 1}}, 1);
    assert(mice == 1 && buttons == 1 && !movedX && !movedY && last[1] == 0 && !(last[9] & 1) && last[7] == 3);
    for (int n = 0; n < 20; ++n) frame({{8, 700 + 10 * n, 700, 1}}, 1);                    // dragging: the button stays, the fingers go to the frames
    assert(mice == 1 && buttons == 1 && !movedX);
    frame({{8, 900, 700, 1}});
    assert(mice == 2 && buttons == 0);
    frame({{8, 900, 700, 0}}); rest(3500);
    frame({{1, 600, 300, 1}, {2, 1000, 300, 1}}); frame({{1, 600, 300, 1}, {2, 1000, 300, 1}}, 1);                 // two fingers on it: the secondary button
    assert(buttons == 2);
    frame({{1, 600, 300, 1}, {2, 1000, 300, 1}}); assert(buttons == 0);
    frame({{1, 600, 300, 0}, {2, 1000, 300, 0}}); rest(3500);
    // Held when the reader goes: let go.
    frame({{8, 700, 700, 1}}); frame({{8, 700, 700, 1}}, 1); assert(buttons == 1);
    // The reader goes (a crashed WindowServer): the mouse is back.
    stack = 15; rest(1200); assert(buttons == 0); zero();
    for (int n = 0; n < 40; ++n) frame({{7, 400 + 10 * n, 500, 1}});
    assert(movedX > 100);
    const uint8_t other[9] = {1, 0, 3, 3};
    surface_trackpad_input(other, sizeof(other), t);        // the mouse report it sends when it forgot the switch
    // A second cover, then none.
    mode = 0; stack = 0;
    p = surface_trackpad_open(&io, pad.data(), uint32_t(pad.size()));
    assert(p && live == 3 && mode == 3);
    surface_trackpad_report();
    surface_trackpad_close();
    assert(!live && !surface_trackpad_is(p) && !surface_trackpad_tick(t));
    surface_trackpad_input(other, sizeof(other), t);
    silent = 1; noApple = 1;                                // answers no question, takes the switch; Apple's shape refused
    p = surface_trackpad_open(&io, pad.data(), uint32_t(pad.size()));
    assert(p && live == 2);
    zero(); stack = 31;
    for (int n = 0; n < 60; ++n) frame({{1, 600, 300 + 8 * n, 1}, {2, 1000, 300 + 8 * n, 1}});
    assert(wheel && !apples);
    surface_trackpad_close();
    silent = noApple = 0; boot = "surface-trackpad=2";
    p = surface_trackpad_open(&io, pad.data(), uint32_t(pad.size()));
    assert(p && live == 2);
    surface_trackpad_close();
    assert(!live);
    // surface-padclick=0: the press only in the frame, as before round 45; 1: also the header's button. The plain mouse is silent in both.
    for (int form = 0; form < 2; ++form) {
        boot = form ? "surface-padclick=1" : "surface-padclick=0"; stack = 31;
        p = surface_trackpad_open(&io, pad.data(), uint32_t(pad.size()));
        assert(p);
        rest(300); zero();
        frame({{9, 700, 700, 1}}); frame({{9, 700, 700, 1}}, 1);
        assert(last[1] == form && (last[9] & 1) && !mice);
        if (!form) { surface_trackpad_close(); assert(!live); }
    }
    surface_trackpad_report();
    surface_trackpad_close();
    assert(!live);
    puts("surface-trackpad: PASS");
}
