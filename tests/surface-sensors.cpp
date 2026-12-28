// SPDX-License-Identifier: BSD-2-Clause-Patent
// The look at the sensors (SurfaceSensors.h) against a model of the audio processor's sensor service.
// Build: c++ -std=c++17 -I <UniXNU-sheng>/package -I package/yoga-usb tests/surface-sensors.cpp
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
static std::string lines;
static int IOLog(const char *f, ...) { char t[1024]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); lines += t; return 0; }
#include "SurfaceSensors.h"
using namespace surfaceSensors;

typedef std::vector<uint8_t> Bytes;
static Look look;
static uint64_t now;
static std::vector<Bytes> replies;
static unsigned requests, on, refuse, full;
static bool deaf;
static bool lit, moving;
static QshSuid idOf(const std::string &n) { return n == "ambient_light" ? QshSuid{11, 12} : n == "accel" ? QshSuid{21, 22} : QshSuid{31, 32}; }
static bool have(const std::string &n) { return n == "ambient_light" || n == "accel" || n == "gyro"; }

static Bytes indication(QshSuid from, std::vector<std::pair<uint32_t, Bytes>> events)
{
    uint8_t b[900]; qshpb_writer w; size_t m;
    qshpb_writer_init(&w, b, sizeof b);
    qshpb_submsg_begin(&w, 1, &m); qshpb_put_fixed64(&w, 1, from.low); qshpb_put_fixed64(&w, 2, from.high); qshpb_submsg_end(&w, m);
    for (auto &e : events) { qshpb_submsg_begin(&w, 2, &m); qshpb_put_fixed32(&w, 1, e.first); qshpb_put_fixed64(&w, 2, 5555); qshpb_put_bytes(&w, 3, e.second.data(), e.second.size()); qshpb_submsg_end(&w, m); }
    assert(w.err == QSHPB_OK);
    Bytes o = {4, 0, 0, 0x21, 0, 0, 0, 1, 8, 0, 9, 9, 9, 9, 9, 9, 9, 9, 2, 0, 0, 0, 0};
    qsh_wr16(&o[5], uint16_t(11 + 5 + w.pos)); qsh_wr16(&o[19], uint16_t(2 + w.pos)); qsh_wr16(&o[21], uint16_t(w.pos));
    o.insert(o.end(), b, b + w.pos);
    return o;
}
static Bytes values(std::vector<float> v)
{
    uint8_t b[64], p[32]; qshpb_writer w; qshpb_writer_init(&w, b, sizeof b);
    memcpy(p, v.data(), 4 * v.size()); qshpb_put_bytes(&w, 1, p, 4 * v.size()); qshpb_put_uint64(&w, 2, 3);
    return Bytes(b, b + w.pos);
}
static int take(uint32_t node, uint32_t port, const uint8_t *q, uint32_t n)
{
    assert(node == 5 && port == 77);
    if (full) { --full; return -1; }
    ++requests;
    assert(q[0] == 0 && qsh_rd16(q + 3) == 0x20 && qsh_rd16(q + 5) == n - 7 && q[7] == 1 && qsh_rd16(q + 10) == n - 12);
    if (refuse) { --refuse; replies.push_back({2, q[1], q[2], 0x20, 0, 7, 0, 2, 4, 0, 1, 0, 45, 0}); return 0; }
    replies.push_back({2, q[1], q[2], 0x20, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0});
    if (deaf) return 0;
    qshpb_reader r, s; uint32_t f, w, id = 0; QshSuid to = {}; std::string name; uint32_t rate = 0;
    qshpb_reader_init(&r, q + 12, n - 12);
    while (qshpb_next_field(&r, &f, &w) == QSHPB_OK) {
        if (f == 1) { qshpb_get_submsg(&r, w, &s); assert(!qsh_pb_parse_suid_msg(&s, &to)); }
        else if (f == 2) assert(w == QSHPB_WT_I32 && !qshpb_get_fixed32(&r, w, &id));
        else if (f == 4) {
            qshpb_get_submsg(&r, w, &s);
            while (qshpb_next_field(&s, &f, &w) == QSHPB_OK) {
                const uint8_t *p; size_t k; assert(f == 2 && !qshpb_get_bytes(&s, w, &p, &k));
                if (id == 512) { assert(p[0] == 0x0a); name.assign((const char *)p + 2, p[1]); }
                if (id == 513) { assert(k == 5 && p[0] == 0x0d); rate = qsh_rd32(p + 1); }
            }
        } else assert(f == 3 && !qshpb_skip(&r, w));
    }
    if (id == 512) {
        assert(qsh_suid_eq(to, {QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH}));
        uint8_t b[128]; qshpb_writer o; size_t m; qshpb_writer_init(&o, b, sizeof b);
        qshpb_put_bytes(&o, 1, (const uint8_t *)name.data(), name.size());
        if (have(name)) { const QshSuid i = idOf(name); qshpb_submsg_begin(&o, 2, &m); qshpb_put_fixed64(&o, 1, i.low); qshpb_put_fixed64(&o, 2, i.high); qshpb_submsg_end(&o, m); }
        replies.push_back(indication(to, {{768, Bytes(b, b + o.pos)}}));
    } else if (id == 10) { --on; if (to.low == 11) lit = false; else moving = false; }
    else {
        ++on;
        if (to.low == 11) { assert(id == 514); lit = true; }
        else { float v; memcpy(&v, &rate, 4); assert(to.low == 21 && id == 513 && v == 5.0f); moving = true; }
        replies.push_back(indication(to, {{768, {0x0a, 1, 'x'}}}));
    }
    return 0;
}
static void run(uint64_t ms)
{
    for (const uint64_t end = now + ms; now < end; now += 20) {
        for (auto &r : replies) { std::vector<uint8_t> exact(r); look.packet(now, exact.data(), uint32_t(exact.size())); }
        replies.clear();
        if (moving && now % 200 == 0) replies.push_back(indication(idOf("accel"), {{1025, values({0.05f, -9.81f, 1.0f})}}));
        if (lit && now % 4000 == 0) replies.push_back(indication(idOf("ambient_light"), {{1025, values({123.5f, 0})}, {1025, values({124.5f, 0})}}));
        look.turn(now, take);
    }
}
static bool said(const char *t) { return lines.find(t) != std::string::npos; }
static void fresh() { lines.clear(); replies.clear(); requests = on = refuse = full = 0; deaf = lit = moving = false; now += 1000; look.begin(now); }
static uint32_t bits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

