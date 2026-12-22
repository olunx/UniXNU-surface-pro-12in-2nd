// SPDX-License-Identifier: BSD-2-Clause-Patent
// The keyboard cover's touchpad. Its own descriptor says it is a Precision Touchpad: it is switched from the mouse it plays by default to reports of all
// fingers (package/snap-touchpad/hid-ptp.c), and these go to the system as the frames of one of Apple's touchpads (hid-mt2.c), so that Apple's own
// driver makes the pointer, the scrolling and the gestures of them. Until somebody reads those frames, and if nobody ever does, a plain mouse with
// a wheel is fed from the same fingers, so that the pointer never depends on it. surface-trackpad=0: as before, the touchpad as the mouse it plays;
// 2: only the plain mouse with the wheel. No position is logged. The code in package/snap-touchpad is Snapintosh's (MIT), as changed for this
// system by Snapdragon-Hackintosh.
#include "SurfaceInput.h"
#include "SurfaceSwitch.h"
#include "../snap-touchpad/hid-mt2.h"
#include "../snap-touchpad/hid-ptp.h"
#include <IOKit/IOLib.h>
#include <string.h>

namespace {
// Three buttons, x and y (16 bits, relative), wheel and sideways wheel (8 bits, relative).
constexpr uint8_t kMouse[] = {0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x03,
    0x81, 0x02, 0x75, 0x05, 0x95, 0x01, 0x81, 0x03, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x16, 0x01, 0x80, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0x05, 0x0c, 0x0a, 0x38, 0x02, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0};
constexpr uint32_t kMouseBytes = 7;
constexpr int32_t kNotch = 40;                              // of 400 units an inch: a tenth of an inch of two fingers is one step of the wheel

struct Pad {
    struct hid_ptp_layout layout;
    hid_ptp_engine engine;
    hid_mt2 frames;
    hid_ptp_setup setup;
    void *apple, *mouse;
    bool handed, pressed;
    uint32_t held, clicks;                                  // the mouse button the press stands for; surface-padclick                                   // Apple's driver has a reader: the mouse is silent; the pad's button is down
    uint32_t stack, buttons, kicks, sent, refused, mouseReports, presses;
    int32_t restX, restY, restV, restH;                     // 16.16
    uint64_t looked, kicked, lastKey, now;
    uint8_t out[HID_MT2_MAX_REPORT];
    const surface_trackpad_io *io;                          // for setting the pad up again after a sleep
    uint32_t wakes;
};
Pad *gPad;
volatile uint32_t gWoke;                                    // the system came back from sleep; taken by the cover's thread

int32_t whole(int32_t &rest, int32_t delta, int32_t unit, int32_t limit)
{
    int64_t v = int64_t(rest) + delta;
    int64_t n = v / (int64_t(unit) << 16);
    if (n > limit) n = limit;
    if (n < -limit) n = -limit;
    v -= n * (int64_t(unit) << 16);
    rest = v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : static_cast<int32_t>(v);
    return static_cast<int32_t>(n);
}
void mouse(int32_t x, int32_t y, int32_t v, int32_t h)
{
    Pad &p = *gPad;
    if (!p.mouse) return;
    const uint8_t r[kMouseBytes] = {static_cast<uint8_t>(p.buttons), static_cast<uint8_t>(x), static_cast<uint8_t>(x >> 8), static_cast<uint8_t>(y), static_cast<uint8_t>(y >> 8),
                                    static_cast<uint8_t>(v), static_cast<uint8_t>(h)};
    ++p.mouseReports;
    (void)surface_hid_report(p.mouse, r, sizeof(r));
}
void moved(void *, int32_t dx, int32_t dy, uint32_t buttons)
{
    Pad &p = *gPad;
    if (p.handed) return;
    const bool pressed = buttons != p.buttons;
    p.buttons = buttons;
    const int32_t x = whole(p.restX, dx, 1, 32767), y = whole(p.restY, dy, 1, 32767);
    if (x || y || pressed) mouse(x, y, 0, 0);
}
void scrolled(void *, int32_t vertical, int32_t horizontal, uint32_t)
{
    Pad &p = *gPad;
    if (p.handed) return;
    const int32_t v = whole(p.restV, vertical, kNotch, 127), h = whole(p.restH, horizontal, kNotch, 127);
    if (v || h) mouse(0, 0, v, h);
}
void give(uint32_t length)
{
    Pad &p = *gPad;
    if (!length || !p.apple) return;
    if (surface_hid_report(p.apple, p.out, length)) ++p.sent;
    else ++p.refused;
}
void fingers(void *, const hid_ptp_contact *c, uint32_t n, uint32_t buttons, uint32_t scan, int timed)
{
    Pad &p = *gPad;
    if (buttons && !p.pressed) {                        // what the pad itself reports of its button, whoever reads it
        ++p.presses;
        unsigned down = 0;
        for (uint32_t k = 0; k < n; ++k) down += c[k].tip != 0;
        p.held = p.layout.buttons >= 2 ? buttons & 3u : down >= 2 ? 2u : 1u;     // one button under the pad: two fingers on it make it the secondary one
    }
    p.pressed = buttons != 0;
    if (!p.pressed) p.held = 0;
    // Boots 16 of 2026-12-22 (5 presses reported by the pad) and 9: Apple's driver did nothing with the press, neither as the frame's flag
    // nor as the header's button, while taps (made by the system from the contacts) worked. surface-padclick=2, the default: while
    // Apple's driver reads, the press goes out as a button of the plain mouse (which clicked in round 40) and the frames carry none.
    if (p.handed && p.clicks == 2) {
        if (p.held != p.buttons) { p.buttons = p.held; mouse(0, 0, 0, 0); }
        buttons = 0;
    }
    if (p.apple) give(hid_mt2_frame(&p.frames, c, n, buttons, scan, timed, p.now, p.out, sizeof(p.out)));
}
constexpr hid_ptp_sink kSink = {nullptr, moved, scrolled, fingers};
}  // namespace

