/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_mhi.h"

enum { EL = 16, CTX = 44, SLOTS = 128, PAGE = 4096, COMMANDS = 128, EVENTS = 6 };
enum { REGLEN = 0x00, CONFIG = 0x10, CHDB = 0x18, ERDB = 0x20, BHI = 0x28, CONTROL = 0x38, STATUS = 0x48, CHANNEL_CTX = 0x58, EVENT_CTX = 0x60, COMMAND_CTX = 0x68,
       COMMAND_DB = 0x70, CONTROL_BASE = 0x80, CONTROL_LIMIT = 0x88, DATA_BASE = 0x98, DATA_LIMIT = 0xa0 };
enum { STAGE_AMSS = 2, STATE_M0 = 2, STATE_M2 = 4, STATE_M3 = 5, WAKE = 127 };
/* Linux's six event rings: control and MBIM, two that nobody uses here, and one for each packet channel, which has to be a hardware ring of its own. */
static const uint16_t event_count[EVENTS] = {64, 128, 64, 64, 1024, 2048};
static const struct { uint16_t number, count, event; uint32_t bytes; } pipes[MHI_CHANNELS] = {
    {12, 8, 0, MHI_CONTROL_BYTES}, {13, 8, 0, MHI_CONTROL_BYTES}, {100, 128, 4, MHI_OUT_BYTES}, {101, 128, 5, MHI_IN_BYTES}};

static uint32_t align(uint32_t v, uint32_t to) { return (v + to - 1) & ~(to - 1); }
static uint32_t rd(struct mhi *m, uint32_t at)
{
    uint32_t v = ~0u;
    if (at + 4 > m->window || m->faults > 4) return ~0u;
    if (m->rd(m->ctx, at, &v)) { ++m->faults; return ~0u; }
    return v;
}
static void wr(struct mhi *m, uint32_t at, uint32_t v) { if (at + 4 <= m->window && m->faults <= 4) m->wr(m->ctx, at, v); }
static void set64(struct mhi *m, uint32_t at, uint64_t v) { wr(m, at + 4, (uint32_t)(v >> 32)); wr(m, at, (uint32_t)v); }   /* the low half rings */
static void put32(uint8_t *p, uint32_t v) { for (unsigned i = 0; i < 4; ++i) ((volatile uint8_t *)p)[i] = (uint8_t)(v >> 8 * i); }
static void put64(uint8_t *p, uint64_t v) { *(volatile uint32_t *)(void *)p = (uint32_t)v; *(volatile uint32_t *)(void *)(p + 4) = (uint32_t)(v >> 32); }
static uint32_t get32(const uint8_t *p) { return *(const volatile uint32_t *)(const void *)p; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }

/* One pass over the layout: with m, the offsets go into it; without, only the size comes out. */
static uint32_t layout(struct mhi *m)
{
    uint32_t at = align((SLOTS + EVENTS + 1) * CTX, PAGE);
    for (unsigned n = 0; n < EVENTS + 1 + MHI_CHANNELS; ++n) {
        const uint32_t count = n < EVENTS ? event_count[n] : n == EVENTS ? COMMANDS : pipes[n - EVENTS - 1].count;
        at = align(at, count * EL);                                 /* a ring starts at a multiple of its size */
        if (m) {
            struct mhi_ring *r = n < EVENTS ? &m->event[n] : n == EVENTS ? &m->command : &m->channel[n - EVENTS - 1];
            *r = (struct mhi_ring){at, count, 0, 0, 0, 0};
        }
        at += count * EL;
    }
    at = align(at, PAGE);
    for (unsigned n = 0; n < MHI_CHANNELS; ++n) {
        if (m) { m->channel[n].buffers = at; m->channel[n].bytes = pipes[n].bytes; }
        at += pipes[n].bytes * pipes[n].count;
    }
    return at;
}
uint32_t mhi_interrupt_page(void) { return layout(0); }
uint32_t mhi_memory_needed(void) { return mhi_interrupt_page() + PAGE; }

