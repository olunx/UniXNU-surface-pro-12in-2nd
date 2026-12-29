// SPDX-License-Identifier: BSD-2-Clause-Patent
// A look at the motion and light sensors (switch peek, bit 4), 2026-12-28. They hang on the audio processor, which reads them itself and
// answers questions about them as one of its services (QMI service 400, over the router link SurfaceAudio.cpp has open). This finds out
// whether that service is there without the files Windows hands the processor for it, which sensors it names, and what they say for half
// a minute; then they are switched off again. Nothing is given to macOS yet.
//
// The messages' form: UniXNU-sheng's QcomQshPb.h and QcomQshAls.h (BSD-2-Clause-Patent, the pinned checkout), whose light sensor works that
// way. All of it runs on the sound driver's thread, a step at each turn of the link, and never waits. tests/surface-sensors.cpp
#pragma once
#include <stdint.h>
#include "QcomQshAls.h"

namespace surfaceSensors {
constexpr uint32_t kService = QSH_SNS_CLIENT_SVC_ID, kPort = 0x4001;
constexpr uint32_t kSettle = 15000, kPatience = 60000, kAnswers = 6000, kListen = 30000, kFarewell = 2000;
struct Wanted { const char *name; uint16_t start; };        // start: how it is switched on; 0: only asked for by name
constexpr Wanted kWanted[] = {
    {"ambient_light", QSH_MSGID_STD_ON_CHANGE_CFG}, {"accel", QSH_MSGID_STD_SENSOR_CFG}, {"device_orient", QSH_MSGID_STD_ON_CHANGE_CFG}, {"gyro", 0}, {"mag", 0}, {"color", 0}, {"rgb", 0},
    {"proximity", 0}, {"hinge_angle", 0}, {"human_presence_detect", 0}, {"ontable_detect", 0}, {"registry", 0}};
constexpr unsigned kCount = sizeof(kWanted) / sizeof(kWanted[0]);
enum Phase : uint8_t { Off, Service, Names, Start, Listen, Stop, Over };

// Thousandths, from the bits of a 32-bit float; no floating point (this is kernel code). Beyond what 32 bits hold: the largest.
inline int32_t milli(uint32_t bits)
{
    const int e = static_cast<int>(bits >> 23 & 0xff) - 127;
    const uint64_t m = uint64_t((bits & 0x7fffff) | 0x800000) * 1000;
    if (e < -11) return 0;
    const uint64_t v = e >= 22 ? 0x7fffffffu : m >> (23 - e);
    const int32_t out = static_cast<int32_t>(v > 0x7fffffffu ? 0x7fffffffu : v);
    return bits >> 31 ? -out : out;
}

struct Look {
    typedef int (*Send)(uint32_t node, uint32_t port, const uint8_t *bytes, uint32_t length);
    Phase phase;
    uint8_t next;                                           // the sensor whose turn it is
    uint16_t transaction;
    uint32_t node, port;                                    // where the service is; port 0: not (yet) announced
    uint64_t since, sent;
    uint32_t announced, answers, refused, unread;
    struct { QshSuid id; bool found, on; uint32_t events, samples; uint64_t said; } sensor[kCount];

    static bool same(const char *a, const char *b) { while (*a && *a == *b) ++a, ++b; return *a == *b; }
    void begin(uint64_t now) { *this = {}; phase = Service; since = now; }

