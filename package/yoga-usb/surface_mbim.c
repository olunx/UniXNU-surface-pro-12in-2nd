/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_mbim.h"

enum { OPEN = 1, COMMAND = 3, OPENED = 0x80000001, DONE = 0x80000003, FAILED = 0x80000004, TOLD = 0x80000007 };
enum { READY = 2, RADIO = 3, PIN = 4, VISIBLE = 8, REGISTER = 9, PACKET = 10, SIGNAL = 11, CONNECT = 12, PROVISIONED = 13, ADDRESSES = 15, SERVICES = 16 };
enum { VERSION = 15 };                                              /* of the extensions' service */
enum { FOR_SCAN = 1, FOR_CHOICE = 2 };
enum { HOME = 3, ATTACHED = 2, ACTIVE = 1, UNKNOWN = -1, INFO = 48 };
static const uint8_t basic[16] = {0xa2, 0x89, 0xcc, 0x33, 0xbc, 0xbb, 0x8b, 0x4f, 0xb6, 0xb0, 0x13, 0x3e, 0xc2, 0xaa, 0xe6, 0xdf};
/* Microsoft's basic connect extensions, as Qualcomm's modems name the service (0d3a; some other makers' say 9d3a). */
static const uint8_t extensions[16] = {0x3d, 0x01, 0xdc, 0xc5, 0xfe, 0xf5, 0x4d, 0x05, 0x0d, 0x3a, 0xbe, 0xf7, 0x05, 0x8e, 0x9a, 0xaf};
static const uint8_t internet[16] = {0x7e, 0x5e, 0x2a, 0x7e, 0x4e, 0x6f, 0x72, 0x72, 0x73, 0x6b, 0x65, 0x6e, 0x7e, 0x5e, 0x2a, 0x7e};

static void put32(uint8_t *p, uint32_t v) { for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> 8 * i); }
static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static void copy(uint8_t *to, const uint8_t *from, uint32_t n) { for (uint32_t i = 0; i < n; ++i) to[i] = from[i]; }
static int same(const uint8_t *a, const uint8_t *b, uint32_t n) { for (uint32_t i = 0; i < n; ++i) if (a[i] != b[i]) return 0; return 1; }
/* A field of an answer; 0 where the answer is too short for it. */
static uint32_t field(const uint8_t *info, uint32_t bytes, uint32_t at) { return at + 4 <= bytes ? get32(info + at) : 0; }
static int inside(uint32_t bytes, uint32_t at, uint32_t n) { return at && at <= bytes && n <= bytes - at; }

void mbim_name_from(struct mbim_name *name, const char *text)
{
    name->bytes = 0;
    for (; *text && name->bytes + 2u <= sizeof(name->text); ++text) { put16(name->text + name->bytes, (uint8_t)*text); name->bytes = (uint16_t)(name->bytes + 2); }
}

void mbim_begin(struct mbim *m)
{
    m->radio_hardware = m->radio_software = m->ready = m->pin = m->pin_state = m->registered = m->classes = m->packet = m->signal = m->active = ~0u;
    m->network_error = m->transaction = m->waiting = m->asked = m->open = m->tries = m->attempt = m->not_before = m->polled = m->refused = m->parts = 0;
    m->said[0] = m->said[1] = m->said[2] = m->said[3] = ~0u;
    m->up = m->roaming_said = m->count = m->ours = m->version_step = m->version_tries = m->over = 0;
    m->data_class = m->extension = 0;
    m->provider_now[0] = 0;
    m->register_mode = m->scan_status = m->choice_status = m->found = m->patience = m->waiting_for = 0;
    m->operator_now[0] = m->chosen[0] = 0;
    m->scan = m->scan == MBIM_SCAN_ASKED || m->scan == MBIM_SCAN_RUNS ? MBIM_SCAN_ASKED : MBIM_SCAN_NONE;      /* a wish survives a new start of the modem */
    m->choice = m->choice == MBIM_CHOICE_ASKED || m->choice == MBIM_CHOICE_SENT ? MBIM_CHOICE_ASKED : MBIM_CHOICE_NONE;
}

void mbim_scan(struct mbim *m)
{
    if (m->scan != MBIM_SCAN_ASKED && m->scan != MBIM_SCAN_RUNS) m->scan = MBIM_SCAN_ASKED;
}