int main()
{
    assert(milli(bits(0)) == 0 && milli(bits(1)) == 1000 && milli(bits(-9.81f)) == -9810 && milli(bits(0.0005f)) == 0 && milli(bits(123.5f)) == 123500 && milli(bits(1e9f)) == 0x7fffffff);
    assert(milli(bits(-1e30f)) == -0x7fffffff && milli(bits(0.25f)) == 250 && milli(bits(2000000.f)) == 2000000000 && milli(bits(0.001f)) == 1 && milli(0x7f800000) == 0x7fffffff);

    // Not begun: nothing is sent or said.
    look = {}; look.service(kService, 1, 5, 77, true); run(100000);
    assert(!requests && lines.empty());

    // The service never comes.
    fresh(); look.service(64, 1, 5, 3, true); run(59000); assert(look.phase == Service); run(2000);
    assert(look.phase == Over && !requests && said("service 64") && said("did not announce the sensor service (400)"));

    // The whole way: the names, two switched on, values, both off again. Two requests find the line full and go again.
    fresh(); run(3000); look.service(kService, 1, 5, 77, true); full = 2; run(10000); assert(!requests); run(8000);
    assert(on == 0 && said("ambient_light: 1 of them") && said("gyro: 1 of them") && said("hinge_angle: 0 of them"));
    run(5000); assert(on == 2 && look.phase == Listen); run(26000); assert(on == 2);
    run(8000);
    assert(on == 0 && look.phase == Over && requests == kCount + 4);
    assert(said("3 of 12 kinds found, 12 answers") && said("accel: 50 -9810 1000 thousandths (3 values, accuracy 3)") && said("ambient_light: 123500 0 0 thousandths") && said("accel: event 768, 3 bytes: 0a 01 78"));
    unsigned count = 0;
    for (size_t at = 0; (at = lines.find("accel: 50", at)) != std::string::npos; ++at) ++count;
    assert(count >= 9 && count <= 13);                             // six at once and one in five seconds, not 150
    assert(look.sensor[1].samples > 140 && look.sensor[0].samples >= 14 && said("over: 16 requests, 0 refused"));

    // Requests refused; a service that takes them and answers nothing; one that goes away while the sensors are on.
    fresh(); look.service(kService, 1, 5, 77, true); refuse = 100; run(60000);
    assert(look.phase == Over && requests == kCount && said("refused: error 45") && said("0 of 12 kinds found"));
    fresh(); look.service(kService, 1, 5, 77, true); deaf = true; run(60000);
    assert(look.phase == Over && requests == kCount && said("0 of 12 kinds found, 0 answers"));
    fresh(); look.service(kService, 1, 5, 77, true); run(30000); assert(look.phase == Listen); look.service(kService, 1, 5, 77, false); const unsigned before = requests; run(60000);
    assert(look.phase == Over && requests == before && said("went away"));

    // Damaged packets, every length and every bit of a good one: nothing is read past the end (the sanitizer says so).
    fresh(); look.service(kService, 1, 5, 77, true); run(30000);
    const Bytes good = indication(idOf("accel"), {{1025, values({1, 2, 3})}});
    for (size_t n = 0; n < good.size(); ++n) { Bytes b(good.begin(), good.begin() + long(n)); b.shrink_to_fit(); look.packet(now, b.data(), uint32_t(n)); }
    for (size_t n = 0; n < good.size() * 8; ++n) { Bytes b(good); b[n / 8] ^= uint8_t(1 << n % 8); look.packet(now, b.data(), uint32_t(b.size())); }
    puts("PASS: sensors: no service, the whole look with values, a full line, refusals, silence, a service that goes, damaged packets");
}