static uint8_t *channel_context(struct mhi *m, unsigned n) { return m->memory + pipes[n].number * CTX; }
static uint8_t *event_context(struct mhi *m, unsigned n) { return m->memory + (SLOTS + n) * CTX; }
static uint8_t *command_context(struct mhi *m) { return m->memory + (SLOTS + EVENTS) * CTX; }
static uint64_t bus(struct mhi *m, const struct mhi_ring *r, uint32_t index) { return m->address + r->at + (uint64_t)index * EL; }

static void ring_context(struct mhi *m, uint8_t *c, const struct mhi_ring *r, uint32_t write)
{
    put64(c + 12, bus(m, r, 0));
    put64(c + 20, r->count * EL);
    put64(c + 28, bus(m, r, 0));
    put64(c + 36, bus(m, r, write));
}

static void contexts(struct mhi *m)
{
    const uint32_t end = m->channel[0].buffers;
    for (uint32_t i = 0; i < end; i += 4) *(volatile uint32_t *)(void *)(m->memory + i) = 0;
    (void)layout(m);
    for (unsigned n = 0; n < EVENTS; ++n) {
        uint8_t *c = event_context(m, n);
        put32(c, (n > 3 ? 1u : 0u) << 16);                          /* moderation, ms */
        put32(c + 4, 1);
        put32(c + 8, n + 1);                                        /* interrupt vector */
        m->event[n].write = m->event[n].count - 1;
        ring_context(m, c, &m->event[n], m->event[n].write);
    }
    ring_context(m, command_context(m), &m->command, 0);
    for (unsigned n = 0; n < MHI_CHANNELS; ++n) {
        uint8_t *c = channel_context(m, n);
        put32(c, (n >= MHI_DATA_OUT ? 3u : 2u) << 8);               /* doorbells in bursts for the packet channels */
        put32(c + 4, n & 1u ? 2 : 1);                               /* 1: to the modem, 2: from it */
        put32(c + 8, pipes[n].event);
        m->running[n] = 0;
        m->bell[n] = 1;
    }
    m->barrier(m->ctx);
}

static void look(struct mhi *m)
{
    m->stage = rd(m, m->bhi + 0x28);
    m->state = rd(m, STATUS) >> 8 & 0xffu;
}
static int until(struct mhi *m, uint32_t at, uint32_t mask, uint32_t want, uint32_t ms)
{
    for (uint32_t t = 0;; t += 10) {
        const uint32_t v = rd(m, at);
        if (v != ~0u && (v & mask) == want) return 1;
        if (t >= ms || m->faults > 4) return 0;
        m->wait_ms(m->ctx, 10);
    }
}