int mbim_choose(struct mbim *m, const char *id)
{
    unsigned n = 0;
    while (n < 7 && id[n] >= '0' && id[n] <= '9') ++n;
    if (id[n] || (n && n != 5 && n != 6) || m->choice == MBIM_CHOICE_ASKED || m->choice == MBIM_CHOICE_SENT) return -1;
    for (unsigned k = 0; k <= n; ++k) m->chosen[k] = id[k];
    m->choice = MBIM_CHOICE_ASKED;
    return 0;
}

/* The answer under way is over, one way or the other. */
static void answered(struct mbim *m, int failed, uint32_t status)
{
    if (failed && m->waiting_for == FOR_SCAN && m->scan == MBIM_SCAN_RUNS) { m->scan_status = status; m->scan = MBIM_SCAN_FAILED; }
    if (m->waiting_for == FOR_CHOICE && m->choice == MBIM_CHOICE_SENT) {
        m->choice_status = failed ? status : 0;
        m->choice = failed ? MBIM_CHOICE_REFUSED : MBIM_CHOICE_TAKEN;
        m->say(m->ctx, "operator: choice answered: refused, status", failed != 0, status, 0, 0);
        m->asked &= ~(1u << 3 | 1u << 4 | 1u << 5);                 /* where it is registered now, packet service, signal: asked again at once */
    }
    m->waiting = m->patience = m->waiting_for = 0;
}

static void message(struct mbim *m, uint8_t *b, uint32_t type, uint32_t bytes, uint32_t now)
{
    put32(b, type);
    put32(b + 4, bytes);
    put32(b + 8, ++m->transaction);
    if (!m->send(m->ctx, b, bytes)) { m->waiting = m->transaction; m->waiting_since = now; }
}

/* A command of the basic service: a question without, a setting with `set`. */
static void command_of(struct mbim *m, const uint8_t *service, unsigned id, int set, uint8_t *b, uint32_t info, uint32_t now)
{
    put32(b + 12, 1);
    put32(b + 16, 0);
    copy(b + 20, service, 16);
    put32(b + 36, id);
    put32(b + 40, (uint32_t)set);
    put32(b + 44, info);
    message(m, b, COMMAND, INFO + info, now);
}
static void command(struct mbim *m, unsigned id, int set, uint8_t *b, uint32_t info, uint32_t now) { command_of(m, basic, id, set, b, info, now); }
/* The one question of the extensions' service: which version of the extensions both sides speak. This host says 2.0, the first
 * with the 5G data classes; what it reads of the answers is where 1.0 has it, and 2.0 only adds to their ends. */
static void version(struct mbim *m, uint32_t now)
{
    uint8_t b[INFO + 4];
    put16(b + INFO, 0x0100);
    put16(b + INFO + 2, 0x0200);
    command_of(m, extensions, VERSION, 0, b, 4, now);
}
static void ask(struct mbim *m, unsigned id, uint32_t now) { uint8_t b[INFO + 4]; command(m, id, 0, b, 0, now); }
static void set1(struct mbim *m, unsigned id, uint32_t value, uint32_t now) { uint8_t b[INFO + 4]; put32(b + INFO, value); command(m, id, 1, b, 4, now); }

static const struct mbim_name *access_point(const struct mbim *m, unsigned n)
{
    static const struct mbim_name none;
    if (m->wanted.bytes) { if (!n) return &m->wanted; --n; }
    if (n < m->count) return &m->stored[n];
    return n == m->count ? &none : 0;
}

static void connect(struct mbim *m, int on, const struct mbim_name *name, uint32_t now)
{
    uint8_t b[INFO + 60 + sizeof(name->text) + 4];
    uint8_t *i = b + INFO;
    for (uint32_t n = 0; n < sizeof(b); ++n) b[n] = 0;
    put32(i + 4, (uint32_t)on);
    const uint32_t bytes = name ? name->bytes : 0;
    if (bytes) { put32(i + 8, 60); put32(i + 12, bytes); copy(i + 60, name->text, bytes); }
    put32(i + 40, 3);                                               /* IPv4 and IPv6 in one session */
    copy(i + 44, internet, 16);
    command(m, CONNECT, 1, b, 60 + ((bytes + 3) & ~3u), now);
}