extern "C" void *surface_trackpad_open(const surface_trackpad_io *io, const uint8_t *descriptor, uint32_t length)
{
    const unsigned wanted = surfaceSwitch("trackpad", 1);
    if (wanted != 1 && wanted != 2) return nullptr;
    if (gPad) surface_trackpad_close();
    auto *p = static_cast<Pad *>(IOMallocZero(sizeof(Pad)));
    auto *scratch = static_cast<uint8_t *>(IOMallocZero(1024));
    int found = -1, on = -1, drawn = -1;
    if (p && scratch) {
        found = hid_ptp_layout(descriptor, length, &p->layout);
        if (found == HID_PTP_OK) {
            const hid_ptp_io link = {io->ctx, io->get, io->set};
            on = hid_ptp_enable(&p->layout, &link, scratch, 1024, &p->setup);
            drawn = hid_mt2_init(&p->frames, &p->layout);
            p->clicks = surfaceSwitch("padclick", 2);                       // 0: the press only in the frame, as before round 45; 1: also the header's button
            p->frames.header_click = p->clicks == 1;
        }
    }
    if (scratch) IOFree(scratch, 1024);
    if (p) {
        const struct hid_ptp_layout &l = p->layout;
        IOLog("Surface trackpad: descriptor: %s; report %u, %u bytes, %u fingers, buttons %u, %u x %u mm; all fingers: %s (mode %u then %u, contacts %u, asked %u); frames: %s\n",
              found < 0 ? "no memory" : hid_ptp_layout_name(found), l.report_id, l.report_bytes, l.fingers, l.buttons, l.width_um / 1000, l.height_um / 1000,
              on < 0 ? "not tried" : hid_ptp_enable_name(on), p->setup.mode_before, p->setup.mode_after, p->setup.max_contacts, p->setup.requests,
              drawn < 0 ? "not tried" : hid_mt2_init_name(drawn));
    }
    if (on != HID_PTP_ENABLED && on != HID_PTP_ENABLED_UNVERIFIED) {
        if (p) IOFree(p, sizeof(Pad));
        return nullptr;
    }
    hid_ptp_engine_init(&p->engine, &p->layout);
    p->io = io;
    gPad = p;
    p->mouse = surface_hid_publish("Surface Touchpad (plain)", 0x045e, 0x7001, 0x20000050u, kMouse, sizeof(kMouse), kMouseBytes, nullptr, p);
    if (wanted == 1 && drawn == HID_MT2_OK) p->apple = surface_trackpad_publish(&p->frames, 0x20000030u);
    if (!p->mouse && !p->apple) {
        gPad = nullptr;
        IOFree(p, sizeof(Pad));
        return nullptr;
    }
    return p;
}

extern "C" bool surface_trackpad_is(const void *client) { return client && client == gPad; }

extern "C" void surface_trackpad_input(const uint8_t *report, uint32_t length, uint64_t now)
{
    if (!gPad) return;
    gPad->now = now;
    (void)hid_ptp_engine_report(&gPad->engine, report, length, now, gPad->lastKey, &kSink);
}

