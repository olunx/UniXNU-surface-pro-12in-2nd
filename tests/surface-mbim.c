/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-mbim.c package/yoga-usb/surface_mbim.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_mbim.h"

/* A modem with a SIM and a network. It checks every message, and that nothing is ever asked or said that must not be. */
static struct mbim m;
static uint32_t now, radio, ready, registered, attached, active, opened, mute, fragments, connects, sets, linkUp, deny, openFails, unsolicited;
static struct mbim_addresses got;
static char good[32], tried[8][64];
/* The networks around: asked for only when the owner wants to look (lookWanted), chosen only when the owner chose (choiceWanted). */
static uint32_t lookWanted, choiceWanted, scans, chooses, scanFails, scanSilent, scanTransaction, refuse, mode9 = 1, lastAction;
static char where[8] = "00101", lastChosen[8];
static uint8_t box[16][3000]; static uint32_t boxes, boxLength[16];
static const uint8_t basic[16] = {0xa2, 0x89, 0xcc, 0x33, 0xbc, 0xbb, 0x8b, 0x4f, 0xb6, 0xb0, 0x13, 0x3e, 0xc2, 0xaa, 0xe6, 0xdf};
static const uint8_t extensions[16] = {0x3d, 0x01, 0xdc, 0xc5, 0xfe, 0xf5, 0x4d, 0x05, 0x0d, 0x3a, 0xbe, 0xf7, 0x05, 0x8e, 0x9a, 0xaf};
/* The 5G extension: asked for only where wanted (versionWanted), the services' list first and the version at once after it. The modem
 * speaks 2.0 only after it was asked (spoken), and then alone calls its connection 5G. */