int mhi_open(struct mhi *m)
{
    m->faults = m->dead = m->events = m->odd = m->errors = m->command_code = 0;
    if (m->bytes < mhi_memory_needed()) return MHI_NO_ROOM;
    (void)layout(m);
    const uint32_t length = rd(m, REGLEN);
    if (length == ~0u) return MHI_SILENT;
    m->bhi = rd(m, BHI);
    m->doorbells = rd(m, CHDB);
    m->event_doorbells = rd(m, ERDB);
    if (m->bhi > m->window - 0x100 || m->doorbells > m->window - 8 * 128 || m->event_doorbells > m->window - 8 * EVENTS || (m->bhi | m->doorbells | m->event_doorbells) & 3u)
        return MHI_LAYOUT;
    look(m);
    m->say(m->ctx, "found: stage, state, version, registers", m->stage, m->state, rd(m, 8), length);
    wr(m, m->bhi + 0x20, 0);
    if (m->state > 1) {                                             /* left running, or in an error: from the beginning */
        wr(m, CONTROL, 2);
        if (!until(m, CONTROL, 2, 0, 10000)) return MHI_NOT_READY;
        wr(m, m->bhi + 0x20, 0);
    }
    /* A modem that is still starting gets ready late; Linux gives the slowest of them 50 s. */
    if (!until(m, STATUS, 1, 1, 50000)) { look(m); return MHI_NOT_READY; }

    contexts(m);
    set64(m, CHANNEL_CTX, m->address);
    set64(m, EVENT_CTX, m->address + SLOTS * CTX);
    set64(m, COMMAND_CTX, m->address + (SLOTS + EVENTS) * CTX);
    set64(m, CONTROL_BASE, m->address);
    set64(m, CONTROL_LIMIT, m->address + m->bytes);
    set64(m, DATA_BASE, m->address);
    set64(m, DATA_LIMIT, m->address + m->bytes);
    wr(m, CONFIG, (rd(m, CONFIG) & 0xffffu) | EVENTS << 16 | 2u << 24);
    for (unsigned n = 0; n < 4; ++n) set64(m, m->event_doorbells + 8 * n, bus(m, &m->event[n], m->event[n].write));
    wr(m, CONTROL, (rd(m, CONTROL) & ~0xff00u) | STATE_M0 << 8);
    if (!until(m, STATUS, 0xff00, STATE_M0 << 8, 10000)) { look(m); return MHI_NOT_M0; }
    set64(m, m->doorbells + 8 * WAKE, 1);                           /* and stay awake: nothing here handles its sleep yet */
    for (unsigned t = 0; t < 6000; ++t) {
        (void)mhi_poll(m);
        look(m);
        if (m->stage == STAGE_AMSS || m->faults > 4 || m->dead) break;
        m->wait_ms(m->ctx, 10);
    }
    m->say(m->ctx, "running: stage, state, events", m->stage, m->state, m->events, 0);
    if (m->stage != STAGE_AMSS || m->dead) return MHI_NOT_RUNNING;
    for (unsigned n = 4; n < EVENTS; ++n) set64(m, m->event_doorbells + 8 * n, bus(m, &m->event[n], m->event[n].write));
    return MHI_OK;
}

static void ring_channel(struct mhi *m, unsigned n, int always)
{
    struct mhi_ring *r = &m->channel[n];
    m->barrier(m->ctx);
    put64(channel_context(m, n) + 36, bus(m, r, r->write));
    m->barrier(m->ctx);
    if (n >= MHI_DATA_OUT && !m->bell[n] && !always) return;        /* it goes on reading the context until it says otherwise */
    m->bell[n] = 0;
    set64(m, m->doorbells + 8 * pipes[n].number, bus(m, r, r->write));
}

static int put(struct mhi *m, unsigned n, uint32_t bytes)
{
    struct mhi_ring *r = &m->channel[n];
    const uint32_t next = (r->write + 1) % r->count;
    if (next == r->read) return 0;
    uint8_t *e = m->memory + r->at + r->write * EL;
    put64(e, m->address + r->buffers + (uint64_t)r->write * r->bytes);
    put32(e + 8, bytes);
    put32(e + 12, 2u << 16 | 1u << 9);                              /* a transfer; an event at its end */
    r->write = next;
    return 1;
}

static int command(struct mhi *m, unsigned type, unsigned channel)
{
    struct mhi_ring *r = &m->command;
    uint8_t *e = m->memory + r->at + r->write * EL;
    put64(e, 0);
    put32(e + 8, 0);
    put32(e + 12, (uint32_t)channel << 24 | (uint32_t)type << 16);
    r->write = (r->write + 1) % r->count;
    m->command_code = 0;
    m->barrier(m->ctx);
    put64(command_context(m) + 36, bus(m, r, r->write));
    m->barrier(m->ctx);
    set64(m, COMMAND_DB, bus(m, r, r->write));
    for (unsigned t = 0; t < 8000 && !m->command_code && !m->dead && m->faults <= 4; ++t) {
        if (!mhi_poll(m)) m->wait_ms(m->ctx, 1);
    }
    return m->command_code == 1 ? MHI_OK : MHI_REFUSED;
}

