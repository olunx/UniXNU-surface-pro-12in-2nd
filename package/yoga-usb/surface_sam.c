/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_sam.h"
#include <string.h>

/* A message: AA 55, a frame {type, length (2), sequence}, the frame's CRC, the payload, the payload's CRC. */
enum { DATA_SEQ = 0x80, DATA_NSQ = 0x00, ACK = 0x40, NAK = 0x04, COMMAND = 0x80, OVERHEAD = 10, HEAD = 8 };
enum { TC_SAM = 0x01, TC_BAT = 0x02, TC_KIP = 0x0e, TC_HID = 0x15, TC_REG = 0x21, SAM_TARGET = 1, KIP_TARGET = 2, EVENTS = 38 };
enum { HID_INPUT = 0, HID_OUTPUT = 1, HID_GET_FEATURE = 2, HID_SET_FEATURE = 3, HID_DESCRIPTOR = 4, KIP_CONNECTION = 0x2c };

static uint16_t le16(const uint8_t *b) { return (uint16_t)(b[0] | b[1] << 8); }
static uint32_t le32(const uint8_t *b) { return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static void put16(uint8_t *b, uint32_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *b, uint32_t v) { put16(b, v); put16(b + 2, v >> 16); }
static uint64_t now(struct sam *s) { return s->io.now_us(s->io.ctx); }
static void say(struct sam *s, const char *what, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { if (s->io.log) s->io.log(s->io.ctx, what, a, b, c, d); }

uint16_t sam_crc(const uint8_t *bytes, uint32_t length)
{
    uint16_t crc = 0xffff;
    while (length--) {
        crc ^= (uint16_t)(*bytes++ << 8);
        for (unsigned n = 0; n < 8; ++n) crc = (uint16_t)(crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1);
    }
    return crc;
}

static uint32_t frame(uint8_t *out, uint8_t type, uint8_t seq, const uint8_t *payload, uint32_t length)
{
    out[0] = 0xaa;
    out[1] = 0x55;
    out[2] = type;
    put16(out + 3, length);
    out[5] = seq;
    put16(out + 6, sam_crc(out + 2, 4));
    if (length) memcpy(out + 8, payload, length);
    put16(out + 8 + length, sam_crc(out + 8, length));
    return length + OVERHEAD;
}

static void control(struct sam *s, uint8_t type, uint8_t seq)
{
    uint8_t out[OVERHEAD];
    (void)s->io.send(s->io.ctx, out, frame(out, type, seq, NULL, 0));
}

void sam_init(struct sam *s, const struct sam_io *io)
{
    memset(s, 0, sizeof(*s));
    s->io = *io;
    s->request = EVENTS + 1;
}

static struct sam_device *device(struct sam *s, uint8_t target, uint8_t instance)
{
    for (unsigned n = 0; n < SAM_DEVICES; ++n)
        if (s->device[n].client && s->device[n].target == target && s->device[n].instance == instance) return &s->device[n];
    return NULL;
}

static void command(struct sam *s, const uint8_t *b, uint32_t length)
{
    if (length < HEAD || b[0] != COMMAND) {
        ++s->count.unknown;
        return;
    }
    const uint8_t category = b[1], source = b[3], instance = b[4], number = b[7];
    const uint16_t request = le16(b + 5);
    const uint8_t *data = b + HEAD;
    length -= HEAD;
    if (request >= 1 && request <= EVENTS) {
        ++s->count.events;
        if (category == TC_HID && number == HID_INPUT) {
            struct sam_device *d = device(s, source, instance);
            if (d && length) {
                ++d->reports;
                s->io.input(s->io.ctx, d->client, data, length);
            }
        } else if (category == TC_KIP && number == KIP_CONNECTION && length) {
            s->cover = data[0] ? 2 : 1;
            s->scan = 1;
            s->tries = 0;
            s->scan_at = now(s) + 300000;                   /* a new cover needs a moment before it answers */
        } else if (category == TC_BAT) s->battery_at = 0;
        return;
    }
    if (s->pending.waiting_answer && request == s->pending.request && !s->pending.answered) {
        s->pending.length = length > SAM_PAYLOAD ? SAM_PAYLOAD : length;
        memcpy(s->pending.bytes, data, s->pending.length);
        s->pending.answered = 1;
        return;
    }
    ++s->count.unknown;
}

/* One message at the start of the buffer. Returns the bytes used up, 0 when more must arrive. */
static uint32_t message(struct sam *s)
{
    uint8_t *b = s->in;
    if (s->have < 2) return 0;
    if (b[0] != 0xaa || b[1] != 0x55) {
        uint32_t at = 1;
        while (at + 1 < s->have && !(b[at] == 0xaa && b[at + 1] == 0x55)) ++at;
        if (at + 1 == s->have && b[at] != 0xaa) ++at;
        return at;
    }
    if (s->have < 8) return 0;
    const uint32_t length = le16(b + 3);
    if (sam_crc(b + 2, 4) != le16(b + 6) || length > sizeof(s->in) - OVERHEAD) {
        ++s->count.bad;
        control(s, NAK, 0);
        return 2;
    }
    if (s->have < length + OVERHEAD) return 0;
    if (sam_crc(b + 8, length) != le16(b + 8 + length)) {
        ++s->count.bad;
        control(s, NAK, 0);
        return length + OVERHEAD;
    }
    ++s->count.frames;
    const uint8_t type = b[2], seq = b[5];
    if (type == ACK) {
        if (s->pending.waiting_ack && s->pending.seq == seq) s->pending.acked = 1;
    } else if (type == NAK) {
        if (s->pending.waiting_ack) s->pending.refused = 1;
    } else if (type == DATA_SEQ || type == DATA_NSQ) {
        unsigned known = 0;
        if (type == DATA_SEQ) {
            control(s, ACK, seq);
            for (unsigned n = 0; n < s->seen_count; ++n) known |= s->seen[n] == seq;
            if (!known) {
                s->seen[s->seen_at++ & 7] = seq;
                if (s->seen_count < 8) ++s->seen_count;
            }
        }
        if (known) ++s->count.repeated;                     /* sent again because the acknowledgement was lost */
        else command(s, b + 8, length);
    } else ++s->count.unknown;
    return length + OVERHEAD;
}

uint32_t sam_listen(struct sam_listen *l, const uint8_t *bytes, uint32_t length)
{
    l->bytes += length;
    for (uint32_t n = 0; n < length; ++n) {
        const uint8_t b = bytes[n];
        if (l->have == 0 && b != 0xaa) continue;
        if (l->have == 1 && b != 0x55) {
            l->have = b == 0xaa;
            continue;
        }
        l->head[l->have++] = b;
        if (l->have == 8 && (sam_crc(l->head + 2, 4) != le16(l->head + 6) || (l->head[2] != DATA_SEQ && l->head[2] != DATA_NSQ))) l->have = 0;
        if (l->have < sizeof(l->head)) continue;
        l->have = 0;                                        /* the rest of the message is passed over by the search for the next */
        if (l->head[8] != COMMAND) continue;
        if (l->head[9] == TC_HID && l->head[15] == HID_INPUT) ++l->keys;
        else { ++l->others; l->last = l->head[9]; }
    }
    return l->keys;
}

uint32_t sam_service(struct sam *s)
{
    const uint64_t before = s->count.frames;
    for (;;) {
        const uint32_t got = s->io.receive(s->io.ctx, s->in + s->have, (uint32_t)sizeof(s->in) - s->have);
        s->have += got;
        uint32_t used, any = 0;
        while ((used = message(s))) {
            s->have -= used;
            memmove(s->in, s->in + used, s->have);
            any = 1;
        }
        if (!got && !any) break;
    }
    return (uint32_t)(s->count.frames - before);
}

int sam_command(struct sam *s, uint8_t category, uint8_t target, uint8_t instance, uint8_t number, const uint8_t *payload, uint32_t length,
                uint8_t *answer, uint32_t room)
{
    uint8_t body[HEAD + SAM_PAYLOAD], out[HEAD + SAM_PAYLOAD + OVERHEAD];
    if (length > SAM_PAYLOAD) return SAM_TOO_LONG;
    if (++s->request <= EVENTS) s->request = EVENTS + 1;
    body[0] = COMMAND;
    body[1] = category;
    body[2] = target;
    body[3] = 0;                                            /* from the host */
    body[4] = instance;
    put16(body + 5, s->request);
    body[7] = number;
    if (length) memcpy(body + HEAD, payload, length);
    const uint8_t seq = s->seq++;
    const uint32_t bytes = frame(out, DATA_SEQ, seq, body, HEAD + length);

    s->pending.waiting_ack = 1;
    s->pending.acked = 0;
    s->pending.seq = seq;
    s->pending.waiting_answer = answer != NULL;
    s->pending.answered = 0;
    s->pending.request = s->request;
    int result = SAM_NO_ACK;
    for (unsigned attempt = 0; attempt < 3 && !s->pending.acked && !s->pending.answered; ++attempt) {
        if (attempt) ++s->count.resent;
        s->pending.refused = 0;
        if (s->io.send(s->io.ctx, out, bytes)) {
            result = SAM_LINK;
            continue;
        }
        result = SAM_NO_ACK;
        for (const uint64_t until = now(s) + 300000; now(s) < until;) {
            sam_service(s);
            if (s->pending.acked || s->pending.answered || s->pending.refused) break;
            s->io.sleep_us(s->io.ctx, 500);
        }
    }
    if (s->pending.acked || s->pending.answered) {
        result = SAM_OK;
        if (answer) {
            for (const uint64_t until = now(s) + 3000000; !s->pending.answered && now(s) < until;) {
                sam_service(s);
                if (!s->pending.answered) s->io.sleep_us(s->io.ctx, 500);
            }
            result = SAM_NO_ANSWER;
            if (s->pending.answered) {
                const uint32_t n = s->pending.length < room ? s->pending.length : room;
                memcpy(answer, s->pending.bytes, n);
                result = (int)n;
            }
        }
    }
    s->pending.waiting_ack = s->pending.waiting_answer = 0;
    return result;
}

/* Tell an event registry to send events of a category's instance; the event's number is the category's. */
static int notify(struct sam *s, uint8_t registry, uint8_t target, uint8_t number, uint8_t category, uint8_t instance, uint8_t flags)
{
    uint8_t ask[5] = {category, flags, category, 0, instance}, answer = 0xff;
    const int got = sam_command(s, registry, target, 0, number, ask, sizeof(ask), &answer, 1);
    return got < 0 ? got : got == 1 && !answer ? SAM_OK : SAM_REFUSED;
}

int sam_open(struct sam *s)
{
    uint8_t answer[4] = {0};
    const int got = sam_command(s, TC_SAM, SAM_TARGET, 0, 0x13, NULL, 0, answer, 4);
    if (got < 0) return got;
    s->version = le32(answer);
    const int awake = sam_command(s, TC_SAM, SAM_TARGET, 0, 0x34, NULL, 0, answer, 1);
    const int shown = sam_command(s, TC_SAM, SAM_TARGET, 0, 0x16, NULL, 0, answer + 1, 1);
    const int told = notify(s, TC_SAM, SAM_TARGET, 0x0b, TC_KIP, 0, 1);
    say(s, "awake, display on, cover events, version", (uint32_t)awake << 16 | answer[0], (uint32_t)shown << 16 | answer[1], (uint32_t)told, s->version);
    s->scan = 1;
    s->scan_at = 0;
    return SAM_OK;
}

/* Linux's ssam_ctrl_notif_display_off and _on: with the display off the controller holds its events back and raises its wake line
 * while one waits; told that the display is on, it sends them. */
int sam_display(struct sam *s, int on)
{
    uint8_t answer = 0xff;
    const int got = sam_command(s, TC_SAM, SAM_TARGET, 0, on ? 0x16 : 0x15, NULL, 0, &answer, 1);
    return got < 0 ? got : got == 1 ? answer : SAM_REFUSED;
}

/* A descriptor in slices: {entry, offset (4), length (4), last, data}. */
static int describe(struct sam *s, uint8_t target, uint8_t instance, uint8_t entry, uint8_t *out, uint32_t length)
{
    uint32_t at = 0;
    for (unsigned turn = 0; at < length && turn < 64; ++turn) {
        uint8_t slice[10 + 0x76] = {entry};
        put32(slice + 1, at);
        put32(slice + 5, 0x76);
        const int got = sam_command(s, TC_HID, target, instance, HID_DESCRIPTOR, slice, 10, slice, sizeof(slice));
        if (got < 0) return got;
        if (got < 10) return SAM_REFUSED;
        const uint32_t offset = le32(slice + 1);
        uint32_t n = le32(slice + 5);
        if (offset != at || n > 0x76 || n > (uint32_t)got - 10 || !n) return SAM_REFUSED;
        if (n > length - at) n = length - at;
        memcpy(out + at, slice + 10, n);
        at += n;
        if (slice[9]) break;
    }
    return at == length ? SAM_OK : SAM_REFUSED;
}

static void leave(struct sam *s)
{
    for (unsigned n = 0; n < SAM_DEVICES; ++n)
        if (s->device[n].client) {
            s->io.detach(s->io.ctx, s->device[n].client);
            s->device[n].client = NULL;
        }
}

static unsigned find(struct sam *s, uint8_t target, uint8_t instance)
{
    if (device(s, target, instance)) return 1;
    uint8_t hid[9] = {0}, attributes[32] = {0};
    int got = describe(s, target, instance, 0, hid, sizeof(hid));
    if (got) {
        say(s, "no device: target, instance, error", target, instance, (uint32_t)-got, 0);
        return 0;
    }
    const uint32_t length = le16(hid + 7);
    if (hid[0] != 9 || hid[1] != 0x21 || hid[5] != 1 || hid[6] != 0x22 || !length || length > SAM_DESCRIPTOR) {
        say(s, "odd HID descriptor: target, instance, length", target, instance, length, 0);
        return 0;
    }
    got = describe(s, target, instance, 2, attributes, sizeof(attributes));
    if (!got) got = describe(s, target, instance, 1, s->descriptor, length);
    if (got) {
        say(s, "descriptor not read: target, instance, error", target, instance, (uint32_t)-got, 0);
        return 0;
    }
    struct sam_device *slot = NULL;
    for (unsigned n = 0; n < SAM_DEVICES && !slot; ++n)
        if (!s->device[n].client) slot = &s->device[n];
    if (!slot) return 0;
    slot->target = target;
    slot->instance = instance;
    slot->vendor = le16(attributes + 4);
    slot->product = le16(attributes + 6);
    slot->reports = 0;
    slot->client = s->io.attach(s->io.ctx, instance, slot->vendor, slot->product, s->descriptor, length);
    if (!slot->client) return 0;
    const int told = notify(s, TC_REG, target, 0x01, TC_HID, instance, 0);
    say(s, "device: instance, vendor:product, descriptor bytes, events", instance, (uint32_t)slot->vendor << 16 | slot->product, length, (uint32_t)told);
    return 1;
}

static void battery(struct sam *s)
{
    uint8_t b[119] = {0};
    struct sam_battery v = {0};
    int got = sam_command(s, TC_BAT, SAM_TARGET, 1, 0x01, NULL, 0, b, 4);
    if (got == 4) {
        v.present = le32(b) >> 4 & 1u;
        if (v.present && !s->battery.full) {
            got = sam_command(s, TC_BAT, SAM_TARGET, 1, 0x02, NULL, 0, b, sizeof(b));     /* as ACPI _BIX, after one byte of revision */
            if (got == (int)sizeof(b)) {
                v.unit = le32(b + 1);
                v.design = le32(b + 5);
                v.full = le32(b + 9);
                v.cycles = le32(b + 29);
            }
        } else {
            v.unit = s->battery.unit;
            v.design = s->battery.design;
            v.full = s->battery.full;
            v.cycles = s->battery.cycles;
        }
        if (v.present && sam_command(s, TC_BAT, SAM_TARGET, 1, 0x03, NULL, 0, b, 16) == 16) {
            v.state = le32(b);
            v.rate = le32(b + 4);
            v.remaining = le32(b + 8);
            v.voltage = le32(b + 12);
            v.fresh = 1;
        }
        if (sam_command(s, TC_BAT, SAM_TARGET, 1, 0x0d, NULL, 0, b, 4) == 4) v.external = le32(b) != 0;
    }
    s->battery = v;
}

uint32_t sam_run(struct sam *s)
{
    static const uint8_t covers[] = {1, 3};                 /* keyboard, touchpad: Linux's ssam:01:15:02:01 and :03 */
    const uint32_t frames = sam_service(s);
    const uint64_t t = now(s);
    if (s->scan && t >= s->scan_at) {
        uint8_t on = 0;
        s->scan = 0;
        const int got = sam_command(s, TC_KIP, SAM_TARGET, 0, KIP_CONNECTION, NULL, 0, &on, 1);
        if (got == 1) s->cover = on ? 2 : 1;
        if (s->cover == 1) leave(s);
        else {
            unsigned found = 0;
            for (unsigned n = 0; n < sizeof(covers); ++n) found += find(s, KIP_TARGET, covers[n]);
            if (found < sizeof(covers) && ++s->tries < 5) {
                s->scan = 1;
                s->scan_at = now(s) + 1000000;
            }
        }
        say(s, "cover: state, answer, tries", s->cover, (uint32_t)got, s->tries, 0);
    }
    if (t >= s->battery_at) {
        battery(s);
        s->battery_at = now(s) + 30000000;
    }
    return frames ? 500 : 2000;
}

int sam_set_report(struct sam *s, void *client, uint32_t type, const uint8_t *bytes, uint32_t length)
{
    for (unsigned n = 0; n < SAM_DEVICES; ++n)
        if (client && s->device[n].client == client)
            return sam_command(s, TC_HID, s->device[n].target, s->device[n].instance, type == 3 ? HID_SET_FEATURE : HID_OUTPUT, bytes, length, NULL, 0);
    return SAM_REFUSED;
}

int sam_get_feature(struct sam *s, uint32_t instance, uint8_t id, uint8_t *bytes, uint32_t room)
{
    return sam_command(s, TC_HID, KIP_TARGET, (uint8_t)instance, HID_GET_FEATURE, &id, 1, bytes, room);
}

int sam_set_feature(struct sam *s, uint32_t instance, const uint8_t *bytes, uint32_t length)
{
    return sam_command(s, TC_HID, KIP_TARGET, (uint8_t)instance, HID_SET_FEATURE, bytes, length, NULL, 0);
}
