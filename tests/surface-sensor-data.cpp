// SPDX-License-Identifier: BSD-2-Clause-Patent
// The light and which side is up (SurfaceSensorData.h) against a model of the audio processor's sensor service.
// Build: c++ -std=c++17 -I package/yoga-usb -I <UniXNU-sheng>/package tests/surface-sensor-data.cpp
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>
static std::string lines;
static int IOLog(const char *f, ...) { char t[1024]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); lines += t; if (getenv("SHOW")) fputs(t, stdout); return 0; }
#include "SurfaceSensorData.h"
using namespace surfaceSensors;
typedef std::vector<uint8_t> Bytes;

static Streams s;
static uint64_t now = 1000;
static std::vector<Bytes> replies;
static std::map<std::string, QshSuid> has;                  // the sensors that are up in the model
static std::map<std::string, bool> on;
static std::map<std::string, unsigned> enabled;             // how often each was switched on
static unsigned requests, full;
static unsigned needWho = 9, needDelivery = 9;              // a sensor core that says something only to who asks this way (9: to anybody)
static std::map<std::string, bool> heard;                   // switched on the way it needs
static std::vector<unsigned> waysSeen;
static Bytes indication(QshSuid from, uint32_t id, const Bytes &e)
{
    uint8_t b[900]; qshpb_writer w; size_t m; qshpb_writer_init(&w, b, sizeof b);
    qshpb_submsg_begin(&w, 1, &m); qshpb_put_fixed64(&w, 1, from.low); qshpb_put_fixed64(&w, 2, from.high); qshpb_submsg_end(&w, m);
    qshpb_submsg_begin(&w, 2, &m); qshpb_put_fixed32(&w, 1, id); qshpb_put_fixed64(&w, 2, 5555); qshpb_put_bytes(&w, 3, e.data(), e.size()); qshpb_submsg_end(&w, m);
    assert(w.err == QSHPB_OK);
    Bytes o = {4, 0, 0, 0x21, 0, 0, 0, 1, 8, 0, 9, 9, 9, 9, 9, 9, 9, 9, 2, 0, 0, 0, 0};
    qsh_wr16(&o[5], uint16_t(16 + w.pos)); qsh_wr16(&o[19], uint16_t(2 + w.pos)); qsh_wr16(&o[21], uint16_t(w.pos)); o.insert(o.end(), b, b + w.pos);
    return o;
}
static void value(const std::string &n, std::vector<float> v)
{
    if (!on[n] || !heard[n]) return;
    uint8_t b[64], p[32]; qshpb_writer w; qshpb_writer_init(&w, b, sizeof b); memcpy(p, v.data(), 4 * v.size()); qshpb_put_bytes(&w, 1, p, 4 * v.size()); qshpb_put_uint64(&w, 2, 3);
    replies.push_back(indication(has[n], 1025, Bytes(b, b + w.pos)));
}
static std::map<std::string, unsigned> refusals;
static std::set<std::string> streams;                     // sensors that give values at a rate and refuse to report changes
static int take(uint32_t node, uint32_t port, const uint8_t *q, uint32_t n)
{
    assert(node == 5 && port == 77); if (full) { --full; return -1; } ++requests;
    replies.push_back({2, q[1], q[2], 0x20, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0});
    qshpb_reader r, t; uint32_t f, w, id = 0; QshSuid to = {}; std::string name; bool rate = false, slow = false; uint64_t who = 7, delivery = 7;
    qshpb_reader_init(&r, q + 12, n - 12);
    while (qshpb_next_field(&r, &f, &w) == QSHPB_OK) {
        if (f == 1) { qshpb_get_submsg(&r, w, &t); assert(!qsh_pb_parse_suid_msg(&t, &to)); }
        else if (f == 2) assert(!qshpb_get_fixed32(&r, w, &id));
        else if (f == 4) { qshpb_get_submsg(&r, w, &t); while (qshpb_next_field(&t, &f, &w) == QSHPB_OK) { const uint8_t *p; size_t k; assert(f == 2 && !qshpb_get_bytes(&t, w, &p, &k)); if (id == 512) name.assign((const char *)p + 2, p[1]); if (id == 513) { rate = k == 5 && (qsh_rd32(p + 1) == 0x40a00000 || qsh_rd32(p + 1) == 0x40000000); slow = qsh_rd32(p + 1) == 0x40000000; } } }
        else if (f == 3) { qshpb_get_submsg(&r, w, &t); while (qshpb_next_field(&t, &f, &w) == QSHPB_OK) assert(!qshpb_get_uint64(&t, w, f == 1 ? &who : &delivery)); }
        else assert(!qshpb_skip(&r, w));
    }
    assert(who <= 1 && delivery <= 1);                      // every request says who asks and how
    const bool right = (needWho == 9 || who == needWho) && (needDelivery == 9 || delivery == needDelivery);
    if (waysSeen.empty() || waysSeen.back() != who * 2 + delivery) waysSeen.push_back(unsigned(who * 2 + delivery));
    if (id == 512) {
        uint8_t b[128]; qshpb_writer o; size_t m; qshpb_writer_init(&o, b, sizeof b); qshpb_put_bytes(&o, 1, (const uint8_t *)name.data(), name.size());
        if (has.count(name)) { qshpb_submsg_begin(&o, 2, &m); qshpb_put_fixed64(&o, 1, has[name].low); qshpb_put_fixed64(&o, 2, has[name].high); qshpb_submsg_end(&o, m); }
        replies.push_back(indication(to, 768, Bytes(b, b + o.pos)));
        return 0;
    }
    for (auto &h : has) if (qsh_suid_eq(h.second, to)) {
        assert(id == 10 || (h.first == "accel" ? id == 513 && rate && !slow : id == 514 || (id == 513 && rate && slow)));      // motion five times a second, a light that streams twice
        // A sensor that does not report changes (this machine's light, build 02de268) answers a request for them with an error and stays off.
        if (id != 10 && h.first != "accel" && (id == 514) == (streams.count(h.first) != 0)) { ++refusals[h.first]; on[h.first] = false; replies.push_back(indication(to, 130, {0x08, 2})); replies.push_back(indication(to, 130, {0x08, 2})); return 0; }
        on[h.first] = id != 10; if (id != 10) ++enabled[h.first]; heard[h.first] = right;
        if (id != 10) replies.push_back(indication(to, 768, {0x0a, 1, 'x'}));       // its settings, not a value
        return 0;
    }
    assert(!"a sensor that is not there"); return 0;
}
static Streams::Wishes wish;
template <typename F> static void run(uint64_t ms, F each) { for (const uint64_t end = now + ms; now < end; now += 20) { std::vector<Bytes> r; r.swap(replies); for (auto &x : r) { Bytes e(x); s.packet(now, e.data(), uint32_t(e.size())); } s.turn(now, wish, take); if (now % 200 == 0) each(); } }
static void run(uint64_t ms) { run(ms, [] {}); }
static bool said(const char *t) { return lines.find(t) != std::string::npos; }
static void fresh() { lines.clear(); replies.clear(); has.clear(); on.clear(); enabled.clear(); heard.clear(); waysSeen.clear(); refusals.clear(); streams.clear(); requests = full = 0; needWho = needDelivery = 9; s = {}; wish = {}; now += 20; }