int mhi_start(struct mhi *m, unsigned pair)
{
    for (unsigned n = 2 * pair; n < 2 * pair + 2 && n < MHI_CHANNELS; ++n) {
        uint8_t *c = channel_context(m, n);
        struct mhi_ring *r = &m->channel[n];
        r->read = r->write = 0;
        ring_context(m, c, r, 0);
        put32(c, (get32(c) & ~0xffu) | 1u);
        const int e = command(m, 18, pipes[n].number);
        if (e) return m->dead ? MHI_DEAD : e;
        m->running[n] = 1;
        m->bell[n] = 1;
        if (n & 1u) {
            while (put(m, n, r->bytes)) { }
            ring_channel(m, n, 1);
        }
    }
    return MHI_OK;
}

int mhi_send(struct mhi *m, unsigned n, const uint8_t *data, uint32_t bytes)
{
    if (m->dead) return MHI_DEAD;
    if (n >= MHI_CHANNELS || n & 1u || !m->running[n] || !bytes || bytes > m->channel[n].bytes) return MHI_REFUSED;
    struct mhi_ring *r = &m->channel[n];
    if ((r->write + 1) % r->count == r->read) return MHI_BUSY;
    uint8_t *to = m->memory + r->buffers + r->write * r->bytes;
    for (uint32_t i = 0; i < bytes; i += 4) {
        uint32_t v = 0;
        for (unsigned k = 0; k < 4 && i + k < bytes; ++k) v |= (uint32_t)data[i + k] << 8 * k;
        *(volatile uint32_t *)(void *)(to + i) = v;
    }
    (void)put(m, n, bytes);
    ring_channel(m, n, 0);
    return MHI_OK;
}

static void transfer(struct mhi *m, unsigned number, uint32_t code, uint64_t pointer, uint32_t length)
{
    unsigned n = 0;
    while (n < MHI_CHANNELS && pipes[n].number != number) ++n;
    if (n == MHI_CHANNELS || !m->running[n]) { ++m->odd; return; }
    struct mhi_ring *r = &m->channel[n];
    if (code == 5 || code == 6) {                                   /* it stopped looking: the bell again */
        m->bell[n] = 1;
        if (r->read != r->write) ring_channel(m, n, 1);
        return;
    }
    const uint64_t offset = pointer - bus(m, r, 0);
    if (code < 2 || code > 4 || offset >= r->count * EL || offset % EL) { ++m->errors; return; }
    const uint32_t done = (uint32_t)(offset / EL);
    if (!(n & 1u)) {                                                /* everything up to there is sent */
        if ((done + r->count - r->read) % r->count < (r->write + r->count - r->read) % r->count) r->read = (done + 1) % r->count;
        else ++m->odd;
        return;
    }
    if (done != r->read) { ++m->odd; return; }
    if (length > r->bytes) length = r->bytes;
    m->received(m->ctx, n, m->memory + r->buffers + done * r->bytes, length, code == 3);
    r->read = (done + 1) % r->count;
    (void)put(m, n, r->bytes);                                      /* the same buffer is free again: ring and buffers go round together */
}

unsigned mhi_poll(struct mhi *m)
{
    unsigned total = 0;
    uint32_t refill = 0;
    for (unsigned n = 0; n < EVENTS && !m->dead; ++n) {
        struct mhi_ring *r = &m->event[n];
        unsigned count = 0;
        for (; count < r->count; ++count) {
            const uint64_t offset = get64(event_context(m, n) + 28) - bus(m, r, 0);
            if (offset >= r->count * EL || offset % EL) { ++m->errors; break; }
            if (offset / EL == r->read) break;
            m->barrier(m->ctx);
            const uint8_t *e = m->memory + r->at + r->read * EL;
            const uint64_t pointer = get64(e);
            const uint32_t low = get32(e + 8), high = get32(e + 12), code = low >> 24, type = high >> 16 & 0xffu;
            r->read = (r->read + 1) % r->count;
            r->write = (r->write + 1) % r->count;
            ++m->events;
            if (type == 0x22) {
                transfer(m, high >> 24, code, pointer, low & 0xffffu);
                if (high >> 24 == pipes[MHI_CONTROL_IN].number) refill |= 1u << MHI_CONTROL_IN;
                if (high >> 24 == pipes[MHI_DATA_IN].number) refill |= 1u << MHI_DATA_IN;
            } else if (type == 0x21) m->command_code = code ? code : 0xff;
            else if (type == 0x20) {
                m->state = code;
                if (code == 0xff) m->dead = 1;                      /* system error */
                if (code == 3) set64(m, m->doorbells + 8 * WAKE, 1);
            } else if (type == 0x40) {
                m->stage = code;
                if (code == 3) m->dead = 2;                         /* it crashed and offers its memory */
            } else ++m->odd;
        }
        if (!count) continue;
        total += count;
        m->barrier(m->ctx);
        put64(event_context(m, n) + 36, bus(m, r, r->write));
        m->barrier(m->ctx);
        set64(m, m->event_doorbells + 8 * n, bus(m, r, r->write));
    }
    for (unsigned n = 1; n < MHI_CHANNELS; n += 2) if (refill >> n & 1u && m->running[n]) ring_channel(m, n, 0);
    return total;
}

