/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_hci.h"

#define VENDOR 0xfc00u
#define SEGMENT 243u

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void drop(struct hci *h, uint32_t n)
{
    h->have -= n;
    for (uint32_t i = 0; i < h->have; ++i) h->buffer[i] = h->buffer[i + n];
}

/* The next whole event at the front of the buffer: its bytes from the event code on, or 0. */
static uint32_t event(struct hci *h)
{
    if (sizeof h->buffer - h->have >= 64) h->have += h->receive(h->ctx, h->buffer + h->have, (uint32_t)sizeof h->buffer - h->have);
    while (h->have && h->buffer[0] != 4) { ++h->skipped; drop(h, 1); }      /* sleep marks (0xfc to 0xfe) or noise */
    if (h->have < 3 || h->have < 3u + h->buffer[2]) return 0;
    ++h->events;
    if (h->buffer[1] == 0x3e && h->buffer[2] >= 2 && h->buffer[3] == 0x02) h->reports += h->buffer[4];
    return 2u + h->buffer[2];
}

static int completion(struct hci *h, uint16_t opcode, uint32_t ms, uint8_t *answer, uint32_t room, uint32_t *got)
{
    if (got) *got = 0;
    for (uint32_t t = 0;;) {
        const uint32_t n = event(h);
        if (!n) {
            if (t >= ms) return HCI_SILENT;
            h->wait_ms(h->ctx, 2);
            t += 2;
            continue;
        }
        const uint8_t *e = h->buffer + 1;
        const int complete = e[0] == 0x0e && n >= 5 && le16(e + 3) == opcode, status = e[0] == 0x0f && n >= 6 && le16(e + 4) == opcode;
        uint32_t copied = 0;
        const uint8_t refused = status ? e[2] : 0;
        if (complete) for (; copied < n - 5 && copied < room; ++copied) answer[copied] = e[5 + copied];
        drop(h, n + 1);
        if (got) *got = copied;
        if (complete) return HCI_OK;
        if (status && refused) return HCI_REFUSED;
    }
}

static int transmit(struct hci *h, uint16_t opcode, const uint8_t *bytes, uint8_t length)
{
    uint8_t packet[4 + 255];
    packet[0] = 1;
    packet[1] = (uint8_t)opcode;
    packet[2] = (uint8_t)(opcode >> 8);
    packet[3] = length;
    for (unsigned i = 0; i < length; ++i) packet[4 + i] = bytes[i];
    ++h->commands;
    return h->send(h->ctx, packet, 4u + length) ? HCI_LINE : HCI_OK;
}

int hci_command(struct hci *h, uint16_t opcode, const uint8_t *bytes, uint8_t length, uint32_t ms, uint8_t *answer, uint32_t room, uint32_t *got)
{
    const int r = transmit(h, opcode, bytes, length);
    return r ? r : completion(h, opcode, ms, answer, room, got);
}

/* A question to the ROM: its answer is 0, the question again, then the data. */
static int ask(struct hci *h, uint8_t question, uint32_t ms, uint8_t *answer, uint32_t room, uint32_t *got)
{
    const int r = hci_command(h, VENDOR, &question, 1, ms, answer, room, got);
    if (r) return r;
    return *got >= 2 && !answer[0] && answer[1] == question ? HCI_OK : HCI_REFUSED;
}

int hci_version_get(struct hci *h, struct hci_version *v)
{
    uint8_t a[32];
    uint32_t n;
    const int r = ask(h, 0x19, 1000, a, sizeof a, &n);
    if (r) return r;
    if (n < 15) return HCI_REFUSED;                         /* a[2] counts the rest */
    v->product = le32(a + 3);
    v->patch = le16(a + 7);
    v->rom = le16(a + 9);
    v->soc = le32(a + 11);
    return HCI_OK;
}

