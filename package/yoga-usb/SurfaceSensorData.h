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
constexpr Source kSources[Kinds] = {{"ambient_light", QSH_MSGID_STD_ON_CHANGE_CFG}, {"color", QSH_MSGID_STD_ON_CHANGE_CFG}, {"accel", QSH_MSGID_STD_SENSOR_CFG}};
// What else the processor may have, asked for by name once each time its service appears and named in the log; nothing is done with
// them. (Build 4ee52ed: the settings were read at last, 3046 calls, and none of the three above was there three minutes later. Omarchy's
// package for the Laptop 8 says the processor looks for its sensors when it starts, so the start after the register is first written
// is the one that tells; this list is so that that start also says what the machine has at all.)
constexpr const char *kOthers[] = {"gyro", "mag", "gravity", "device_orient", "amd", "hall", "proximity", "sar", "pressure", "rgb", "humidity", "sensor_temperature"};
constexpr unsigned kOtherCount = sizeof(kOthers) / sizeof(kOthers[0]);
constexpr uint32_t kCensus = 20000;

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
    struct { QshSuid id; bool found, on; uint64_t asked, heard; uint32_t events, samples; int32_t last[3]; } source[Kinds];
    Standing standing;
    uint32_t millilux;                                      // the light as last taken
    bool lit, above;                                        // there has been one; there has been one above zero
    Kind believed;
    uint32_t lights, turns;                                 // new values for whoever passes them on
    uint32_t refused, unread;
    unsigned others;                                        // of kOthers: asked for so far
    uint32_t otherThere, answers, empty;                    // those found; answers by name with a sensor and without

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
            uint8_t rate[8];
            qshpb_writer w;
            qshpb_writer_init(&w, rate, sizeof(rate));
            if (want && kSources[k].start == QSH_MSGID_STD_SENSOR_CFG) qshpb_put_fixed32(&w, 1, 0x40a00000);     // 5 a second
            if (!ask(send, now, s.id, want ? kSources[k].start : QSH_MSGID_CLIENT_DISABLE_REQ, rate, w.pos)) return;
            if (!silent) IOLog("Surface sensors: %s switched %s\n", kSources[k].name, want ? "on" : "off");
            s.on = want;
            s.asked = now;
            return;
        }
        // By name, again and again: the sensors come up one after the other once the processor has read its settings.
        const uint32_t every = now - since < kEager ? kSoon : kLater;
        for (unsigned n = 0; n < Kinds; ++n) {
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
            s.asked = now;
            looked = k;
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
            if (ask(send, now, {QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH}, QSH_MSGID_SUID_REQ, inner, w.pos)) ++others;
        }
    }
    void packet(uint64_t now, const uint8_t *bytes, uint32_t length)
    {
        if (!begun) return;
        if (length >= 7 && bytes[0] == QSH_QMI_TYPE_RESP) {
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
        if (qsh_suid_eq(event.src_suid, {QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH})) {
            if (event.has_suid_resp && (event.found_suid.low || event.found_suid.high)) { ++answers; name(event); }
            else ++empty;
            return;
        }
        for (unsigned k = 0; k < Kinds; ++k) {
            auto &s = source[k];
            if (!s.found || !qsh_suid_eq(s.id, event.src_suid)) continue;
            ++s.events;
            s.heard = now;
            if (!event.has_sensor_data || !event.data_count) return;
            for (unsigned i = 0; i < 3; ++i) s.last[i] = i < event.data_count ? milli(event.data_bits[i]) : 0;
            if (++s.samples <= 6 || !(s.samples & (s.samples - 1)))
                IOLog("Surface sensors: %s: value %u: %d %d %d thousandths (%u values, accuracy %u)\n", kSources[k].name, s.samples, s.last[0], s.last[1], s.last[2], event.data_count, event.accuracy);
            if (k == Motion) motion(now, event.data_count); else light(static_cast<Kind>(k));
            return;
        }
    }

private:
    bool ask(Send send, uint64_t now, QshSuid id, uint32_t message, const uint8_t *inner, size_t length)
    {
        uint8_t body[160], packet_[200];
        const size_t n = qsh_pb_encode_client_req(body, sizeof(body), id, message, inner, length);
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