static uint32_t versionWanted, servicesAsked, versionAsked, spoken, servicesLong, servicesSilent, versionRefused, lastId;
static const uint8_t *service = basic;
static const uint8_t internet[16] = {0x7e, 0x5e, 0x2a, 0x7e, 0x4e, 0x6f, 0x72, 0x72, 0x73, 0x6b, 0x65, 0x6e, 0x7e, 0x5e, 0x2a, 0x7e};
static uint32_t g(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void p32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void post(const uint8_t *b, uint32_t n) { assert(boxes < 16); memcpy(box[boxes], b, n); boxLength[boxes++] = n; }
static void reply(uint32_t type, uint32_t transaction, uint32_t id, uint32_t status, const uint8_t *info, uint32_t n)
{
    uint8_t b[3000] = {0}, body[2900];
    const uint32_t head = type == 0x80000003 ? 28 : 24;
    memcpy(body, service, 16); p32(body + 16, id);
    if (head == 28) p32(body + 20, status);
    p32(body + head - 4, n);
    if (n) memcpy(body + head, info, n);
    const uint32_t whole = head + n, parts = fragments ? (whole + 39) / 40 : 1;
    for (uint32_t k = 0; k < parts; ++k) {
        const uint32_t from = k * 40, size = parts == 1 ? whole : whole - from < 40 ? whole - from : 40;
        p32(b, type); p32(b + 4, 20 + size); p32(b + 8, transaction); p32(b + 12, parts); p32(b + 16, k);
        memcpy(b + 20, body + from, size);
        post(b, 20 + size);
    }
}
static uint32_t text(uint8_t *info, uint32_t at, uint32_t field, const char *s)
{
    p32(info + field, at); p32(info + field + 4, (uint32_t)strlen(s) * 2);
    for (; *s; ++s, at += 2) { info[at] = (uint8_t)*s; info[at + 1] = 0; }
    return (at + 3) & ~3u;
}
static void status(uint32_t id, uint32_t transaction, uint32_t type)
{
    uint8_t i[400] = {0};
    uint32_t n = 0;
    if (id == 3) { p32(i, 1); p32(i + 4, radio); n = 8; }
    if (id == 2) { p32(i, ready); n = text(i, 28, 4, "460001234567890"); n = text(i, n, 12, "8986001234567890123"); }
    if (id == 4) { p32(i, 2); p32(i + 4, ready == 6); p32(i + 8, 3); n = 12; }
    if (id == 9) { p32(i + 4, registered); p32(i + 8, mode9); p32(i + 12, 0x60); p32(i + 16, 1); n = text(i, 48, 20, where); n = text(i, n, 28, "Test Net"); }
    if (id == 10) { p32(i + 4, attached ? 2 : 4); p32(i + 8, spoken ? 0x40 : 0x20); n = spoken ? 32 : 28; }
    if (id == 11) { p32(i, 21); n = 20; }
    if (id == 12) { p32(i + 4, active); p32(i + 12, 3); memcpy(i + 16, internet, 16); p32(i + 32, active == 1 ? 0 : 33); n = 36; }
    if (id == 13) {                                                 /* one for something else, one for the Internet */
        p32(i, 2); p32(i + 4, 20); p32(i + 8, 60); p32(i + 12, 80); p32(i + 16, 72);
        text(i + 20, 52, 20, "ims"); memset(i + 24, 1, 16);
        memcpy(i + 84, internet, 16); text(i + 80, 52, 20, "stored.apn");
        n = 152;
    }
    if (id == 15) {
        p32(i + 4, 0xf); p32(i + 8, 9); p32(i + 12, 1); p32(i + 16, 60); p32(i + 20, 1); p32(i + 24, 68); p32(i + 28, 88); p32(i + 36, 2); p32(i + 40, 92);
        p32(i + 52, 1428); p32(i + 56, 1420);
        p32(i + 60, 29); memcpy(i + 64, "\x0a\x01\x02\x03", 4);
        p32(i + 68, 64); memcpy(i + 72, "\x20\x01\x0d\xb8", 4); i[87] = 9;
        memcpy(i + 88, "\x0a\x01\x02\x01", 4); memcpy(i + 92, "\x08\x08\x08\x08\x01\x01\x01\x01", 8);
        n = 100;
    }
    assert(n);
    reply(type, transaction, id, 0, i, n);
}
/* One network of the list: its record at `at`, the reference in place `k`. Returns where the next record goes. */
static uint32_t provider(uint8_t *i, uint32_t k, uint32_t at, const uint8_t *id, uint32_t idBytes, uint32_t state, const uint8_t *name, uint32_t nameBytes, uint32_t rssi)
{
    uint8_t *e = i + at;
    p32(e, 32); p32(e + 4, idBytes); p32(e + 8, state); p32(e + 12, nameBytes ? 32 + ((idBytes + 3) & ~3u) : 0); p32(e + 16, nameBytes); p32(e + 20, 1); p32(e + 24, rssi);
    memcpy(e + 32, id, idBytes);
    if (nameBytes) memcpy(e + 32 + ((idBytes + 3) & ~3u), name, nameBytes);
    const uint32_t size = 32 + ((idBytes + 3) & ~3u) + ((nameBytes + 3) & ~3u);
    p32(i + 4 + 8 * k, at); p32(i + 8 + 8 * k, size);
    return at + size;
}
static void wide(uint8_t *out, const char *s) { for (; *s; ++s) { *out++ = (uint8_t)*s; *out++ = 0; } }
/* Six records, three of them good: the home network, one with a name in Chinese and a character outside the first plane that is
 * forbidden, one with six digits and control characters in its name; then a number with a letter, one of four digits and a reference
 * that points outside the answer. */
static void around(uint32_t transaction, uint32_t type)
{
    uint8_t i[1200] = {0}, id[16], name[64];
    uint32_t at = 4 + 8 * 6;
    p32(i, 6);
    wide(id, "00101"); wide(name, "Test Net"); at = provider(i, 0, at, id, 10, 1 | 8 | 16, name, 16, 20);
    static const uint8_t chinese[] = {0x2d, 0x4e, 0xfd, 0x56, 0xfb, 0x79, 0xa8, 0x52, 0x3d, 0xd8, 0x00, 0xde};     /* four characters and a pair of surrogates */
    wide(id, "46000"); at = provider(i, 1, at, id, 10, 8 | 2, chinese, sizeof(chinese), 99);
    static const uint8_t odd[] = {'O', 0, 't', 0, 'h', 0, 'e', 0, 'r', 0, '\t', 0, 'N', 0, 'e', 0, 't', 0, '\n', 0};
    wide(id, "310260"); at = provider(i, 2, at, id, 12, 8 | 4, odd, sizeof(odd), 5);
    wide(id, "12a45"); at = provider(i, 3, at, id, 10, 8, name, 16, 9);
    wide(id, "1234"); at = provider(i, 4, at, id, 8, 8, name, 16, 9);
    p32(i + 4 + 8 * 5, 5000); p32(i + 8 + 8 * 5, 64);
    reply(type, transaction, 8, 0, i, at);
}
static int send(void *c, const uint8_t *b, uint32_t n)
{
    (void)c;
    assert(g(b + 4) == n && n <= 4096);
    if (mute) return 0;
    const uint32_t t = g(b + 8);
    if (g(b) == 1) {
        assert(n == 16 && g(b + 12) == 4096);
        uint8_t r[16]; p32(r, 0x80000001); p32(r + 4, 16); p32(r + 8, t); p32(r + 12, openFails ? 1 : 0);
        if (openFails) --openFails; else opened = 1;
        post(r, 16);
        return 0;
    }
    assert(g(b) == 3 && opened && g(b + 12) == 1 && !g(b + 16) && g(b + 44) == n - 48);
    const uint32_t id = g(b + 36), set = g(b + 40), before = lastId;
    const uint8_t *i = b + 48;
    lastId = memcmp(b + 20, basic, 16) ? 1000 + id : id;
    if (!memcmp(b + 20, extensions, 16)) {                          /* the version: wanted, once, a question, 1.0 and 2.0, and right after the services */
        assert(versionWanted && id == 15 && !set && n == 52 && before == 16 && !versionAsked && i[0] == 0 && i[1] == 1 && i[2] == 0 && i[3] == 2);
        ++versionAsked;
        service = extensions;
        if (versionRefused) reply(0x80000003, t, 15, 2, 0, 0);
        else { spoken = 1; reply(0x80000003, t, 15, 0, (const uint8_t *)"\x00\x01\x00\x02", 4); }
        service = basic;
        return 0;
    }
    assert(!memcmp(b + 20, basic, 16));
    if (id == 16) {                                                 /* the services: wanted, a question, before everything else */
        assert(versionWanted && !set && n == 48 && !before && !versionAsked);
        ++servicesAsked;
        if (servicesSilent) return 0;
        if (!servicesLong) { uint8_t list[600] = {0}; p32(list, 1); reply(0x80000003, t, 16, 0, list, sizeof(list)); return 0; }
        for (uint32_t k = 0; k < 3; ++k) {                          /* three pieces of 2000 bytes: more than is kept */
            uint8_t piece[2020] = {0};
            p32(piece, 0x80000003); p32(piece + 4, sizeof(piece)); p32(piece + 8, t); p32(piece + 12, 3); p32(piece + 16, k);
            if (!k) { memcpy(piece + 20, basic, 16); p32(piece + 36, 16); p32(piece + 44, 6000 - 28); }
            post(piece, sizeof(piece));
        }
        return 0;
    }
    assert(id != 1 && id != 6 && (id != 8 || lookWanted));          /* never the device's or the home network's particulars; the neighbourhood's only when the owner looks */
    if (!set && id == 8) {
        assert(n == 52 && !g(i));                                   /* a full scan */
        ++scans;
        scanTransaction = t;
        if (scanSilent) return 0;
        if (scanFails) reply(0x80000003, t, 8, 2, 0, 0); else around(t, 0x80000003);
        return 0;
    }
    if (!set) { assert(id == 15 ? n == 108 : n == 48); status(id, t, 0x80000003); return 0; }
    if (id == 9) {                                                  /* registering: only the owner's choice, by hand with a number or automatic without */
        assert(choiceWanted && !g(i + 12));
        const uint32_t at = g(i), size = g(i + 4);
        lastAction = g(i + 8);
        assert(lastAction <= 1 && (lastAction ? at == 16 && (size == 10 || size == 12) && n == 48 + 16 + ((size + 3) & ~3u) : !at && !size && n == 48 + 16));
        memset(lastChosen, 0, sizeof(lastChosen));
        for (uint32_t k = 0; k < size; k += 2) { lastChosen[k / 2] = (char)i[at + k]; assert(!i[at + k + 1]); }
        ++chooses;
        if (refuse) { reply(0x80000003, t, 9, 15, 0, 0); return 0; }
        mode9 = lastAction ? 2 : 1;
        strcpy(where, lastAction ? lastChosen : "00101");
        registered = strcmp(where, "00101") ? 4 : 3;
        status(9, t, 0x80000003);
        return 0;
    }
    ++sets;
    assert((m.mode || (id == 12 && !g(i + 4) && m.ours)) && id != 4);  /* no setting in the mode that only looks, but letting go of its own connection when switched off; never a PIN */
    if (id == 3) { assert(g(i) == 1); radio = 1; status(3, t, 0x80000003); registered = 3; status(9, 0, 0x80000007); return 0; }
    if (id == 10) { assert(!g(i)); attached = 1; status(10, t, 0x80000003); return 0; }
    assert(id == 12 && !g(i) && !memcmp(i + 44, internet, 16) && g(i + 40) == 3 && !g(i + 16) && !g(i + 20) && !g(i + 24) && !g(i + 28));
    if (!g(i + 4)) { active = 3; status(12, t, 0x80000003); return 0; }
    assert(registered == 3 || (registered == 4 && m.mode & MBIM_ROAM));
    char name[64] = "";
    const uint32_t at = g(i + 8), size = g(i + 12);
    assert(size ? at == 60 && 48 + at + size <= n : !at);
    for (uint32_t k = 0; k < size; k += 2) { name[k / 2] = (char)i[at + k]; assert(!i[at + k + 1]); }
    if (connects < 8) strcpy(tried[connects], name);
    ++connects;
    if (strcmp(name, good) || deny) reply(0x80000003, t, 12, 9, 0, 0);
    else { active = 1; status(12, t, 0x80000003); }
    return 0;
}
static void say(void *c, const char *w, uint32_t a, uint32_t b, uint32_t d, uint32_t e)
{
    (void)c;
    const uint32_t v[4] = {a, b, d, e};
    for (unsigned n = 0; n < 4; ++n) assert(v[n] != g((const uint8_t *)"\x0a\x01\x02\x03") && v[n] != 0x0a010203);
    if (getenv("SHOW")) printf("%7u %s: %x %x %x %x\n", now, w, a, b, d, e);
}
static void up(void *c, const struct mbim_addresses *a) { (void)c; assert(linkUp == !a); linkUp = a != 0; if (a) got = *a; }
static void run(uint32_t ms)
{
    for (const uint32_t end = now + ms; now < end; now += 50) {
        mbim_tick(&m, now);
        const uint32_t n = boxes;
        static uint8_t copy[16][3000]; memcpy(copy, box, sizeof(box));
        uint32_t length[16]; memcpy(length, boxLength, sizeof(length));
        boxes = 0;
        for (uint32_t k = 0; k < n; ++k) mbim_message(&m, copy[k], length[k], now);
    }
}
static void fresh(unsigned mode, const char *name, const char *works)
{
    memset(&m, 0x5a, sizeof(m));
    m.ctx = 0; m.send = send; m.say = say; m.link = up; m.mode = mode;
    mbim_name_from(&m.wanted, name);
    strcpy(good, works);
    memset(tried, 0, sizeof(tried));
    radio = ready = 1; registered = 3; active = 3;
    attached = opened = mute = fragments = connects = sets = linkUp = deny = openFails = unsolicited = boxes = 0;
    lookWanted = choiceWanted = scans = chooses = scanFails = scanSilent = refuse = lastAction = 0;
    servicesAsked = versionAsked = spoken = lastId = 0;
    m.extension_wanted = versionWanted;
    mode9 = 1; strcpy(where, "00101");
    mbim_begin(&m);
}
static unsigned packets; static uint32_t packetBytes;
static void packet(void *c, const uint8_t *d, uint32_t n) { (void)c; ++packets; packetBytes += n; volatile uint8_t end = (uint8_t)(d[0] + d[n - 1]); (void)end; }
int main(void)
{
    fresh(MBIM_LOOK, "", ""); radio = 0; openFails = 2; run(120000);
    assert(!sets && !connects && m.open && m.registered == 3 && m.ready == 1 && !m.radio_software && m.signal == 21 && m.classes == 0x60 && !linkUp);
    /* Its name and generation for the menu: the name of the network it is registered with; before the packet service is attached
     * the best the network offers, afterwards what is in use, which this modem calls LTE as long as the host has not said 2.0. */
    assert(!strcmp(m.provider_now, "Test Net") && mbim_generation(&m) == 5 && !servicesAsked && !versionAsked && !m.extension);
    fresh(MBIM_CONNECT, "", "stored.apn"); run(30000);
    assert(linkUp && m.data_class == 0x20 && mbim_generation(&m) == 4 && !servicesAsked && !versionAsked);
    registered = 1; status(9, 0, 0x80000007); run(1000);            /* not registered: no name, no generation */
    assert(!m.provider_now[0] && !mbim_generation(&m));
    /* With the extension wanted: the services, then the version, then everything as before, and the connection is called 5G. The
     * same when the services' list is longer than is kept, and when it never comes (ten seconds, not a minute). */
    versionWanted = 1;
    for (unsigned way = 0; way < 3; ++way) {
        servicesLong = way == 1; servicesSilent = way == 2;
        fresh(MBIM_CONNECT, "", "stored.apn"); run(way == 2 ? 45000 : 30000);
        assert(servicesAsked == 1 && versionAsked == 1 && m.extension == 0x200 && linkUp && m.data_class == 0x40 && mbim_generation(&m) == 5);
        assert(!strcmp(m.provider_now, "Test Net"));
    }
    servicesLong = servicesSilent = 0;
    versionRefused = 1;                                             /* a modem that does not know the question: as without */
    fresh(MBIM_CONNECT, "", "stored.apn"); run(30000);
    assert(servicesAsked == 1 && versionAsked == 1 && !m.extension && linkUp && mbim_generation(&m) == 4);
    versionRefused = versionWanted = 0;
    for (fragments = 0; fragments < 2; ++fragments) {
        const uint32_t f = fragments;
        fresh(MBIM_CONNECT, "", "stored.apn"); radio = 0; registered = 1; fragments = f; run(30000);
        assert(linkUp && connects == 1 && radio == 1 && attached && !strcmp(tried[0], "stored.apn"));
        assert(!memcmp(got.v4, "\x0a\x01\x02\x03", 4) && got.v4_prefix == 29 && got.has_v4_gateway && got.v4_servers == 2 && !memcmp(got.v4_dns[1], "\1\1\1\1", 4) && got.v4_mtu == 1428 && got.has_v6 && got.v6[15] == 9);
        fragments = f;
    }
    fresh(MBIM_CONNECT, "mine", ""); run(20000);                    /* mine, stored, none */
    assert(linkUp && connects == 3 && !strcmp(tried[0], "mine") && !strcmp(tried[1], "stored.apn") && !*tried[2]);
    active = 3; status(12, 0, 0x80000007); run(100);                /* the network ends it: down at once, then again */
    assert(connects >= 3); run(20000); assert(linkUp && connects > 3);
    const uint32_t before = connects;
    registered = 4; status(9, 0, 0x80000007); run(1000);            /* over the border */
    assert(!linkUp && active == 3); run(600000); assert(connects == before);
    registered = 3; status(9, 0, 0x80000007); run(20000); assert(linkUp);
    fresh(MBIM_CONNECT, "", ""); registered = 4; run(600000); assert(!connects && !linkUp);
    registered = 5; run(600000); assert(!connects && !linkUp);
    fresh(MBIM_CONNECT | MBIM_ROAM, "", ""); registered = 4; run(20000); assert(linkUp);
    /* The owner's switches while it runs: data off lets the connection go and makes none; on again connects; roaming allowed connects there. */
    fresh(MBIM_CONNECT, "", ""); run(20000); assert(linkUp);
    { const uint32_t made = connects; m.mode = MBIM_LOOK; run(5000); assert(!linkUp && active == 3); run(600000); assert(connects == made);
      m.mode = MBIM_CONNECT; run(60000); assert(linkUp && connects > made);
      registered = 4; status(9, 0, 0x80000007); run(5000); assert(!linkUp);
      m.mode = MBIM_CONNECT | MBIM_ROAM; run(60000); assert(linkUp);
      m.mode = MBIM_CONNECT; run(5000); assert(!linkUp && active == 3); }
    fresh(MBIM_LOOK, "", ""); active = 1; run(60000); assert(active == 1 && !connects && !sets);            /* looking only: a session found there is left alone */
    fresh(MBIM_CONNECT, "", ""); deny = 1; run(3600000);            /* refused for an hour: not a storm */
    assert(!linkUp && connects >= 10 && connects < 60);
    deny = 0; run(400000); assert(linkUp);
    fresh(MBIM_CONNECT, "", ""); ready = 6; run(600000); assert(!connects && m.pin_state == 1);
    fresh(MBIM_CONNECT, "", ""); ready = 2; run(600000); assert(!connects && !attached);
    fresh(MBIM_CONNECT, "", ""); mute = 1; run(200000); assert(!m.open && m.tries == 12);
    fresh(MBIM_CONNECT, "", ""); run(20000);
    { uint8_t e[16]; p32(e, 0x80000004); p32(e + 4, 16); p32(e + 8, 0); p32(e + 12, 5); opened = 0; active = 3; mbim_message(&m, e, 16, now); assert(!linkUp); }   /* it forgot us */
    run(20000); assert(linkUp && opened);
    /* The owner looks for networks and chooses one by hand, then lets the modem choose again. */
    for (unsigned split = 0; split < 2; ++split) {
        fresh(MBIM_CONNECT, "", ""); run(20000); assert(linkUp && !scans && !chooses && m.register_mode == 1 && !strcmp(m.operator_now, "00101"));
        fragments = split;
        assert(m.scan == MBIM_SCAN_NONE);
        lookWanted = 1; mbim_scan(&m); mbim_scan(&m); run(3000);
        assert(scans == 1 && m.scan == MBIM_SCAN_DONE && m.found == 3 && linkUp);
        assert(!strcmp(m.operators[0].id, "00101") && !strcmp(m.operators[0].name, "Test Net") && m.operators[0].state == 25 && m.operators[0].signal == 20);
        assert(!strcmp(m.operators[1].id, "46000") && m.operators[1].state == 10 && m.operators[1].signal == 99 &&
               !memcmp(m.operators[1].name, "\xe4\xb8\xad\xe5\x9b\xbd\xe7\xa7\xbb\xe5\x8a\xa8\xf0\x9f\x98\x80", 17));
        assert(!strcmp(m.operators[2].id, "310260") && !strcmp(m.operators[2].name, "Other Net ") && m.operators[2].state == 12 && m.operators[2].signal == 5);
        lookWanted = 0;
        assert(mbim_choose(&m, "1234") == -1 && mbim_choose(&m, "1234567") == -1 && mbim_choose(&m, "12a45") == -1 && m.choice == MBIM_CHOICE_NONE);
        choiceWanted = 1;
        assert(mbim_choose(&m, "46000") == 0 && mbim_choose(&m, "310260") == -1);       /* one at a time */
        run(3000);
        assert(chooses == 1 && lastAction == 1 && !strcmp(lastChosen, "46000") && m.choice == MBIM_CHOICE_TAKEN && m.register_mode == 2 && !strcmp(m.operator_now, "46000"));
        assert(m.registered == 4 && !linkUp);                       /* another country's network: no data there unless the owner allows roaming */
        refuse = 1;
        assert(mbim_choose(&m, "310260") == 0); run(3000);
        assert(chooses == 2 && m.choice == MBIM_CHOICE_REFUSED && m.choice_status == 15 && !strcmp(m.operator_now, "46000") && m.register_mode == 2);
        refuse = 0;
        assert(mbim_choose(&m, "") == 0); run(60000);
        assert(chooses == 3 && lastAction == 0 && !*lastChosen && m.choice == MBIM_CHOICE_TAKEN && m.register_mode == 1 && !strcmp(m.operator_now, "00101") && linkUp);
        choiceWanted = 0;
    }
    /* A scan the modem refuses, then one it never answers (four minutes, and the connection is looked after again), whose answer comes late. */
    fresh(MBIM_CONNECT, "", ""); run(20000); lookWanted = 1; scanFails = 1;
    mbim_scan(&m); run(3000); assert(scans == 1 && m.scan == MBIM_SCAN_FAILED && m.scan_status == 2 && linkUp);
    scanFails = 0; scanSilent = 1;
    mbim_scan(&m); run(200000); assert(scans == 2 && m.scan == MBIM_SCAN_RUNS);
    run(60000); assert(m.scan == MBIM_SCAN_FAILED && m.scan_status == ~0u && linkUp);
    { const uint32_t polls = m.polled; run(60000); assert(m.polled != polls); }
    around(scanTransaction, 0x80000003); run(200); assert(m.scan == MBIM_SCAN_DONE && m.found == 3);
    scanSilent = 0;
    /* With mobile data switched off both still work; nothing else is set. */
    fresh(MBIM_LOOK, "", ""); run(20000); lookWanted = choiceWanted = 1;
    mbim_scan(&m); run(3000); assert(m.scan == MBIM_SCAN_DONE && mbim_choose(&m, "310260") == 0); run(3000);
    assert(m.choice == MBIM_CHOICE_TAKEN && !strcmp(m.operator_now, "310260") && !sets && !connects && !linkUp);
    /* A new start of the modem while a wish is under way: it is asked again. */
    fresh(MBIM_CONNECT, "", ""); run(20000); lookWanted = 1; scanSilent = 1; mbim_scan(&m); run(2000); assert(m.scan == MBIM_SCAN_RUNS && scans == 1);
    opened = 0; active = 3; linkUp = 0; mbim_begin(&m); scanSilent = 0; assert(m.scan == MBIM_SCAN_ASKED); run(20000); assert(scans == 2 && m.scan == MBIM_SCAN_DONE && linkUp);
    /* anything at all from the modem */
    srand(1);
    fresh(MBIM_CONNECT, "", ""); mute = 1; m.say = say;
    for (unsigned n = 0; n < 300000; ++n) {
        uint8_t *b = malloc(400);
        const uint32_t size = 12 + (uint32_t)rand() % 388;
        for (unsigned k = 0; k < 400; ++k) b[k] = (uint8_t)(rand() % 5 ? rand() % 100 : rand());
        static const uint32_t types[] = {0x80000001, 0x80000003, 0x80000004, 0x80000007};
        p32(b, types[rand() % 4]); p32(b + 4, rand() % 10 ? size : (uint32_t)rand()); p32(b + 12, rand() % 3); p32(b + 16, rand() % 3);
        if (size > 48) { memcpy(b + 20, basic, 16); p32(b + 36, rand() % 3 ? 1 + rand() % 16 : 8 + rand() % 2); p32(b + 40, rand() % 2 ? size - 44 : 0); p32(b + 44, size - 48); }
        if (rand() % 8 == 0) for (unsigned k = 52; k + 4 < size; k += 4) p32(b + k, (uint32_t)rand() % 300);
        uint8_t *tight = realloc(b, size);
        m.link = 0; linkUp = 0; m.up = 0;
        m.link = up;
        m.waiting = rand() % 2 ? g(tight + 8) : 0;
        m.scan = rand() % 2 ? MBIM_SCAN_RUNS : MBIM_SCAN_NONE;         /* half of them may be lists of networks */
        m.waiting_for = (uint32_t)rand() % 3; m.choice = rand() % 4 ? MBIM_CHOICE_NONE : MBIM_CHOICE_SENT;
        mbim_message(&m, tight, size, now);
        if (m.up) linkUp = 1;
        free(tight);
    }
    /* packet blocks */
    uint8_t block[4096] = {0};
    for (unsigned n = 28; n < sizeof(block); ++n) block[n] = 0x45;
    ntb_header(block, 1400, 7);
    assert(ntb_packets(block, 1428, packet, 0) == 1 && packets == 1 && packetBytes == 1400);
    assert(ntb_packets(block, 1427, packet, 0) == -1 && ntb_packets(block, 20, packet, 0) == -1);
    p32(block + 12, 0x01535049); assert(ntb_packets(block, 1428, packet, 0) == 0);      /* another session */
    for (unsigned n = 0; n < 300000; ++n) {
        uint8_t *b = malloc(200);
        memset(b, 0x45, 200);
        ntb_header(b, 100, (uint16_t)n);
        for (unsigned k = 0; k < 4; ++k) b[4 + rand() % 60] = (uint8_t)rand();
        const uint32_t size = 1 + (uint32_t)rand() % 200;
        uint8_t *tight = malloc(size); memcpy(tight, b, size);
        (void)ntb_packets(tight, size, packet, 0);
        free(tight); free(b);
    }
    puts("PASS: modem control: looking only, connecting, access points, roaming, refusals, no SIM, PIN, lost session, fragments, networks looked for and chosen, 600000 broken messages");
    return 0;
}