int hci_board_get(struct hci *h, struct hci_version *v)
{
    uint8_t a[16];
    uint32_t n;
    const int r = ask(h, 0x23, 1000, a, sizeof a, &n);
    if (r) return r;
    if (n < 5) return HCI_REFUSED;
    v->board = (uint16_t)(a[3] << 8 | a[4]);
    return HCI_OK;
}

static int settings(uint8_t *file, uint32_t size)
{
    uint32_t at = 4;
    if (file[0] == 4) at = 8;
    if (size < at + 4 || file[at - 4] != 2) return HCI_FILE;
    const uint32_t length = le32(file + at - 4) >> 8;
    if (length > size - at) return HCI_FILE;
    for (uint32_t i = 0; i + 12 <= length;) {
        uint8_t *tag = file + at + i;
        const uint32_t bytes = le16(tag + 2);
        if (bytes > length - i - 12) return HCI_FILE;
        if (le16(tag) == 17 && bytes >= 3) { tag[12] &= 0x7f; tag[13] = 0; }
        if (le16(tag) == 27 && bytes >= 1) tag[12] &= 0xfe;
        i += 12 + bytes;
    }
    return HCI_OK;
}

int hci_load(struct hci *h, uint8_t *file, uint32_t size)
{
    if (size < 32) return HCI_FILE;
    int answers = 1;
    if (file[0] == 1) answers = !(file[14] & 1);            /* 1 and 3: only the last piece is answered */
    else {
        const int r = settings(file, size);
        if (r) return r;
    }
    for (uint32_t at = 0; at < size;) {
        const uint32_t n = size - at < SEGMENT ? size - at : SEGMENT;
        uint8_t piece[2 + SEGMENT], a[8];
        piece[0] = 0x1e;
        piece[1] = (uint8_t)n;
        for (uint32_t i = 0; i < n; ++i) piece[2 + i] = file[at + i];
        at += n;
        uint32_t got = 0;
        int r = transmit(h, VENDOR, piece, (uint8_t)(2 + n));
        if (!r && (answers || at == size)) {
            r = completion(h, VENDOR, 3000, a, sizeof a, &got);
            if (!r && (got < 2 || a[0] || a[1] != 0x1e)) r = HCI_REFUSED;
        } else if (!r) while (h->have > 300) (void)event(h), drop(h, h->have);
        if (r) return r;
    }
    return HCI_OK;
}

int hci_ready(struct hci *h, uint8_t version[8])
{
    static const uint8_t quiet[2] = {0x14, 0};
    uint8_t a[16];
    uint32_t n;
    int r = hci_command(h, 0xfc17, quiet, 2, 2000, a, sizeof a, &n);
    if (r) return r;
    r = hci_command(h, 0x0c03, 0, 0, 3000, a, sizeof a, &n);
    if (r) return r;
    if (n < 1 || a[0]) return HCI_REFUSED;
    r = hci_command(h, 0x1001, 0, 0, 1000, a, sizeof a, &n);
    if (r) return r;
    if (n < 9 || a[0]) return HCI_REFUSED;
    for (unsigned i = 0; i < 8; ++i) version[i] = a[1 + i];
    return HCI_OK;
}

int hci_listen(struct hci *h, uint32_t ms)
{
    static const uint8_t mask[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0x1f, 0, 0x20}, low[8] = {0x1f}, how[7] = {0, 0xa0, 0, 0x50, 0, 0, 0}, on[2] = {1, 1}, off[2] = {0, 0};
    static const struct { uint16_t opcode; const uint8_t *bytes; uint8_t length; } steps[] = {{0x0c01, mask, 8}, {0x2001, low, 8}, {0x200b, how, 7}, {0x200c, on, 2}};
    uint8_t a[8];
    uint32_t n;
    h->reports = 0;
    for (unsigned i = 0; i < 4; ++i) {                      /* passive: this machine sends nothing */
        const int r = hci_command(h, steps[i].opcode, steps[i].bytes, steps[i].length, 1000, a, sizeof a, &n);
        if (r) return r;
        if (n < 1 || a[0]) return HCI_REFUSED;
    }
    for (uint32_t t = 0; t < ms; t += 5) {
        for (uint32_t k; (k = event(h)) != 0;) drop(h, k + 1);
        h->wait_ms(h->ctx, 5);
    }
    return hci_command(h, 0x200c, off, 2, 1000, a, sizeof a, &n);
}

