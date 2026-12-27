/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_touch.h"
#include <stddef.h>
#include <string.h>

const uint8_t surface_pointer_descriptor[] = {
    0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x09, 0x01, 0xa1, 0x00,                             /* generic desktop, mouse, pointer */
    0x05, 0x09, 0x19, 0x01, 0x29, 0x03, 0x15, 0x00, 0x25, 0x01, 0x95, 0x03, 0x75, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x05, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02,       /* x, y: absolute */
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7f, 0x75, 0x08, 0x95, 0x01, 0x81, 0x06,                 /* wheel */
    0x05, 0x0c, 0x0a, 0x38, 0x02, 0x95, 0x01, 0x81, 0x06, 0xc0, 0xc0};                      /* horizontal wheel */
const uint32_t surface_pointer_descriptor_length = sizeof(surface_pointer_descriptor);

enum { IDLE, RESTING, DRAGGING, SCROLLING, DONE };
enum { RANGE = 32767, SLOP = RANGE / 110, HOLD_US = 650000, SILENT_US = 250000, WHEEL = RANGE / 70 };

int surface_touch_layout_find(const uint8_t *d, uint32_t length, struct surface_touch_layout *out)
{
    struct { uint32_t id, bits; } reports[32];
    uint32_t nReports = 0, page = 0, size = 0, count = 0, report = 0, usages[32], nUsages = 0, lowUsage = 0, highUsage = 0, haveRange = 0;
    int32_t low = 0, high = 0;
    uint32_t depth = 0, screen = 0, finger = 0, contacts = 0;       /* depths of the touchscreen application and of the finger, plus one */
    struct surface_touch_layout best = {0};
    memset(out, 0, sizeof(*out));
    for (uint32_t at = 0; at < length;) {
        const uint8_t head = d[at++];
        const uint32_t n = (head & 3u) == 3u ? 4u : head & 3u;
        if (head == 0xfe || at + n > length) return 0;
        uint32_t v = 0;
        for (uint32_t k = 0; k < n; ++k) v |= (uint32_t)d[at + k] << (8 * k);
        const int32_t sv = n == 1 ? (int8_t)v : n == 2 ? (int16_t)v : (int32_t)v;
        at += n;
        switch (head & 0xfcu) {
        case 0x04: page = v; break;
        case 0x14: low = sv; break;
        case 0x24: high = low >= 0 && sv < 0 ? (int32_t)v : sv; break;
        case 0x74: size = v; break;
        case 0x94: count = v; break;
        case 0x84: report = v; best.numbered = 1; break;
        case 0x08: if (nUsages < 32) usages[nUsages++] = n == 4 ? v : page << 16 | v; break;
        case 0x18: lowUsage = n == 4 ? v : page << 16 | v; haveRange |= 1; break;
        case 0x28: highUsage = n == 4 ? v : page << 16 | v; haveRange |= 2; break;
        case 0xa0: {
            const uint32_t usage = nUsages ? usages[0] : 0;
            ++depth;
            if (v == 1 && usage == 0x000d0004u) screen = depth;
            else if (screen && !finger && usage == 0x000d0022u) { finger = depth; ++contacts; }
            nUsages = haveRange = 0;
            break;
        }
        case 0xc0:
            if (depth == finger) finger = 0;
            if (depth == screen) screen = 0;
            if (depth) --depth;
            nUsages = haveRange = 0;
            break;
        case 0x80: {
            uint32_t r = 0;
            while (r < nReports && reports[r].id != report) ++r;
            if (r == nReports) {
                if (r == 32) return 0;
                reports[nReports++] = (__typeof__(reports[0])){report, 0};
            }
            if (size > 64 || count > 8192 || reports[r].bits + size * count > 65535) return 0;
            if (screen && !(v & 1u) && size && size <= 32)
                for (uint32_t k = 0; k < count && k < 64; ++k) {
                    uint32_t usage = 0;
                    if (haveRange == 3 && lowUsage + k <= highUsage) usage = lowUsage + k;
                    else if (nUsages) usage = usages[k < nUsages ? k : nUsages - 1];
                    const struct surface_field f = {(uint16_t)(reports[r].bits + k * size), (uint8_t)size, 1, low, high};
                    if (usage == 0x000d0054u && !best.count.present) { best.count = f; continue; }
                    if (!finger || !contacts || contacts > SURFACE_TOUCH_CONTACTS) continue;
                    const uint32_t c = contacts - 1;
                    if (c && best.report != report) continue;                  /* all contacts of one report */
                    if (!c) best.report = report;
                    if (usage == 0x000d0042u && !best.tip[c].present) best.tip[c] = f;
                    else if (usage == 0x000d0051u && !best.id[c].present) best.id[c] = f;
                    else if (usage == 0x00010030u && !best.x[c].present) best.x[c] = f;
                    else if (usage == 0x00010031u && !best.y[c].present) best.y[c] = f;
                }
            reports[r].bits += size * count;
            nUsages = haveRange = 0;
            break;
        }
        case 0x90: case 0xb0: nUsages = haveRange = 0; break;
        default: break;
        }
    }
    while (best.contacts < SURFACE_TOUCH_CONTACTS && best.tip[best.contacts].present && best.x[best.contacts].present && best.y[best.contacts].present &&
           best.x[best.contacts].high > best.x[best.contacts].low && best.y[best.contacts].high > best.y[best.contacts].low) ++best.contacts;
    for (uint32_t r = 0; r < nReports; ++r) if (reports[r].id == best.report) best.bits = reports[r].bits;
    if (!best.contacts || !best.bits) return 0;
    *out = best;
    return 1;
}