static uint32_t state_now(struct mhi *m) { const uint32_t v = rd(m, STATUS); return v == ~0u ? 0xffu : v >> 8 & 0xffu; }

int mhi_suspend(struct mhi *m)
{
    if (m->dead) return MHI_DEAD;
    (void)mhi_poll(m);
    if (m->dead) return MHI_DEAD;
    for (unsigned n = 0; n < MHI_CHANNELS; n += 2) if (m->running[n] && m->channel[n].read != m->channel[n].write) return MHI_BUSY;
    set64(m, m->doorbells + 8 * WAKE, 0);                           /* Linux asks for M3 only while it does not hold the modem awake */
    wr(m, CONTROL, (rd(m, CONTROL) & ~0xff00u) | STATE_M3 << 8);
    for (unsigned t = 0; t < 800 && m->faults <= 4; ++t) {
        (void)mhi_poll(m);
        if (m->dead) return MHI_DEAD;
        if (state_now(m) == STATE_M3) { m->state = STATE_M3; return MHI_OK; }
        m->wait_ms(m->ctx, 10);
    }
    wr(m, CONTROL, (rd(m, CONTROL) & ~0xff00u) | STATE_M0 << 8);    /* as it was */
    set64(m, m->doorbells + 8 * WAKE, 1);
    look(m);
    return MHI_NOT_M0;
}

int mhi_resume(struct mhi *m)
{
    if (m->dead) return MHI_DEAD;
    uint32_t state = state_now(m);
    if (state == 0xffu || m->faults > 4) { m->dead = 1; return MHI_DEAD; }
    if (state == STATE_M3) {
        wr(m, CONTROL, (rd(m, CONTROL) & ~0xff00u) | STATE_M0 << 8);
        for (unsigned t = 0; t < 800 && state != STATE_M0 && state != STATE_M2 && m->faults <= 4; ++t) {
            m->wait_ms(m->ctx, 10);
            state = state_now(m);
        }
    }
    m->state = state;
    if (state != STATE_M0 && state != STATE_M2) return MHI_NOT_M0;
    set64(m, m->doorbells + 8 * WAKE, 1);                           /* and stay awake, as since mhi_open */
    for (unsigned n = 0; n < EVENTS; ++n) set64(m, m->event_doorbells + 8 * n, bus(m, &m->event[n], m->event[n].write));
    for (unsigned n = 0; n < MHI_CHANNELS; ++n) {
        if (!m->running[n]) continue;
        m->bell[n] = 1;                                             /* a burst channel wants its bell again after a rest */
        if (m->channel[n].read != m->channel[n].write) ring_channel(m, n, 1);
    }
    (void)mhi_poll(m);
    return m->dead ? MHI_DEAD : MHI_OK;
}

const char *mhi_step(int result)
{
    static const char *const text[] = {"yes", "too little memory", "no answer", "registers not understood", "never ready", "does not wake", "its software does not run",
                                       "refused", "busy", "stopped by itself"};
    return result >= 0 && result < (int)(sizeof(text) / sizeof(text[0])) ? text[result] : "?";
}