static void down(struct mbim *m) { if (m->up) { m->up = 0; m->link(m->ctx, 0); } }

static void report(struct mbim *m)
{
    const uint32_t now[4] = {m->ready << 16 | (m->radio_hardware & 0xff) << 8 | (m->radio_software & 0xff), m->registered, m->packet, m->active};
    if (same((const uint8_t *)now, (const uint8_t *)m->said, sizeof(now))) return;
    copy((uint8_t *)m->said, (const uint8_t *)now, sizeof(now));
    m->say(m->ctx, "state: SIM and radio, registration, packet service, session", now[0], now[1], now[2], now[3]);
}

void mbim_tick(struct mbim *m, uint32_t now)
{
    if (m->waiting) {
        if (now - m->waiting_since < (!m->open ? 5000u : m->patience ? m->patience : 60000u)) return;
        m->say(m->ctx, "no answer to message", m->waiting, m->open, 0, 0);
        answered(m, 1, ~0u);
    }
    if (!m->open) {
        if (m->tries >= 12) return;
        uint8_t b[16];
        ++m->tries;
        put32(b + 12, 4096);
        message(m, b, OPEN, 16, now);
        return;
    }
    /* The version of the extensions, where wanted, before anything else: the modem takes it only as the first question after it has
     * told its services, so that list is asked for (and not read: whether it knows the question shows in its answer to it). An
     * answer that does not come or a refusal leaves everything as it was without the extensions. */
    if (m->extension_wanted && m->version_step < 2) {
        if (!m->version_step) {
            uint8_t b[INFO + 4];
            if (++m->version_tries > 3) { m->version_step = 2; return; }
            command(m, SERVICES, 0, b, 0, now);
            if (m->waiting) { m->version_step = 1; m->patience = 10000; }
            return;
        }
        m->version_step = 2;
        version(m, now);
        if (m->waiting) m->patience = 10000;
        return;
    }
    static const uint8_t first[] = {RADIO, READY, PIN, REGISTER, PACKET, SIGNAL, PROVISIONED};
    for (unsigned n = 0; n < sizeof(first); ++n) {
        if (m->asked >> n & 1u || (first[n] == PROVISIONED && !m->mode)) continue;
        m->asked |= 1u << n;
        ask(m, first[n], now);
        return;
    }
    report(m);
    /* The owner's wishes about the network, before anything else: a choice first, then a look around. */
    if (m->choice == MBIM_CHOICE_ASKED) {
        uint8_t b[INFO + 16 + 12 + 4];
        uint8_t *i = b + INFO;
        uint32_t digits = 0;
        for (uint32_t n = 0; n < sizeof(b); ++n) b[n] = 0;
        while (digits < 6 && m->chosen[digits]) { put16(i + 16 + 2 * digits, (uint8_t)m->chosen[digits]); ++digits; }
        if (digits) { put32(i, 16); put32(i + 4, 2 * digits); }
        put32(i + 8, digits ? 1 : 0);                               /* by hand, or automatic; no data class asked for */
        m->choice = MBIM_CHOICE_SENT;
        m->say(m->ctx, "operator: choice sent: by hand", digits != 0, 0, 0, 0);
        command(m, REGISTER, 1, b, 16 + ((2 * digits + 3) & ~3u), now);
        if (m->waiting) { m->patience = 120000; m->waiting_for = FOR_CHOICE; } else m->choice = MBIM_CHOICE_ASKED;
        return;
    }
    if (m->scan == MBIM_SCAN_ASKED) {
        uint8_t b[INFO + 4];
        put32(b + INFO, 0);                                         /* a full scan */
        m->scan = MBIM_SCAN_RUNS;
        m->say(m->ctx, "operators: looking for networks", 0, 0, 0, 0);
        command(m, VISIBLE, 0, b, 4, now);
        if (m->waiting) { m->patience = 240000; m->waiting_for = FOR_SCAN; } else m->scan = MBIM_SCAN_ASKED;
        return;
    }
    /* The modem tells changes by itself; the questions again from time to time are for those that it does not. */
    const uint32_t every = m->mode && !m->up ? 5000 : 30000;
    if (now - m->polled >= every) {
        m->polled = now;
        m->asked &= ~(1u << 0 | 1u << 1 | 1u << 3 | 1u << 4 | 1u << 5);
        return;
    }
    if (!m->mode) {                                     /* data switched off (surface_cellular_set): a connection this driver made is let go */
        if (m->ours && m->active == ACTIVE) { down(m); m->active = 3; connect(m, 0, 0, now); m->ours = 0; }
        return;
    }
    const int home = m->registered == HOME, away = m->registered == 4 || m->registered == 5;
    if (away && !(m->mode & MBIM_ROAM)) {
        if (!m->roaming_said) { m->roaming_said = 1; m->say(m->ctx, "roaming: not connecting", m->registered, 0, 0, 0); }
        if (m->active == ACTIVE) { down(m); m->active = 3; connect(m, 0, 0, now); }
        return;
    }
    if ((int32_t)(now - m->not_before) < 0) return;
    if (m->ready == 1 && m->radio_hardware == 1 && !m->radio_software) { m->not_before = now + 10000; set1(m, RADIO, 1, now); return; }
    if (m->ready != 1 || !(home || away)) return;
    if (m->packet != ATTACHED) { m->not_before = now + 10000; set1(m, PACKET, 0, now); return; }
    if (m->active != ACTIVE) {
        const struct mbim_name *name = access_point(m, m->attempt);
        if (!name) { m->attempt = 0; m->not_before = now + (++m->refused < 5 ? 30000 : 300000); return; }
        ++m->attempt;
        m->say(m->ctx, "connecting: try, length of the access point's name", m->attempt, name->bytes / 2u, 0, 0);
        m->ours = 1;
        connect(m, 1, name, now);
        return;
    }
    if (!m->up) {
        uint8_t b[INFO + 60];
        for (uint32_t n = 0; n < sizeof(b); ++n) b[n] = 0;
        m->not_before = now + 3000;
        command(m, ADDRESSES, 0, b, 60, now);
    }
}

