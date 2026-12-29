// SPDX-License-Identifier: BSD-2-Clause-Patent
// The router's flow control (package/yoga-usb/SurfaceRouterFlow.h) against a sender that counts as the protocol has it, and beside
// UniXNU-sheng's QcomQrtr.c, whose own answer names the sender and resumes nothing. Run by tests/surface-sensors.sh.
#include "SurfaceRouterFlow.h"
extern "C" {
#include "QcomQrtr.h"
}
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using surfaceRouter::Flow;
namespace {
// The sound processor's side: packets to one port of ours counted; the fifth asks for the answer, from the tenth on nothing is sent
// until a RESUME_TX that names our node and that port comes from that port.
struct Sender {
    uint32_t node = 5, port = 0x21, ourNode = 1, ourPort = 0x4002, pending = 0, held = 0, out = 0;
    std::vector<std::vector<uint8_t>> wire;
    void send(uint32_t bytes)
    {
        if (pending >= 10) { ++held; return; }
        std::vector<uint8_t> p(32 + ((bytes + 3) & ~3u));
        Flow::wr(p.data(), 1); Flow::wr(p.data() + 4, 1); Flow::wr(p.data() + 8, node); Flow::wr(p.data() + 12, port);
        Flow::wr(p.data() + 16, ++pending == 5 ? 1 : 0); Flow::wr(p.data() + 20, bytes); Flow::wr(p.data() + 24, ourNode); Flow::wr(p.data() + 28, ourPort);
        wire.push_back(p);
        ++out;
    }
    void hears(const uint8_t *p, uint32_t n)
    {
        if (n < 32 + 12 || Flow::rd(p) != 1 || Flow::rd(p + 4) != 7 || Flow::rd(p + 32) != 7) return;
        if (Flow::rd(p + 24) != node) return;
        if (Flow::rd(p + 36) == ourNode && Flow::rd(p + 40) == ourPort) pending = 0;     // the destination that is resumed
    }
};
Sender *gSender;
std::vector<std::vector<uint8_t>> gOut;
bool gRefuse;
int out(void *, const uint8_t *p, uint32_t n) { if (gRefuse) return -1; gOut.emplace_back(p, p + n); return 0; }
uint32_t gGot;
void got(void *, QcomQrtr *, uint32_t, uint32_t, uint32_t, const uint8_t *, uint32_t) { ++gGot; }

// Thirty packets from the sender; ours is the router with or without the answer of this port. How many arrived.
uint32_t run(bool mended, bool refuseOnce = false)
{
    Sender dsp;
    QcomQrtr q;
    Flow flow = {};
    gSender = &dsp;
    gOut.clear();
    gGot = 0;
    qcom_qrtr_init(&q, 1, out, nullptr);
    qcom_qrtr_set_data_hook(&q, got, nullptr);
    q.remote_node = dsp.node;
    q.hello_sent = q.hello_received = 1;
    for (unsigned n = 0; n < 30; ++n) {
        dsp.send(40 + n);
        for (auto &p : dsp.wire) {
            gRefuse = refuseOnce && n == 4;                 // the link has no room just when the answer is due
            if (mended) flow.seen(p.data(), uint32_t(p.size()));
            assert(!qcom_qrtr_receive(&q, p.data(), uint32_t(p.size())));
            if (mended) flow.turn(q.local_node, [](const uint8_t *b, uint32_t k) { return out(nullptr, b, k); });
            gRefuse = false;
        }
        dsp.wire.clear();
        if (mended) flow.turn(q.local_node, [](const uint8_t *b, uint32_t k) { return out(nullptr, b, k); });     // the next turn of the link
        for (auto &p : gOut) dsp.hears(p.data(), uint32_t(p.size()));
        gOut.clear();
    }
    if (mended) assert(flow.count == 0 && flow.asked == flow.sent && flow.forgotten == 0);
    return gGot;
}
}

int main()
{
    // As the port was: ten packets, then nothing, whatever is asked (builds 1621796 and 9366261).
    assert(run(false) == 10);
    // With the answer as the protocol has it everything arrives, also when the link refused the answer the first time.
    assert(run(true) == 30);
    assert(run(true, true) == 30);

    // The answer's own form: from our port to the sender, naming our node and port.
    Flow f = {};
    uint8_t in[32 + 8] = {};
    Flow::wr(in, 1); Flow::wr(in + 4, 1); Flow::wr(in + 8, 7); Flow::wr(in + 12, 0x33); Flow::wr(in + 16, 1); Flow::wr(in + 20, 8); Flow::wr(in + 24, 1); Flow::wr(in + 28, 0x4002);
    f.seen(in, sizeof(in));
    f.seen(in, sizeof(in));                                 // asked twice before a turn: one answer
    assert(f.count == 1 && f.asked == 2);
    std::vector<uint8_t> sent;
    f.turn(1, [&](const uint8_t *b, uint32_t k) { sent.assign(b, b + k); return 0; });
    assert(sent.size() == 52 && f.count == 0 && f.sent == 1);
    assert(Flow::rd(&sent[0]) == 1 && Flow::rd(&sent[4]) == 7 && Flow::rd(&sent[8]) == 1 && Flow::rd(&sent[12]) == 0x4002 && Flow::rd(&sent[16]) == 0 && Flow::rd(&sent[20]) == 20);
    assert(Flow::rd(&sent[24]) == 7 && Flow::rd(&sent[28]) == 0x33 && Flow::rd(&sent[32]) == 7 && Flow::rd(&sent[36]) == 1 && Flow::rd(&sent[40]) == 0x4002 && Flow::rd(&sent[44]) == 0);

    // Not noted: a packet that does not ask, a control packet, a cut one, another version.
    Flow g = {};
    Flow::wr(in + 16, 0); g.seen(in, sizeof(in));
    Flow::wr(in + 16, 1); Flow::wr(in + 4, 4); g.seen(in, sizeof(in));
    Flow::wr(in + 4, 1); g.seen(in, 31); Flow::wr(in + 20, 9); g.seen(in, sizeof(in));
    Flow::wr(in + 20, 8); Flow::wr(in, 3); g.seen(in, sizeof(in));
    assert(g.count == 0 && g.asked == 0);
    // More senders waiting than the list holds: counted, and the rest still answered.
    Flow::wr(in, 1);
    for (uint32_t n = 0; n < surfaceRouter::kOwedMost + 2; ++n) { Flow::wr(in + 12, 0x40 + n); g.seen(in, sizeof(in)); }
    assert(g.count == surfaceRouter::kOwedMost && g.forgotten == 2);
    unsigned many = 0;
    g.turn(1, [&](const uint8_t *, uint32_t) { return ++many > 2 ? -1 : 0; });      // the link takes two
    assert(g.count == surfaceRouter::kOwedMost - 2 && g.sent == 2 && g.owed[0].port == 0x42);
    puts("PASS surface-router-flow");
    return 0;
}