int main()
{
    fresh(); s.service(400, 5, 77, true, now); run(5000); assert(!requests);                        // not begun
    s.begin(now); run(5000); assert(!requests); s.service(74, 5, 1, true, now); run(1000); assert(!requests);
    s.service(400, 5, 77, true, now); full = 3; run(20000); const unsigned early = requests; assert(early >= 12 && early <= 24);     // asked for again and again: nothing is up yet
    has = {{"ambient_light", {1, 2}}, {"accel", {3, 4}}, {"color", {5, 6}}, {"gyro", {7, 8}}}; run(8000); assert(s.found(Light) && s.found(Motion) && s.found(Colour) && s.resting() && said("accel is there"));
    // What else there is, asked for once by name and only named: the gyroscope here, none of the others.
    assert(s.others == kOtherCount && s.otherThere == 1 && said("also there: gyro") && !said("also there: mag") && s.answers == 4 && s.empty >= kOtherCount - 1);
    const unsigned found = requests; run(20000); assert(requests == found);                         // all there, nobody wants any
    wish = {true, false}; run(1000); assert(on["ambient_light"] && on["color"] && !on["accel"] && !s.lit);

    // The Laptop 8's way: ambient_light speaks, colour says zero. Then silence: asked again every three seconds, and one value each time is enough.
    run(2000, [] { value("ambient_light", {120.5f}); value("color", {0.f, 0, 0}); }); assert(s.lit && s.millilux == 120500 && s.lights == 1 && s.believed == Light);
    run(400, [] { value("ambient_light", {121.0f}); }); assert(s.lights == 1);                       // the same light
    run(400, [] { value("ambient_light", {140.0f}); }); assert(s.lights == 2 && s.millilux == 140000);
    { const unsigned was = enabled["ambient_light"]; run(12000); assert(enabled["ambient_light"] >= was + 3 && enabled["ambient_light"] <= was + 5 && s.lights == 2); }
    run(400, [] { value("ambient_light", {0.f}); value("color", {9.f}); }); assert(s.millilux == 0 && s.lights == 3 && s.believed == Light);       // dark, and still believed
    run(400, [] { value("ambient_light", {-3.f}); }); assert(s.lights == 3);

    // Which side is up, only while wanted; a change needs 0.4 s, flat or shaken says nothing.
    wish.motion = true; run(1000); assert(on["accel"]);
    const auto stand = [](float x, float y, float z, uint64_t ms) { run(ms, [=] { value("accel", {x, y, z}); }); return s.standing.side; };
    assert(stand(0.1f, 9.5f, 2.f, 1000) == Upright && s.turns == 1 && stand(-9.7f, 0.2f, 1.f, 200) == Upright && stand(-9.7f, 0.2f, 1.f, 1000) == LeftUp);
    assert(stand(0.1f, 0.2f, 9.8f, 3000) == LeftUp && stand(-6.8f, 6.8f, 0, 3000) == LeftUp && stand(20.f, 0, 0, 3000) == LeftUp && stand(0, 0, 0, 3000) == LeftUp);
    assert(stand(9.7f, 0.2f, 1.f, 1000) == RightUp && stand(0, -9.7f, 1.f, 1000) == Reversed && stand(0.1f, 7.f, 7.f, 1000) == Upright && said("left edge up") && s.turns == 5);
    wish.motion = false; run(1000); assert(!on["accel"] && on["ambient_light"]);

    // A sleep: everything off; then on again. The service goes and comes with other numbers.
    wish = {}; run(1000); assert(s.resting() && !on["ambient_light"] && !on["color"]);
    wish = {true, true}; run(1000); assert(on["ambient_light"] && on["accel"]);
    s.service(400, 5, 77, false, now); run(1000); assert(!s.port && s.resting() && said("the service is gone"));
    has = {{"ambient_light", {11, 2}}, {"color", {15, 6}}}; on.clear(); s.service(400, 5, 77, true, now); run(8000); assert(on["ambient_light"] && !s.found(Motion));

    // The Pro 11's way: colour speaks, ambient_light says zero.
    fresh(); s.begin(now); has = {{"ambient_light", {1, 2}}, {"color", {5, 6}}}; s.service(400, 5, 77, true, now); wish = {true, false}; run(3000);
    run(1000, [] { value("ambient_light", {0.f}); value("color", {55.f, 1, 2}); }); assert(s.believed == Colour && s.millilux == 55000);
    run(1000, [] { value("ambient_light", {0.f}); value("color", {0.f, 1, 2}); }); assert(s.believed == Colour && !s.millilux);

    // A sensor core that holds back what must not wake a processor it takes to be asleep (the machine, build 1621796: found, switched on, silent). The first
    // way is the one it wants: values at once, and the way stays.
    fresh(); s.begin(now); has = {{"ambient_light", {1, 2}}, {"accel", {3, 4}}}; needWho = 1; needDelivery = 0; s.service(400, 5, 77, true, now); wish = {true, true};
    run(3000); run(2000, [] { value("ambient_light", {33.f}); value("accel", {0.1f, 9.6f, 1.f}); });
    assert(s.settled && s.way == 0 && s.millilux == 33000 && s.standing.side == Upright && said("values come when asked as: application processor, always") && !said("is on and silent"));
    assert(said("ambient_light: packet 1: 1 messages, the first of kinds 768 0 0") && said("accel: packet 2: 1 messages, the first of kinds 1025 0 0") && waysSeen == std::vector<unsigned>{2});
    // One that wants another way: silent for three seconds a way, then the next, until values come; no more changes after that.
    fresh(); s.begin(now); has = {{"ambient_light", {1, 2}}, {"accel", {3, 4}}}; needWho = 1; needDelivery = 1; s.service(400, 5, 77, true, now); wish = {true, true};
    run(20000, [] { value("ambient_light", {33.f}); value("accel", {0.1f, 9.6f, 1.f}); });
    assert(s.settled && s.way == 2 && s.millilux == 33000 && said("is on and silent; asking as: processor 0, without waking") && said("values come when asked as: application processor, without waking"));
    { const unsigned was = s.way; run(20000); assert(s.way == was); }
    // Two sensors silent together go through the ways side by side: each is asked every way, none is skipped.
    fresh(); s.begin(now); has = {{"ambient_light", {1, 2}}, {"accel", {3, 4}}}; needWho = 0; needDelivery = 0; s.service(400, 5, 77, true, now); wish = {true, true};
    run(30000, [] { value("ambient_light", {33.f}); value("accel", {0.1f, 9.6f, 1.f}); });
    assert(s.settled && s.way == 3 && s.millilux == 33000 && s.standing.side == Upright && (waysSeen == std::vector<unsigned>{2, 1, 3, 0}));
    // What comes from a sensor nobody asked is counted and named, four times.
    for (unsigned i = 0; i < 6; ++i) { const Bytes g = indication({90, 91}, 1025, {0x0a, 4, 0, 0, 0x80, 0x3f}); s.packet(now, g.data(), uint32_t(g.size())); }
    assert(s.strays == 6 && said("a packet from a sensor not asked: 1 messages, the first of kinds 1025 0 0"));

    // This machine's way (build 02de268): the light refuses to report its changes, with an error each time it is asked. It is then asked
    // for values at a rate, which it gives; the colour sensor, which refuses both, is asked the one way and the other in turn. Motion as ever.
    fresh(); s.begin(now); s.service(400, 5, 77, true, now); has = {{"ambient_light", {1, 2}}, {"accel", {3, 4}}, {"color", {5, 6}}}; streams = {"ambient_light"};
    run(8000); wish = {true, true}; run(1000); assert(refusals["ambient_light"] == 1 && !on["ambient_light"] && said("ambient_light refuses what was asked (its changes): error 2, said 1 times; next asked for values at a rate"));
    run(4000); assert(on["ambient_light"] && refusals["ambient_light"] == 1 && on["accel"]);
    run(1000, [] { value("ambient_light", {88.f}); value("accel", {0.1f, 9.5f, 2.f}); }); assert(s.lit && s.millilux == 88000 && s.standing.side == Upright && s.source[Light].plain && !s.source[Motion].plain);
    { const unsigned was = enabled["ambient_light"]; run(9000, [] { value("ambient_light", {88.f}); }); assert(enabled["ambient_light"] == was && refusals["ambient_light"] == 1); }      // values keep coming: not asked again
    // A sensor that refuses whatever is asked: both ways in turn, for ever, and no harm to the others.
    fresh(); s.begin(now); s.service(400, 5, 77, true, now); has = {{"ambient_light", {1, 2}}, {"color", {5, 6}}}; wish = {true, false};
    run(8000); streams = {"color"}; run(2000);
    { const unsigned a = refusals["color"]; bool both = false; for (unsigned n = 0; n < 8; ++n) { streams = s.source[Colour].plain ? std::set<std::string>{} : std::set<std::string>{"color"}; run(3100); both = both || s.source[Colour].plain; } assert(refusals["color"] >= a + 6 && both && on["ambient_light"]); }
    run(1000, [] { value("ambient_light", {7.f}); }); assert(s.millilux == 7000);

    // Packets that are not whole, or anything at all.
    { const Bytes g = indication({5, 6}, 1025, {0x0a, 4, 0, 0, 0x80, 0x3f}); for (size_t k = 0; k < g.size(); ++k) { Bytes c(g.begin(), g.begin() + k); s.packet(now, c.data(), uint32_t(k)); Bytes d(g); d[k] ^= 0x41; s.packet(now, d.data(), uint32_t(d.size())); } }
    srand(1); for (unsigned i = 0; i < 20000; ++i) { Bytes r(size_t(rand() % 80)); for (auto &x : r) x = uint8_t(rand()); if (r.size() > 7 && i & 1) { r[0] = 4; r[3] = 0x21; r[4] = 0; r[5] = uint8_t(r.size() - 7); r[6] = 0; } s.packet(now, r.data(), uint32_t(r.size())); }
    puts("PASS: light from whichever sensor has it, asked again when silent; which side is up; off when nobody wants them");
}