static uint32_t field(const uint8_t *b, const struct surface_field *f)
{
    uint64_t v = 0;
    const uint32_t first = f->bit / 8u, last = (f->bit + f->bits - 1u) / 8u;
    for (uint32_t k = first; k <= last; ++k) v |= (uint64_t)b[k] << (8 * (k - first));
    return (uint32_t)(v >> f->bit % 8u & ((1ull << f->bits) - 1u));
}

static int32_t scaled(uint32_t raw, const struct surface_field *f)
{
    int64_t v = ((int64_t)raw - f->low) * RANGE / ((int64_t)f->high - f->low);
    return (int32_t)(v < 0 ? 0 : v > RANGE ? RANGE : v);
}

static void emit(struct surface_touch *t, uint32_t buttons, int wheel, int pan)
{
    const uint8_t r[SURFACE_POINTER_REPORT] = {(uint8_t)buttons, (uint8_t)t->x, (uint8_t)(t->x >> 8), (uint8_t)t->y, (uint8_t)(t->y >> 8),
                                               (uint8_t)(int8_t)wheel, (uint8_t)(int8_t)pan};
    t->buttons = buttons;
    t->send(t->ctx, r);
}

static int distance(int32_t a, int32_t b) { return a > b ? a - b : b - a; }

/* One whole frame: `n` fingers down. */
static void frame(struct surface_touch *t, uint32_t n, int32_t x, int32_t y, uint64_t now)
{
    ++t->frames;
    if (!n) {
        if (t->mode == RESTING) {                           /* a tap */
            emit(t, 1, 0, 0);
            emit(t, 0, 0, 0);
        } else if (t->buttons) emit(t, 0, 0, 0);
        t->mode = IDLE;
        t->fingers = 0;
        return;
    }
    if (t->mode == IDLE) {
        t->x = t->startX = t->scrollX = x;
        t->y = t->startY = t->scrollY = y;
        t->since = now;
        t->mode = n > 1 ? SCROLLING : RESTING;
        emit(t, 0, 0, 0);                                   /* the pointer goes there first */
    } else if (t->mode == RESTING && n > 1) {
        t->mode = SCROLLING;
        t->scrollX = x;
        t->scrollY = y;
    } else if (t->mode == RESTING && (distance(x, t->startX) > SLOP || distance(y, t->startY) > SLOP)) {
        emit(t, 1, 0, 0);                                   /* where the finger came down, then along with it */
        t->mode = DRAGGING;
        t->x = x;
        t->y = y;
        emit(t, 1, 0, 0);
    } else if (t->mode == DRAGGING && n == 1 && (x != t->x || y != t->y)) {
        t->x = x;
        t->y = y;
        emit(t, 1, 0, 0);
    } else if (t->mode == SCROLLING && n > 1) {
        if (t->fingers != n) {                              /* another finger moves the middle, not the page */
            t->scrollX = x;
            t->scrollY = y;
        }
        int down = (y - t->scrollY) / WHEEL, right = (x - t->scrollX) / WHEEL;
        if (down > 127) down = 127;
        if (down < -127) down = -127;
        if (right > 127) right = 127;
        if (right < -127) right = -127;
        if (down || right) {
            t->scrollY += down * WHEEL;
            t->scrollX += right * WHEEL;
            emit(t, 0, -down, right);                       /* the page goes with the fingers under macOS's natural scrolling */
        }
    }
    t->fingers = n;
}