static void addresses(struct mbim *m, const uint8_t *i, uint32_t bytes)
{
    struct mbim_addresses a = {0};
    const uint32_t have4 = field(i, bytes, 4), have6 = field(i, bytes, 8), at4 = field(i, bytes, 16), at6 = field(i, bytes, 24), gate4 = field(i, bytes, 28),
                   names = field(i, bytes, 36), names_at = field(i, bytes, 40);
    if (have4 & 1u && field(i, bytes, 12) && inside(bytes, at4, 8)) {
        a.has_v4 = 1;
        a.v4_prefix = get32(i + at4);
        copy(a.v4, i + at4 + 4, 4);
    }
    if (have4 & 2u && inside(bytes, gate4, 4)) { a.has_v4_gateway = 1; copy(a.v4_gateway, i + gate4, 4); }
    if (have4 & 4u) for (; a.v4_servers < 2 && a.v4_servers < names && inside(bytes, names_at + 4 * a.v4_servers, 4); ++a.v4_servers)
        copy(a.v4_dns[a.v4_servers], i + names_at + 4 * a.v4_servers, 4);
    if (have4 & 8u) a.v4_mtu = field(i, bytes, 52);
    if (have6 & 1u && field(i, bytes, 20) && inside(bytes, at6, 20)) { a.has_v6 = 1; copy(a.v6, i + at6 + 4, 16); }
    if (have6 & 8u) a.v6_mtu = field(i, bytes, 56);
    m->say(m->ctx, "addresses: IPv4, IPv6, name servers, packet size", a.has_v4, a.has_v6, a.v4_servers, a.v4_mtu);
    if (!a.has_v4 && !a.has_v6) return;
    m->up = 1;
    m->link(m->ctx, &a);
}

/* Digits in UTF-16LE to a number as text; 0 unless there are 5 or 6 of them and nothing else. */
static int number(char out[8], const uint8_t *text, uint32_t bytes)
{
    out[0] = 0;
    if (bytes != 10 && bytes != 12) return 0;
    for (uint32_t n = 0; n < bytes / 2; ++n) {
        const uint32_t c = get16(text + 2 * n);
        if (c < '0' || c > '9') { out[0] = 0; return 0; }
        out[n] = (char)c;
        out[n + 1] = 0;
    }
    return 1;
}

