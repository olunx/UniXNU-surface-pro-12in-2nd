// SPDX-License-Identifier: BSD-2-Clause-Patent
// The light and the motion sensor as this port uses them, 2026-12-29 (switch sens): how bright it is around the machine, for macOS's automatic
// brightness, and which side of the tablet is up, for turning the picture. The sensors are the audio processor's (SurfaceSensorFiles.h says
// what it needs before it finds them); this side asks its sensor service (QMI service 400) for them by name, switches on what is wanted
// at the moment, and off again over a sleep and whenever nobody wants it.
//
// Which name the light has differs between Surfaces: the Laptop 8, with the same processor and settings, reports it as "ambient_light" and leaves
// "color" at zero, the Pro 11 the other way round (Omarchy's packages for both, read as facts). Both are listened to, and the one that has ever
// said something above zero is believed. A light sensor that does not say when it changes sends one value for each time it is switched
// on (their package for Dell's XPS 13); one that has been silent for three seconds is therefore asked again.
//
// The messages' form: UniXNU-sheng's QcomQshPb.h and QcomQshAls.h, as in SurfaceSensors.h, the look this grew out of. No floating point, no waiting; a step
// at each turn of the link, on the sound driver's thread. tests/surface-sensor-data.cpp
#pragma once
#include "SurfaceSensors.h"

namespace surfaceSensors {
enum Kind : unsigned { Light, Colour, Motion, Kinds };
enum Side : uint8_t { Unknown, Upright, LeftUp, RightUp, Reversed };        // how the tablet stands: as a laptop does, or on its right side, its left side, its head
constexpr uint32_t kDataPort = 0x4002, kPause = 200, kSilent = 3000, kSoon = 3000, kLater = 60000, kEager = 180000, kHold = 400;
struct Source { const char *name; uint16_t start; };
constexpr uint32_t kRefusal = 130;                          // SNS_STD_MSGID_SNS_STD_ERROR_EVENT
constexpr Source kSources[Kinds] = {{"ambient_light", QSH_MSGID_STD_ON_CHANGE_CFG}, {"color", QSH_MSGID_STD_ON_CHANGE_CFG}, {"accel", QSH_MSGID_STD_SENSOR_CFG}};
// What else the processor may have, asked for by name once each time its service appears and named in the log; nothing is done with
// them. (Build 4ee52ed: the settings were read at last, 3046 calls, and none of the three above was there three minutes later. Omarchy's
// package for the Laptop 8 says the processor looks for its sensors when it starts, so the start after the register is first written
// is the one that tells; this list is so that that start also says what the machine has at all.)
constexpr const char *kOthers[] = {"gyro", "mag", "gravity", "device_orient", "amd", "hall", "proximity", "sar", "pressure", "rgb", "humidity", "sensor_temperature"};
constexpr unsigned kOtherCount = sizeof(kOthers) / sizeof(kOthers[0]);
constexpr uint32_t kCensus = 20000, kAnswer = 1000;
// Who asks, and whether what the sensor says may wake them (sns_client_request_msg.suspend_config: the processor, the delivery). Build 1621796
// on the machine: accel and ambient_light were found and switched on, and not one value came in six minutes; of some eighty questions by
// name six were answered. Until then every request said "processor 0, do not wake" (UniXNU-sheng's form, which works on its tablet). The
// sensor core holds back what must not wake a processor it takes to be asleep, and nothing here tells it that this one is awake. So first
// as Linux's client library asks (the application processor, 1, to be told always, 0), and while a sensor that is on stays silent the
// other forms in turn, until one brings a value; that one is kept.
struct Way { uint8_t who, delivery; const char *name; };
constexpr Way kWays[] = {{1, 0, "application processor, always"}, {0, 1, "processor 0, without waking"}, {1, 1, "application processor, without waking"}, {0, 0, "processor 0, always"}};
constexpr unsigned kWayCount = sizeof(kWays) / sizeof(kWays[0]);

// Which side is up, from what the motion sensor measures at rest: the push of the ground, 9.81 m/s2 upwards, in the axes Android gives a device (x to
// the right of the picture as a laptop shows it, y to its top, z out of the glass). Standing on its right side the left edge is up, and x
// points down: about -9.8. Only a tablet that stands steeper than about 30 degrees says anything; a change needs a clear lead and 0.4 s.
struct Standing {
    Side side, next;
    uint64_t since;
    bool sample(uint64_t now, int32_t x, int32_t y, int32_t z)              // thousandths; true: it stands otherwise than before
    {
        const auto size = [](int32_t v) { return static_cast<uint32_t>(v < 0 ? -v : v); };
        const uint32_t ax = size(x), ay = size(y), az = size(z);
        Side s = side;
        const uint64_t all = uint64_t(ax) * ax + uint64_t(ay) * ay + uint64_t(az) * az;
        if (ax < 40000 && ay < 40000 && az < 40000 && all > 36000000ull && all < 196000000ull) {        // 6 to 14: neither falling nor shaken
            if (uint64_t(ax) * 10 > uint64_t(ay) * 14 && ax > 4900) s = x < 0 ? LeftUp : RightUp;
            else if (uint64_t(ay) * 10 > uint64_t(ax) * 14 && ay > 4900) s = y > 0 ? Upright : Reversed;
        }
        if (s == side) { next = s; return false; }
        if (s != next) { next = s; since = now; return false; }
        if (now - since < kHold) return false;
        side = s;
        return true;
    }
};

struct Streams {
    typedef Look::Send Send;
    struct Wishes { bool light, motion; };
    bool begun;
    uint32_t node, port;
    uint16_t transaction;
    uint64_t since, sent;
    unsigned looked;                                        // the kind asked for by name last
    struct { QshSuid id; bool found, on, plain; uint64_t asked, heard, judged; uint32_t events, samples, errors; int32_t last[3]; } source[Kinds];     // plain: asked for values at a rate, not for changes
    Standing standing;
    uint32_t millilux;                                      // the light as last taken
    bool lit, above;                                        // there has been one; there has been one above zero
    Kind believed;
    uint32_t lights, turns;                                 // new values for whoever passes them on
    uint32_t refused, unread;
    unsigned others;                                        // of kOthers: asked for so far
    uint32_t otherThere, answers, empty;                    // those found; answers by name with a sensor and without
    unsigned way;                                           // of kWays: how requests are made now
    bool settled;                                           // a value has come: the way stays
    uint64_t named;                                         // when the last question by name went out; 0: it has been answered
    uint32_t strays;                                        // what came from a sensor nobody here asked
    uint32_t ways;                                          // changes of the way, for the log
    uint64_t changed;                                       // when the way was last changed
    uint32_t questions, replies, reports;                   // questions by name sent; the service's replies to requests; its reports (answers and values)
    bool census;                                            // the next question by name is for one of kOthers, if one is due