    // The list of services, as the processor announces them.
    void service(uint32_t number, uint32_t instance, uint32_t atNode, uint32_t atPort, bool added)
    {
        if (phase == Off) return;
        if (++announced <= 40) IOLog("Surface look: sensors: service %u (instance %x) %s at %u:%u\n", number, instance, added ? "announced" : "withdrawn", atNode, atPort);
        if (number != kService) return;
        if (added) { node = atNode; port = atPort; }
        else if (atPort == port) port = 0;
    }
    bool ask(Send send, uint64_t now, QshSuid id, uint32_t message, const uint8_t *inner, size_t length)
    {
        uint8_t body[160], packet[200];
        const size_t n = qsh_pb_encode_client_req(body, sizeof(body), id, message, inner, length);
        const size_t whole = n ? qsh_qmi_encode_sns_req(packet, sizeof(packet), static_cast<uint16_t>(transaction + 1), body, static_cast<uint16_t>(n)) : 0;
        sent = now;                                         // one request in 200 ms, a refused one after the same pause again
        if (!whole || send(node, port, packet, static_cast<uint32_t>(whole))) return false;
        ++transaction;
        return true;
    }
    // One step, if one is due. Called at every turn of the link.
    void turn(uint64_t now, Send send)
    {
        if (phase == Off || phase == Over) return;
        if (phase == Service) {
            if (port && now - since >= kSettle) enter(Names, now);
            else if (!port && now - since >= kPatience) {
                IOLog("Surface look: sensors: the processor did not announce the sensor service (%u) within %u s; %u announcements in all. It is likely waiting for its settings, which Windows hands it as files\n",
                      kService, kPatience / 1000, announced);
                phase = Over;
            }
            return;
        }
        if (!port) { IOLog("Surface look: sensors: the service went away\n"); return end(); }
        if (now - sent < 200) return;
        if (phase == Names) {
            if (next < kCount) {
                uint8_t inner[64];
                qshpb_writer w;
                uint32_t n = 0;
                while (kWanted[next].name[n]) ++n;
                qshpb_writer_init(&w, inner, sizeof(inner));
                qshpb_put_bytes(&w, 1, reinterpret_cast<const uint8_t *>(kWanted[next].name), n);
                qshpb_put_bool(&w, 2, 0);                   // the list once, no news of it
                qshpb_put_bool(&w, 3, 1);                   // the default one of a kind
                if (ask(send, now, {QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH}, QSH_MSGID_SUID_REQ, inner, w.pos)) ++next;
                if (next == kCount) since = now;
                return;
            }
            unsigned found = 0;
            for (const auto &s : sensor) found += s.found;
            if (found < kCount && now - since < kAnswers) return;
            IOLog("Surface look: sensors: %u of %u kinds found, %u answers\n", found, kCount, answers);
            if (!found) return end();
            enter(Start, now);
        } else if (phase == Start || phase == Stop) {
            const bool on = phase == Start;
            while (next < kCount && (on ? !sensor[next].found || !kWanted[next].start : !sensor[next].on)) ++next;
            if (next < kCount) {
                uint8_t rate[8];
                qshpb_writer w;
                qshpb_writer_init(&w, rate, sizeof(rate));
                if (on && kWanted[next].start == QSH_MSGID_STD_SENSOR_CFG) qshpb_put_fixed32(&w, 1, 0x40a00000);     // 5 a second
                if (ask(send, now, sensor[next].id, on ? kWanted[next].start : QSH_MSGID_CLIENT_DISABLE_REQ, rate, w.pos)) {
                    sensor[next].on = on;
                    ++next;
                }
                return;
            }
            if (on) enter(Listen, now);
            else if (now - sent >= kFarewell) end();
        } else if (now - since >= kListen) enter(Stop, now);
    }
    // A packet for our port. It is only read here; questions go out in turn().
    void packet(uint64_t now, const uint8_t *bytes, uint32_t length)
    {
        if (phase == Off || phase == Over) return;
        if (length >= 7 && bytes[0] == QSH_QMI_TYPE_RESP) {     // tag 2: result and error
            const bool whole = length >= 14 && bytes[7] == 2;
            if (whole && qsh_rd16(bytes + 10) && ++refused <= 8) IOLog("Surface look: sensors: request %u refused: error %u\n", qsh_rd16(bytes + 1), qsh_rd16(bytes + 12));
            return;
        }
        const uint8_t *body = nullptr;
        size_t n = 0;
        if (qsh_qmi_extract_ind_pb(bytes, length, nullptr, &body, &n)) {
            if (++unread <= 4) IOLog("Surface look: sensors: a packet of %u bytes that is not understood\n", length);
            return;
        }
        qshpb_reader r;
        qshpb_reader_init(&r, body, n);
        QshSuid from = {};
        uint32_t f = 0, w = 0;
        int more;
        while ((more = qshpb_next_field(&r, &f, &w)) == QSHPB_OK) {
            qshpb_reader part;
            if ((f == 1 || f == 2) && w == QSHPB_WT_LEN) {
                if (qshpb_get_submsg(&r, w, &part) != QSHPB_OK) break;
                if (f == 1) { if (qsh_pb_parse_suid_msg(&part, &from)) break; }
                else event(now, from, part);
            } else if (qshpb_skip(&r, w) != QSHPB_OK) break;
        }
        if (more != QSHPB_END && ++unread <= 4) IOLog("Surface look: sensors: an event that is not understood\n");
    }

private:
    void enter(Phase p, uint64_t now) { phase = p; since = now; next = 0; }
    void end()
    {
        for (unsigned i = 0; i < kCount; ++i)
            if (sensor[i].events) IOLog("Surface look: sensors: %s: %u events, %u of them measured values\n", kWanted[i].name, sensor[i].events, sensor[i].samples);
        IOLog("Surface look: sensors: over: %u requests, %u refused, %u answers, %u not understood\n", transaction, refused, answers, unread);
        phase = Over;
    }
    void event(uint64_t now, QshSuid from, qshpb_reader r)
    {
        uint32_t f = 0, w = 0, message = 0;
        const uint8_t *body = nullptr;
        size_t n = 0;
        while (qshpb_next_field(&r, &f, &w) == QSHPB_OK) {
            if (f == 1 && w == QSHPB_WT_I32) { if (qshpb_get_fixed32(&r, w, &message) != QSHPB_OK) return; }
            else if (f == 3 && w == QSHPB_WT_LEN) { if (qshpb_get_bytes(&r, w, &body, &n) != QSHPB_OK) return; }
            else if (qshpb_skip(&r, w) != QSHPB_OK) return;
        }
        if (qsh_suid_eq(from, {QSH_SUID_LOOKUP_LOW, QSH_SUID_LOOKUP_HIGH})) {
            if (message == QSH_MSGID_SUID_EVENT) name(body, n);
            return;
        }
        for (unsigned i = 0; i < kCount; ++i) {
            auto &s = sensor[i];
            if (!s.found || !qsh_suid_eq(s.id, from)) continue;
            ++s.events;
            if (s.events > 6 && now - s.said < 5000) { s.samples += message == QSH_MSGID_STD_SENSOR_EVENT; return; }     // the first ones, then one in five seconds
            s.said = now;
            uint32_t values[4] = {}, count = 0, accuracy = 0;
            if (message == QSH_MSGID_STD_SENSOR_EVENT && read(body, n, values, &count, &accuracy)) {
                ++s.samples;
                IOLog("Surface look: sensors: %s: %d %d %d thousandths (%u values, accuracy %u)\n", kWanted[i].name, milli(values[0]), milli(values[1]), milli(values[2]), count, accuracy);
            } else {
                uint8_t b[12] = {};
                for (size_t k = 0; k < n && k < sizeof(b); ++k) b[k] = body[k];
                IOLog("Surface look: sensors: %s: event %u, %u bytes: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", kWanted[i].name, message, static_cast<unsigned>(n), b[0], b[1],
                      b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11]);
            }
            return;
        }
    }
    // The answer to a question by name: the name, then the numbers of the sensors of that kind.
    void name(const uint8_t *body, size_t n)
    {
        qshpb_reader r, part;
        qshpb_reader_init(&r, body, n);
        const uint8_t *text = nullptr;
        size_t length = 0;
        QshSuid first = {};
        uint32_t f = 0, w = 0, many = 0;
        while (qshpb_next_field(&r, &f, &w) == QSHPB_OK) {
            if (f == 1 && w == QSHPB_WT_LEN) { if (qshpb_get_bytes(&r, w, &text, &length) != QSHPB_OK) return; }
            else if (f == 2 && w == QSHPB_WT_LEN) {
                QshSuid id = {};
                if (qshpb_get_submsg(&r, w, &part) != QSHPB_OK || qsh_pb_parse_suid_msg(&part, &id)) return;
                if (!many++) first = id;
            } else if (qshpb_skip(&r, w) != QSHPB_OK) return;
        }
        for (unsigned i = 0; i < kCount; ++i) {
            const char *s = kWanted[i].name;
            size_t k = 0;
            while (k < length && s[k] && static_cast<uint8_t>(s[k]) == text[k]) ++k;
            if (!length || k != length || s[k]) continue;
            ++answers;
            if (many) { sensor[i].id = first; sensor[i].found = true; }
            IOLog("Surface look: sensors: %s: %u of them\n", s, many);
            return;
        }
    }
    static bool read(const uint8_t *body, size_t n, uint32_t values[4], uint32_t *count, uint32_t *accuracy)
    {
        qshpb_reader r;
        qshpb_reader_init(&r, body, n);
        uint32_t f = 0, w = 0;
        int more;
        while ((more = qshpb_next_field(&r, &f, &w)) == QSHPB_OK) {
            if (f == 1 && w == QSHPB_WT_LEN) {              // packed, or one by one below
                const uint8_t *p = nullptr;
                size_t bytes = 0;
                if (qshpb_get_bytes(&r, w, &p, &bytes) != QSHPB_OK || bytes % 4) return false;
                for (size_t k = 0; k < bytes; k += 4) { if (*count < 4) values[*count] = qsh_rd32(p + k); ++*count; }
            } else if (f == 1 && w == QSHPB_WT_I32) {
                uint32_t v = 0;
                if (qshpb_get_fixed32(&r, w, &v) != QSHPB_OK) return false;
                if (*count < 4) values[*count] = v;
                ++*count;
            } else if (f == 2 && w == QSHPB_WT_VARINT) {
                uint64_t v = 0;
                if (qshpb_get_uint64(&r, w, &v) != QSHPB_OK) return false;
                *accuracy = static_cast<uint32_t>(v);
            } else if (qshpb_skip(&r, w) != QSHPB_OK) return false;
        }
        return more == QSHPB_END && *count;
    }
};
}  // namespace surfaceSensors