/* A name in UTF-16LE as UTF-8 that fits, whole characters only; control characters become spaces (the menu's list has one network a line). */
static void name8(char *out, uint32_t room, const uint8_t *text, uint32_t bytes)
{
    uint32_t at = 0;
    for (uint32_t n = 0; n + 2 <= bytes; n += 2) {
        uint32_t c = get16(text + n);
        if (c >= 0xd800 && c < 0xdc00 && n + 4 <= bytes && get16(text + n + 2) >= 0xdc00 && get16(text + n + 2) < 0xe000) {
            c = 0x10000 + ((c - 0xd800) << 10) + (get16(text + n + 2) - 0xdc00);
            n += 2;
        } else if (c >= 0xd800 && c < 0xe000) c = '?';
        if (c < 0x20 || c == 0x7f) c = ' ';
        const uint32_t need = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (at + need >= room) break;
        if (need == 1) out[at++] = (char)c;
        else if (need == 2) { out[at++] = (char)(0xc0 | c >> 6); out[at++] = (char)(0x80 | (c & 0x3f)); }
        else if (need == 3) { out[at++] = (char)(0xe0 | c >> 12); out[at++] = (char)(0x80 | (c >> 6 & 0x3f)); out[at++] = (char)(0x80 | (c & 0x3f)); }
        else { out[at++] = (char)(0xf0 | c >> 18); out[at++] = (char)(0x80 | (c >> 12 & 0x3f)); out[at++] = (char)(0x80 | (c >> 6 & 0x3f)); out[at++] = (char)(0x80 | (c & 0x3f)); }
    }
    out[at] = 0;
}

/* The networks the modem sees, for the owner's menu. Nothing of them is said. */
static void providers(struct mbim *m, const uint8_t *i, uint32_t bytes)
{
    const uint32_t count = field(i, bytes, 0);
    uint32_t kept = 0;
    m->scan = MBIM_SCAN_RUNS;                                       /* not to be read while it is written */
    for (uint32_t n = 0; n < count && n < 64 && kept < MBIM_OPERATORS; ++n) {
        const uint32_t at = field(i, bytes, 4 + 8 * n), size = field(i, bytes, 8 + 8 * n);
        if (!inside(bytes, at, size) || size < 32) continue;
        const uint8_t *e = i + at;
        const uint32_t id = get32(e), id_bytes = get32(e + 4), name = get32(e + 12), name_bytes = get32(e + 16);
        struct mbim_operator *o = &m->operators[kept];
        if (!inside(size, id, id_bytes) || !number(o->id, e + id, id_bytes)) continue;
        o->state = get32(e + 8);
        o->signal = get32(e + 24);
        o->name[0] = 0;
        if (name_bytes && inside(size, name, name_bytes)) name8(o->name, sizeof(o->name), e + name, name_bytes);
        ++kept;
    }
    m->found = kept;
    m->scan_status = 0;
    m->say(m->ctx, "operators: networks found, kept", count, kept, 0, 0);
    m->scan = MBIM_SCAN_DONE;
}

static uint32_t length8(const char *text) { uint32_t n = 0; while (text[n]) ++n; return n; }

static unsigned generation(uint32_t classes)
{
    return classes & 0xc0 ? 5 : classes & 0x20 ? 4 : classes & 0x6001c ? 3 : classes & 0x10003 ? 2 : 0;
}

unsigned mbim_generation(const struct mbim *m)
{
    if (m->registered != HOME && m->registered != 4 && m->registered != 5) return 0;
    if (m->data_class && m->data_class != ~0u) return generation(m->data_class);
    return m->classes != ~0u ? generation(m->classes) : 0;
}

static void contexts(struct mbim *m, const uint8_t *i, uint32_t bytes)
{
    const uint32_t count = field(i, bytes, 0);
    m->count = 0;
    for (uint32_t n = 0; n < count && n < 32 && m->count < 3; ++n) {
        const uint32_t at = field(i, bytes, 4 + 8 * n), size = field(i, bytes, 8 + 8 * n);
        if (!inside(bytes, at, size) || size < 52) continue;
        const uint8_t *e = i + at;
        const uint32_t text = get32(e + 20), length = get32(e + 24);
        struct mbim_name *s = &m->stored[m->count];
        if (!same(e + 4, internet, 16) || !length || length & 1u || length > sizeof(s->text) || !inside(size, text, length)) continue;
        s->bytes = (uint16_t)length;
        copy(s->text, e + text, length);
        ++m->count;
    }
    m->say(m->ctx, "stored access points", count, m->count, 0, 0);
}