    void begin(uint64_t now) { *this = {}; begun = true; since = now; believed = Light; }
    void service(uint32_t number, uint32_t atNode, uint32_t atPort, bool added, uint64_t now)
    {
        if (!begun || number != kService) return;
        if (!added && atPort != port) return;
        const uint32_t had = port;
        for (auto &s : source) s = {};                      // another service, other numbers
        others = otherThere = 0;
        node = atNode;
        port = added ? atPort : 0;
        since = now;
        if (had != port) IOLog("Surface sensors: the service is %s\n", port ? "there" : "gone");
    }
    bool resting() const { for (const auto &s : source) if (s.on) return false; return true; }
    bool found(Kind k) const { return source[k].found; }

    void turn(uint64_t now, Wishes wish, Send send)
    {
        if (!begun || !port || now - sent < kPause) return;
        for (unsigned k = 0; k < Kinds; ++k) {              // first what is on and should not be, or the other way round
            auto &s = source[k];
            const bool want = s.found && (k == Motion ? wish.motion : wish.light);
            const bool silent = s.on && want && now - s.heard > kSilent && now - s.asked > kSilent;
            if (want == s.on && !silent) continue;
            if (silent && !settled && now - changed > kSilent) {     // on, and nothing has ever come this way: the next one, for every sensor alike
                way = (way + 1) % kWayCount;
                changed = now;
                if (++ways <= 12) IOLog("Surface sensors: %s is on and silent; asking as: %s\n", kSources[k].name, kWays[way].name);
            }
            uint8_t rate[8];
            qshpb_writer w;
            qshpb_writer_init(&w, rate, sizeof(rate));
            // The light is asked for its changes first. Build 02de268: this machine's "ambient_light" and "color" answered that with an
            // error each time (message 130, 59 times in three minutes) while the motion sensor's values came. A sensor that answers so is
            // asked for values at a rate instead, twice a second, and the other way round should that be refused too.
            const uint32_t start = k != Motion && s.plain ? QSH_MSGID_STD_SENSOR_CFG : kSources[k].start;
            if (want && start == QSH_MSGID_STD_SENSOR_CFG) qshpb_put_fixed32(&w, 1, k == Motion ? 0x40a00000 : 0x40000000);     // 5 a second; 2 a second
            if (!ask(send, now, s.id, want ? start : QSH_MSGID_CLIENT_DISABLE_REQ, rate, w.pos)) return;
            if (!silent) IOLog("Surface sensors: %s switched %s\n", kSources[k].name, want ? "on" : "off");
            s.on = want;
            s.asked = now;
            return;
        }
        // By name, again and again: the sensors come up one after the other once the processor has read its settings. One question at a
        // time: a second one to the same service takes the place of the first, and the first's answer never comes.
        // (Build 9366261: with one question a second the three sensors' questions, each due every three seconds, took every turn, and
        // none of kOthers was ever asked: "found 0 of 0 asked". So the two lists take turns.)
        if (named && now - named < kAnswer) return;
        const uint32_t every = now - since < kEager ? kSoon : kLater;
        const bool other = census && others < kOtherCount && now - since > kCensus;
        for (unsigned n = 0; n < Kinds && !other; ++n) {
            const unsigned k = (looked + 1 + n) % Kinds;
            auto &s = source[k];
            if (s.found || (s.asked && now - s.asked < every)) continue;
            uint8_t inner[64];
            qshpb_writer w;
            uint32_t length = 0;
            while (kSources[k].name[length]) ++length;
            qshpb_writer_init(&w, inner, sizeof(inner));
            qshpb_put_bytes(&w, 1, reinterpret_cast<const uint8_t *>(kSources[k].name), length);
            qshpb_put_bool(&w, 2, 0);
            qshpb_put_bool(&w, 3, 1);
            if (!ask(send, now, {QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH}, QSH_MSGID_SUID_REQ, inner, w.pos)) return;
            s.asked = named = now;
            looked = k;
            census = true;
            ++questions;
            return;
        }
        if (others < kOtherCount && now - since > kCensus) {
            uint8_t inner[64];
            qshpb_writer w;
            uint32_t length = 0;
            while (kOthers[others][length]) ++length;
            qshpb_writer_init(&w, inner, sizeof(inner));
            qshpb_put_bytes(&w, 1, reinterpret_cast<const uint8_t *>(kOthers[others]), length);
            qshpb_put_bool(&w, 2, 0);
            qshpb_put_bool(&w, 3, 1);
            if (ask(send, now, {QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH}, QSH_MSGID_SUID_REQ, inner, w.pos)) { ++others; named = now; census = false; ++questions; }
        }
    }
    void packet(uint64_t now, const uint8_t *bytes, uint32_t length)
    {
        if (!begun) return;
        if (length >= 7 && bytes[0] == QSH_QMI_TYPE_RESP) {
            ++replies;
            if (length >= 14 && bytes[7] == 2 && qsh_rd16(bytes + 10) && ++refused <= 8) IOLog("Surface sensors: request %u refused: error %u\n", qsh_rd16(bytes + 1), qsh_rd16(bytes + 12));
            return;
        }
        const uint8_t *body = nullptr;
        size_t n = 0;
        QshEventParsed event;
        if (qsh_qmi_extract_ind_pb(bytes, length, nullptr, &body, &n) || qsh_pb_parse_client_event(body, n, &event)) {
            if (++unread <= 4) IOLog("Surface sensors: a packet of %u bytes that is not understood\n", length);
            return;
        }
        ++reports;
        if (qsh_suid_eq(event.src_suid, {QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH})) {
            named = 0;
            if (event.has_suid_resp && (event.found_suid.low || event.found_suid.high)) { ++answers; name(event); }
            else ++empty;
            return;
        }
        uint32_t kinds[3] = {};
        const unsigned count = messages(body, n, kinds, 3);
        for (unsigned k = 0; k < Kinds; ++k) {
            auto &s = source[k];
            if (!s.found || !qsh_suid_eq(s.id, event.src_suid)) continue;
            if (++s.events <= 4) IOLog("Surface sensors: %s: packet %u: %u messages, the first of kinds %u %u %u, %u bytes\n", kSources[k].name, s.events, count, kinds[0], kinds[1], kinds[2], static_cast<unsigned>(n));
            if (kinds[0] == kRefusal && !event.has_sensor_data) {      // the sensor refuses what was asked: not heard, so that it is asked again
                ++s.errors;
                if (s.judged == s.asked) return;                       // it says so twice for one request
                s.judged = s.asked;
                if (s.errors <= 8 || !(s.errors & (s.errors - 1))) IOLog("Surface sensors: %s refuses what was asked (%s): error %u, said %u times; next asked for %s\n", kSources[k].name, k == Motion || s.plain ? "values at a rate" : "its changes", refusal(body, n), s.errors, k == Motion ? "the same" : s.plain ? "its changes" : "values at a rate");
                if (k != Motion) s.plain = !s.plain;
                return;
            }
            s.heard = now;
            if (!event.has_sensor_data || !event.data_count) return;
            if (!settled) {
                settled = true;
                IOLog("Surface sensors: values come when asked as: %s\n", kWays[way].name);
            }
            for (unsigned i = 0; i < 3; ++i) s.last[i] = i < event.data_count ? milli(event.data_bits[i]) : 0;
            if (++s.samples <= 6 || !(s.samples & (s.samples - 1)))
                IOLog("Surface sensors: %s: value %u: %d %d %d thousandths (%u values, accuracy %u)\n", kSources[k].name, s.samples, s.last[0], s.last[1], s.last[2], event.data_count, event.accuracy);
            if (k == Motion) motion(now, event.data_count); else light(static_cast<Kind>(k));
            return;
        }
        if (++strays <= 4) IOLog("Surface sensors: a packet from a sensor not asked: %u messages, the first of kinds %u %u %u, %u bytes\n", count, kinds[0], kinds[1], kinds[2], static_cast<unsigned>(n));
    }

private:
    // The number in a sensor's refusal (sns_std_error_event.error, the first field of the first event's payload); 0xffff if it is not there.
    static uint32_t refusal(const uint8_t *body, size_t n)
    {
        qshpb_reader r;
        uint32_t f = 0, w = 0;
        qshpb_reader_init(&r, body, n);
        while (qshpb_next_field(&r, &f, &w) == QSHPB_OK) {
            qshpb_reader event;
            if (f != 2u || w != QSHPB_WT_LEN) { if (qshpb_skip(&r, w) != QSHPB_OK) break; continue; }
            if (qshpb_get_submsg(&r, w, &event) != QSHPB_OK) break;
            uint32_t ef = 0, ew = 0;
            while (qshpb_next_field(&event, &ef, &ew) == QSHPB_OK) {
                qshpb_reader payload;
                if (ef != 3u || ew != QSHPB_WT_LEN) { if (qshpb_skip(&event, ew) != QSHPB_OK) return 0xffff; continue; }
                if (qshpb_get_submsg(&event, ew, &payload) != QSHPB_OK) return 0xffff;
                uint32_t pf = 0, pw = 0;
                uint64_t value = 0;
                while (qshpb_next_field(&payload, &pf, &pw) == QSHPB_OK) {
                    if (pf == 1u && pw == QSHPB_WT_VARINT) return qshpb_get_uint64(&payload, pw, &value) == QSHPB_OK ? static_cast<uint32_t>(value) : 0xffff;
                    if (qshpb_skip(&payload, pw) != QSHPB_OK) break;
                }
                return 0xffff;
            }
            break;
        }
        return 0xffff;
    }
    // The kinds of the messages in one packet from a sensor (sns_client_event_msg: each event's msg_id); how many there are.
    static unsigned messages(const uint8_t *body, size_t n, uint32_t *kinds, unsigned most)
    {
        qshpb_reader r;
        uint32_t f = 0, w = 0;
        unsigned count = 0;
        qshpb_reader_init(&r, body, n);
        while (qshpb_next_field(&r, &f, &w) == QSHPB_OK) {
            qshpb_reader event;
            if (f != 2u || w != QSHPB_WT_LEN) { if (qshpb_skip(&r, w) != QSHPB_OK) break; continue; }
            if (qshpb_get_submsg(&r, w, &event) != QSHPB_OK) break;
            uint32_t ef = 0, ew = 0;
            while (qshpb_next_field(&event, &ef, &ew) == QSHPB_OK) {
                uint32_t kind = 0;
                if (ef != 1u || ew != QSHPB_WT_I32) { if (qshpb_skip(&event, ew) != QSHPB_OK) break; continue; }
                if (qshpb_get_fixed32(&event, ew, &kind) != QSHPB_OK) break;
                if (count < most) kinds[count] = kind;
                ++count;
            }
        }
        return count;
    }
    // UniXNU-sheng's qsh_pb_encode_client_req with the suspend_config given: the sensor, the message's kind, who asks and how, the request.
    static size_t request(uint8_t *out, size_t room, QshSuid id, uint32_t message, const uint8_t *inner, size_t length, const Way &how)
    {
        qshpb_writer w;
        size_t sensor = 0, suspend = 0, asked = 0;
        qshpb_writer_init(&w, out, room);
        qshpb_submsg_begin(&w, 1u, &sensor);
        qshpb_put_fixed64(&w, 1u, id.low);
        qshpb_put_fixed64(&w, 2u, id.high);
        qshpb_submsg_end(&w, sensor);
        qshpb_put_fixed32(&w, 2u, message);
        qshpb_submsg_begin(&w, 3u, &suspend);
        qshpb_put_uint64(&w, 1u, how.who);
        qshpb_put_uint64(&w, 2u, how.delivery);
        qshpb_submsg_end(&w, suspend);
        qshpb_submsg_begin(&w, 4u, &asked);
        if (inner && length) qshpb_put_bytes(&w, 2u, inner, length);
        qshpb_submsg_end(&w, asked);
        return w.err == QSHPB_OK ? w.pos : 0u;
    }
    bool ask(Send send, uint64_t now, QshSuid id, uint32_t message, const uint8_t *inner, size_t length)
    {
        uint8_t body[160], packet_[200];
        const size_t n = request(body, sizeof(body), id, message, inner, length, kWays[way]);
        const size_t whole = n ? qsh_qmi_encode_sns_req(packet_, sizeof(packet_), static_cast<uint16_t>(transaction + 1), body, static_cast<uint16_t>(n)) : 0;
        sent = now;
        if (!whole || send(node, port, packet_, static_cast<uint32_t>(whole))) return false;
        ++transaction;
        return true;
    }
    void name(const QshEventParsed &event)
    {
        for (unsigned k = 0; k < Kinds; ++k) {
            if (!Look::same(kSources[k].name, event.suid_data_type) || source[k].found) continue;
            source[k].id = event.found_suid;
            source[k].found = true;
            source[k].asked = source[k].heard = 0;
            IOLog("Surface sensors: %s is there\n", kSources[k].name);
        }
        for (unsigned k = 0; k < kOtherCount; ++k) {
            if (!Look::same(kOthers[k], event.suid_data_type) || otherThere >> k & 1u) continue;
            otherThere |= 1u << k;
            IOLog("Surface sensors: also there: %s\n", kOthers[k]);
        }
    }
    void light(Kind k)
    {
        const int32_t v = source[k].last[0];
        if (v < 0) return;
        if (v && k != believed && (k == Light || !above)) {
            believed = k;
            IOLog("Surface sensors: the light is what %s says\n", kSources[k].name);
        }
        if (k != believed) return;
        above = above || v;
        const uint32_t now_ = static_cast<uint32_t>(v), was = millilux, apart = now_ > was ? now_ - was : was - now_;
        if (lit && (apart < 300 || uint64_t(apart) * 50 < was)) return;      // less than 0.3 lux or 2 %: the same light
        millilux = now_;
        lit = true;
        ++lights;
    }
    void motion(uint64_t now, uint32_t count)
    {
        const auto &s = source[Motion];
        if (count < 3 || !standing.sample(now, s.last[0], s.last[1], s.last[2])) return;
        ++turns;
        static const char *const sides[] = {"not known", "as a laptop", "left edge up", "right edge up", "upside down"};
        if (turns <= 40) IOLog("Surface sensors: the tablet stands %s (%d %d %d)\n", sides[standing.side], s.last[0], s.last[1], s.last[2]);
    }
};
}  // namespace surfaceSensors