void surface_touch_report(struct surface_touch *t, const uint8_t *report, uint32_t length, uint64_t now)
{
    const struct surface_touch_layout *l = &t->layout;
    if (l->numbered) {
        if (!length || report[0] != l->report) {
            ++t->ignored;
            return;
        }
        ++report;
        --length;
    }
    if (length * 8u < l->bits) {
        ++t->ignored;
        return;
    }
    /* A frame of more fingers than one report holds comes in several; only the first says how many, the others say 0. */
    const uint32_t said = l->count.present ? field(report, &l->count) : l->contacts;
    if (said || !t->left) {
        t->left = said;
        t->gathered = 0;
    }
    uint32_t here = t->left < l->contacts ? t->left : l->contacts;
    if (!l->count.present) here = l->contacts;
    for (uint32_t c = 0; c < here; ++c)
        if (field(report, &l->tip[c]) && t->gathered < SURFACE_TOUCH_CONTACTS) {
            int32_t x = scaled(field(report, &l->x[c]), &l->x[c]), y = scaled(field(report, &l->y[c]), &l->y[c]);
            if (t->map & 1u) { const int32_t was = x; x = y; y = was; }
            if (t->map & 2u) x = RANGE - x;
            if (t->map & 4u) y = RANGE - y;
            /* An upright picture on the lying panel (SurfaceScale.h turned, turnedPoint): the place on the panel as the place in it. */
            if (t->turn) { const int32_t px = x, py = y; x = t->turn == 1 ? RANGE - py : py; y = t->turn == 1 ? px : RANGE - px; }
            t->gatherId[t->gathered] = l->id[c].present ? field(report, &l->id[c]) : c;
            t->gatherX[t->gathered] = x;
            t->gatherY[t->gathered++] = y;
        }
    t->left = l->count.present ? t->left - here : 0;
    t->last = now;
    if (t->left) return;
    int64_t x = 0, y = 0;
    for (uint32_t c = 0; c < t->gathered; ++c) { x += t->gatherX[c]; y += t->gatherY[c]; }
    const uint32_t n = t->gathered;
    if (t->whole && t->whole(t->ctx, n, t->gatherId, t->gatherX, t->gatherY)) {
        if (t->buttons) emit(t, 0, 0, 0);                   /* the pointer was held when the taker came: let go, no click */
        t->mode = IDLE;
        t->fingers = 0;
        t->taken = n + 1;
        ++t->frames;
        return;
    }
    t->taken = 0;
    frame(t, n, n ? (int32_t)(x / n) : 0, n ? (int32_t)(y / n) : 0, now);
}

void surface_touch_tick(struct surface_touch *t, uint64_t now)
{
    if (t->taken > 1 && now - t->last > SILENT_US) {        /* fingers down with the taker and the device fell silent: they are up */
        t->left = 0;
        t->taken = t->whole && t->whole(t->ctx, 0, t->gatherId, t->gatherX, t->gatherY) ? 1 : 0;
    }
    if (t->mode == IDLE) return;
    if (now - t->last > SILENT_US && t->mode != RESTING) {
        t->left = 0;
        frame(t, 0, 0, 0, now);
    } else if (t->mode == RESTING && now - t->since > HOLD_US) {
        t->mode = DONE;                                     /* nothing more until the finger leaves */
        emit(t, 2, 0, 0);
        emit(t, 0, 0, 0);
    }
}