int hci_address_set(struct hci *h, const uint8_t address[6])
{
    uint8_t a[16];
    uint32_t n = 0;
    int r = transmit(h, 0xfc14, address, 6), seen = 0;
    if (r) return r;
    for (uint32_t t = 0; !seen; ) {
        const uint32_t k = event(h);
        if (!k) {
            if (t >= 2000) return HCI_SILENT;
            h->wait_ms(h->ctx, 2);
            t += 2;
            continue;
        }
        const uint8_t *e = h->buffer + 1;
        seen = e[0] == 0xff || (e[0] == 0x0e && k >= 5 && le16(e + 3) == 0xfc14);
        drop(h, k + 1);
    }
    r = hci_command(h, 0x1009, 0, 0, 1000, a, sizeof a, &n);
    if (r) return r;
    if (n < 7 || a[0]) return HCI_REFUSED;
    for (unsigned i = 0; i < 6; ++i) if (a[1 + i] != address[5 - i]) return HCI_REFUSED;
    return HCI_OK;
}

uint32_t hci_stream_pass(struct hci_stream *s, uint8_t *bytes, uint32_t length)
{
    uint32_t kept = 0;
    for (uint32_t i = 0; i < length; ++i) {
        const uint8_t b = bytes[i];
        if (!s->at) {
            if (b < 1 || b > 5) {
                if (b == 0xfd) ++s->wake_asks;
                else if (b == 0xfe) ++s->sleeps;
                ++s->dropped;
                continue;
            }
            s->length = 0;
        }
        if (s->at < sizeof s->begin) s->begin[s->at] = b;
        ++s->at;
        bytes[kept++] = b;
        if (!s->length) {                                   /* the header says how long: command, data, voice, event, isochronous */
            static const uint8_t header[6] = {0, 4, 5, 4, 3, 5};
            const uint8_t type = s->begin[0];
            if (s->at < header[type]) continue;
            s->length = header[type] + (type == 2 ? le16(s->begin + 3) : type == 5 ? le16(s->begin + 3) & 0x3fffu : s->begin[header[type] - 1]);
        }
        if (s->at == s->length) {
            ++s->packets;
            if (s->packet) s->packet(s->ctx, s->begin, s->length < sizeof s->begin ? s->length : (uint32_t)sizeof s->begin, s->length);
            s->at = 0;
        }
    }
    return kept;
}

int hci_ledger_note(struct hci_ledger *l, const uint8_t *begin, uint32_t have)
{
    uint16_t opcode;
    uint8_t status = 0;
    const int sent = begin[0] == 1 && have >= 4;
    if (sent) opcode = le16(begin + 1);
    else if (begin[0] == 4 && have >= 7 && begin[1] == 0x0e) { opcode = le16(begin + 4); status = begin[6]; }
    else if (begin[0] == 4 && have >= 7 && begin[1] == 0x0f) { opcode = le16(begin + 5); status = begin[3]; }
    else return -1;
    if (!sent && !opcode) return -1;                        /* "more commands welcome" */
    uint32_t i = 0;
    while (i < l->count && l->entry[i].opcode != opcode) ++i;
    if (i == l->count) {
        if (i == sizeof l->entry / sizeof l->entry[0]) { ++l->lost; return -1; }
        ++l->count;
        l->entry[i].opcode = opcode;
    }
    if (sent) { ++l->entry[i].sent; l->last_sent = opcode; }
    else { ++l->entry[i].answered; l->entry[i].status = status; }
    return (int)i;
}