extern "C" void surface_trackpad_key(uint64_t now) { if (gPad) gPad->lastKey = now; }

// From the sleep driver, on any thread, when the system is back. The work is done on the cover's thread (surface_trackpad_tick).
extern "C" void surface_trackpad_woke(void) { __atomic_store_n(&gWoke, 1u, __ATOMIC_RELEASE); }

extern "C" bool surface_trackpad_tick(uint64_t now)
{
    if (!gPad) return false;
    Pad &p = *gPad;
    p.now = now;
    // After a sleep the pointer stood still until the pad was pressed (the owner, 2026-12-22, boot 32). What is done at the start is done
    // again: the pad is asked to report all fingers (it may have gone back to reporting as a mouse), what the mouse or a press held is
    // let go, the look at the system's side is taken at once, and Apple's driver gets an empty frame to go on from. The line says what
    // mode the pad was in, which tells whether it had fallen back.
    if (__atomic_exchange_n(&gWoke, 0u, __ATOMIC_ACQ_REL) && p.io) {
        hid_ptp_setup again = {};
        int on = -1;
        if (auto *scratch = static_cast<uint8_t *>(IOMallocZero(1024))) {
            const hid_ptp_io link = {p.io->ctx, p.io->get, p.io->set};
            on = hid_ptp_enable(&p.layout, &link, scratch, 1024, &again);
            IOFree(scratch, 1024);
        }
        hid_ptp_engine_reset(&p.engine, now, &kSink);
        if (p.buttons) { p.buttons = 0; mouse(0, 0, 0, 0); }
        p.looked = 0;
        ++p.wakes;
        if (p.apple && !hid_mt2_busy(&p.frames)) give(hid_mt2_empty(&p.frames, now, p.out, sizeof(p.out)));
        IOLog("Surface trackpad: after wake %u: all fingers: %s (mode %u then %u, asked %u)\n", p.wakes, on < 0 ? "not tried" : hid_ptp_enable_name(on), again.mode_before,
              again.mode_after, again.requests);
    }
    hid_ptp_engine_tick(&p.engine, now, &kSink);
    if (p.apple) {
        if (hid_mt2_busy(&p.frames)) give(hid_mt2_tick(&p.frames, now, p.out, sizeof(p.out)));
        if (now >= p.looked) {
            const uint32_t stack = surface_trackpad_stack(p.apple);
            const bool reader = stack & 16u;
            p.looked = now + (reader ? 1000000 : 250000);
            if (stack != p.stack) {
                p.stack = stack;
                IOLog("Surface trackpad: the system: interface %u, Apple's driver %u, another %u, its device %u, a reader %u\n", stack & 1u, stack >> 1 & 1u, stack >> 2 & 1u, stack >> 3 & 1u,
                      stack >> 4 & 1u);
            }
            if (reader != p.handed) {
                if (reader) hid_ptp_engine_reset(&p.engine, now, &kSink);           // the mouse lets go of what it holds
                else if (p.buttons) { p.buttons = 0; mouse(0, 0, 0, 0); }           // and so does a press passed on for Apple's driver
                p.handed = reader;
            }
            /* The driver builds its device with the first frame; an empty one spares the first touch for that. */
            if (stack & 2u && !(stack & 8u) && !hid_mt2_busy(&p.frames) && p.kicks < 10 && now >= p.kicked) {
                p.kicked = now + 1000000;
                ++p.kicks;
                give(hid_mt2_empty(&p.frames, now, p.out, sizeof(p.out)));
            }
        }
    }
    return hid_ptp_engine_busy(&p.engine) || (p.apple && hid_mt2_busy(&p.frames));
}

extern "C" void surface_trackpad_close(void)
{
    Pad *p = gPad;
    if (!p) return;
    gPad = nullptr;
    if (p->apple) surface_hid_withdraw(p->apple);
    if (p->mouse) surface_hid_withdraw(p->mouse);
    IOFree(p, sizeof(Pad));
}

extern "C" void surface_trackpad_report(void)
{
    if (!gPad) return;
    const Pad &p = *gPad;
    IOLog("Surface trackpad: reports=%u frames=%u bad=%u most fingers=%u sent=%u refused=%u kicks=%u mouse=%u handed=%u stack=%x scrolls=%u presses=%u click form=%u\n", p.engine.stats.reports, p.engine.stats.frames,
          p.engine.stats.bad_length, p.engine.stats.max_fingers, p.sent, p.refused, p.kicks, p.mouseReports, unsigned(p.handed), p.stack, p.engine.stats.scrolls, p.presses, p.clicks);
}