static void answer(struct mbim *m, unsigned id, const uint8_t *i, uint32_t bytes, int asked, uint32_t now)
{
    if (id == RADIO && bytes >= 8) { m->radio_hardware = get32(i); m->radio_software = get32(i + 4); }
    else if (id == READY && bytes >= 4) { if (m->ready != 1 && get32(i) == 1) m->asked &= ~(1u << 6 | 1u << 3); m->ready = get32(i); }
    else if (id == PIN && bytes >= 8) {
        m->pin = get32(i);
        m->pin_state = get32(i + 4);
        if (m->pin_state) m->say(m->ctx, "the SIM wants its PIN: type, tries left", m->pin, field(i, bytes, 8), 0, 0);
    } else if (id == REGISTER && bytes >= 16) {
        m->network_error = get32(i);
        m->registered = get32(i + 4);
        m->register_mode = get32(i + 8);
        m->classes = get32(i + 12);
        if (m->registered == HOME) m->roaming_said = 0;
        const uint32_t id = field(i, bytes, 20), id_bytes = field(i, bytes, 24);
        if (!id_bytes || !inside(bytes, id, id_bytes) || !number(m->operator_now, i + id, id_bytes)) m->operator_now[0] = 0;
        /* Its name, for the owner's menu; written only when it changed, since the menu reads it from another thread. */
        const uint32_t name = field(i, bytes, 28), name_bytes = field(i, bytes, 32);
        char named[sizeof(m->provider_now)];
        named[0] = 0;
        if ((m->registered == HOME || m->registered == 4 || m->registered == 5) && name_bytes && inside(bytes, name, name_bytes)) name8(named, sizeof(named), i + name, name_bytes);
        if (!same((const uint8_t *)named, (const uint8_t *)m->provider_now, length8(named) + 1)) copy((uint8_t *)m->provider_now, (const uint8_t *)named, length8(named) + 1);
    } else if (id == PACKET && bytes >= 8) {
        m->packet = get32(i + 4);
        m->data_class = m->packet == ATTACHED ? field(i, bytes, 8) : 0;
        if (m->packet == 4 && m->active == ACTIVE) { m->active = 3; down(m); }
    } else if (id == SIGNAL && bytes >= 4) {
        if (m->signal == ~0u) m->say(m->ctx, "signal (0 to 31, 99 unknown), data classes", get32(i), m->classes, 0, 0);
        m->signal = get32(i);
    } else if (id == CONNECT && bytes >= 36) {
        if (get32(i)) return;                                       /* another session */
        m->active = get32(i + 4);
        if (m->active == ACTIVE) { m->attempt = m->refused = 0; m->not_before = now; }
        else {
            if (get32(i + 32)) m->say(m->ctx, "session: state, network's reason", m->active, get32(i + 32), 0, 0);
            if (m->active == 3 || !m->active) down(m);
        }
    } else if (id == PROVISIONED && bytes >= 4) contexts(m, i, bytes);
    else if (id == VISIBLE && bytes >= 4 && (m->scan == MBIM_SCAN_RUNS || m->scan == MBIM_SCAN_FAILED)) providers(m, i, bytes);     /* also when it came late */
    else if (id == ADDRESSES && asked) addresses(m, i, bytes);
}

/* One whole message; `p` starts after the fragment counters. */
static void whole(struct mbim *m, uint32_t type, uint32_t transaction, const uint8_t *p, uint32_t bytes, uint32_t now)
{
    const uint32_t head = type == DONE ? 28 : 24;
    if (bytes < head || get32(p + head - 4) > bytes - head) return;
    const int ours = type == DONE && transaction == m->waiting;
    if (ours) answered(m, get32(p + 20) != 0, get32(p + 20));
    if (ours && same(p, extensions, 16) && get32(p + 16) == VERSION) {
        const uint32_t refused = get32(p + 20), size = get32(p + head - 4);
        m->extension = !refused && size >= 4 ? get16(p + head + 2) : 0;
        m->say(m->ctx, "extensions: status, the version both speak (200: with the 5G data classes)", refused, m->extension, 0, 0);
        return;
    }
    if (!same(p, basic, 16)) return;
    const uint32_t id = get32(p + 16), status = type == DONE ? get32(p + 20) : 0;
    if (status) {
        m->say(m->ctx, "refused: what, status", id, status, 0, 0);
        if (id == CONNECT) m->active = 3;
        return;
    }
    if (id == SERVICES) return;                                     /* asked only so that the version may be asked next */
    answer(m, id, p + head, get32(p + head - 4), ours, now);
}

void mbim_message(struct mbim *m, const uint8_t *d, uint32_t bytes, uint32_t now)
{
    if (bytes < 12 || get32(d + 4) > bytes || get32(d + 4) < 12) return;
    const uint32_t type = get32(d), transaction = get32(d + 8);
    bytes = get32(d + 4);
    if (type == OPENED && bytes >= 16) {
        if (transaction == m->waiting) answered(m, 1, ~0u);
        m->open = !get32(d + 12);
        m->polled = now;
        m->say(m->ctx, "opened: status, try", get32(d + 12), m->tries, 0, 0);
        return;
    }
    if (type == FAILED && bytes >= 16) {
        m->say(m->ctx, "protocol error", get32(d + 12), 0, 0, 0);
        if (get32(d + 12) == 5) { m->open = m->tries = m->asked = 0; m->version_step = 0; down(m); }      /* not opened: from the beginning */
        answered(m, 1, ~0u);
        return;
    }
    if ((type != DONE && type != TOLD) || bytes < 20) return;
    const uint32_t parts = get32(d + 12), part = get32(d + 16);
    if (parts < 2) { whole(m, type, transaction, d + 20, bytes - 20, now); return; }
    if (!part) { m->parts = parts; m->part = m->filled = 0; m->over = 0; }
    if (parts != m->parts || part != m->part) { m->parts = 0; return; }
    if (bytes - 20 > sizeof(m->whole) - m->filled) m->over = 1;     /* longer than is kept: its pieces are counted, not kept */
    if (!m->over) { copy(m->whole + m->filled, d + 20, bytes - 20); m->filled += bytes - 20; }
    if (++m->part < parts) return;
    m->parts = 0;
    if (m->over) {                                                  /* the question is answered all the same: nothing waits a minute for it */
        m->say(m->ctx, "an answer longer than is kept: pieces", parts, 0, 0, 0);
        if (type == DONE && transaction == m->waiting) answered(m, 1, ~0u);
        return;
    }
    whole(m, type, transaction, m->whole, m->filled, now);
}

void ntb_header(uint8_t *b, uint32_t packet, uint16_t sequence)
{
    put32(b, 0x484d434e);                                           /* NCMH */
    put16(b + 4, 12);
    put16(b + 6, sequence);
    put16(b + 8, NTB_HEADER + packet);
    put16(b + 10, 12);
    put32(b + 12, 0x00535049);                                      /* IPS, session 0 */
    put16(b + 16, 16);
    put16(b + 18, 0);
    put16(b + 20, NTB_HEADER);
    put16(b + 22, packet);
    put32(b + 24, 0);
}

int ntb_packets(const uint8_t *b, uint32_t bytes, void (*packet)(void *, const uint8_t *, uint32_t), void *ctx)
{
    int count = 0;
    if (bytes < 28 || get32(b) != 0x484d434e || get16(b + 4) != 12) return -1;
    const uint32_t length = get16(b + 8);
    if (length > bytes) return -1;
    if (length) bytes = length;
    uint32_t at = get16(b + 10);
    for (unsigned tables = 0; at && tables < 64; ++tables) {
        if (at < 12 || at > bytes || bytes - at < 16) return -1;
        const uint32_t size = get16(b + at + 4), next = get16(b + at + 6);
        if (size < 16 || size > bytes - at) return -1;
        if (get32(b + at) == 0x00535049)
            for (uint32_t e = at + 8; e + 4 <= at + size; e += 4) {
                const uint32_t from = get16(b + e), n = get16(b + e + 2);
                if (!from || !n) break;
                if (from > bytes || n > bytes - from) return -1;
                packet(ctx, b + from, n);
                ++count;
            }
        at = next;
    }
    return count;
}
