// SPDX-License-Identifier: MIT
// package/yoga-cdc (YogaUsbConsole.cpp and qcom-dwc3.c) against a model of the controller and of a host at the other end of the cable: the port
// changes from host to device, the host numbers and sets it up and opens the serial port, and the log arrives whole, again after a new plug-in.
// Arguments: 0 the whole way; 1 something is plugged into the port: nothing may be written; 2 the switch is off. Run by tests/usb-log.sh.
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
typedef int wait_result_t; typedef void *thread_t; typedef unsigned IOOptionBits; typedef uint64_t IOByteCount;
enum { kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10, kIOMapWriteCombineCache = 0x400, kIOMemoryMapperNone = 0x800, kIOReturnSuccess = 0, KERN_SUCCESS = 0 };
void *kernel_task;
constexpr uint64_t kBus = 0x900000000ull, kCore = 0x0a800000;
uint8_t *arenaAt; uint64_t arenaBytes;
struct IOBufferMemoryDescriptor {
    static IOBufferMemoryDescriptor *inTaskWithOptions(void *, IOOptionBits, uint64_t bytes, uint64_t align) { arenaAt = static_cast<uint8_t *>(aligned_alloc(align, bytes)); arenaBytes = bytes; return new IOBufferMemoryDescriptor; }
    int prepare() { return 0; }
    uint64_t getPhysicalSegment(uint64_t, IOByteCount *length, IOOptionBits) { *length = arenaBytes; return kBus; }
    void *getBytesNoCopy() { return arenaAt; }
};
std::string lines; unsigned mode; bool on = true;
void IOLog(const char *f, ...) { char t[512]; va_list a; va_start(a, f); vsnprintf(t, sizeof t, f, a); va_end(a); lines += t; }
extern "C" bool PE_parse_boot_argn(const char *n, void *v, unsigned) { if (strcmp(n, "surface-ulog") || !on) return false; *static_cast<unsigned *>(v) = 1; return true; }
extern "C" bool PE_parse_boot_arg_str(const char *, char *, unsigned) { return false; }
struct Done {};
[[noreturn]] void thread_terminate(thread_t) { throw Done(); }
thread_t current_thread() { return nullptr; }
void (*body)(void *, wait_result_t);
int kernel_thread_start(void (*f)(void *, wait_result_t), void *, thread_t *) { body = f; return 0; }
void thread_deallocate(thread_t) {}
uint64_t fakeNow;

// ---- the controller and the host at the other end --------------------------------------------------------------------------------------
std::map<uint64_t, uint32_t> regs; unsigned writes;
struct Trb { uint8_t *at; bool armed; } trb[10];
uint32_t eventAt, eventsWaiting;
uint8_t *fromBus(uint64_t bus) { assert(bus >= kBus && bus < kBus + arenaBytes); return arenaAt + (bus - kBus); }
uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
void event(uint32_t e) { uint8_t *base = fromBus(regs[kCore + 0xc400] | uint64_t(regs[kCore + 0xc404]) << 32); memcpy(base + eventAt, &e, 4); eventAt = (eventAt + 4) % 4096; eventsWaiting += 4; }
uint32_t model_rd(uint64_t a)
{
    if (a == kCore + 0x24) return !(regs[kCore + 0x20] & 1);                                       // the host side has stopped
    if (a == kCore + 0xc70c) return regs[kCore + 0xc704] >> 31 ? 0 : 1u << 22;                     // the device side has stopped; link on, high speed
    if (a == kCore + 0xc40c) return eventsWaiting;
    return regs.count(a) ? regs[a] : 0;
}
void model_wr(uint64_t a, uint32_t v)
{
    ++writes;
    if (a == kCore + 0xc704) v &= ~(1u << 30);                                                      // the device reset ends by itself
    if (a == kCore + 0xc40c) { assert(v <= eventsWaiting); eventsWaiting -= v; return; }
    if (a >= kCore + 0xc800 && a < kCore + 0xc8a0 && (a & 15) == 12 && (v >> 10 & 1)) {            // an endpoint command
        const unsigned ep = (a - kCore - 0xc800) / 16, command = v & 15;
        if (command == 6) trb[ep] = {fromBus(uint64_t(regs[a - 8]) | uint64_t(regs[a - 4]) << 32), true};
        if (command == 8) trb[ep].armed = false;
        v = (v & 0xffff & ~(1u << 10) & ~(1u << 15)) | (ep + 1) << 16;
    }
    regs[a] = v;
}
extern "C" bool yoga_safe_mmio_rd32(const volatile uint32_t *a, uint32_t *v, uint64_t *) { *v = model_rd(uint64_t(a)); return true; }
extern "C" uintptr_t yoga_cdc_map_mmio(uintptr_t base, size_t) { return base; }
extern "C" bool surface_usb_input_controller(unsigned *index, uint64_t *physical) { *index = 1; *physical = kCore; return true; }
std::vector<uint8_t> text, got, reply;
extern "C" size_t yoga_bootlog_read(uint64_t *cursor, uint8_t *out, size_t room)
{
    size_t n = 0;
    while (*cursor < text.size() && n < room) out[n++] = text[(*cursor)++];
    return n;
}
const std::vector<std::vector<uint8_t>> setups = {
    {0x80, 6, 0, 1, 0, 0, 18, 0}, {0, 5, 5, 0, 0, 0, 0, 0}, {0x80, 6, 0, 2, 0, 0, 67, 0}, {0, 9, 1, 0, 0, 0, 0, 0}, {0x21, 0x22, 1, 0, 0, 0, 0, 0}};
size_t nextSetup; bool connected; unsigned plugs; std::vector<std::vector<uint8_t>> replies;
void complete(unsigned ep)
{
    uint32_t control = get32(trb[ep].at + 12) & ~1u, none = 0;
    memcpy(trb[ep].at + 12, &control, 4);
    memcpy(trb[ep].at + 8, &none, 4);
    trb[ep].armed = false;
    event(ep << 1 | 1u << 6);
}
void host()
{
    if (!(regs[kCore + 0xc704] >> 31)) return;                                                      // not running as a device
    if (!connected) { connected = true; ++plugs; nextSetup = 0; got.clear(); event(1 | 2u << 8); return; }
    for (unsigned ep : {0u, 1u, 5u}) {
        if (!trb[ep].armed) continue;
        uint8_t *data = fromBus(get32(trb[ep].at) | uint64_t(get32(trb[ep].at + 4)) << 32);
        const uint32_t kind = get32(trb[ep].at + 12) >> 4 & 63, length = get32(trb[ep].at + 8) & 0xffffff;
        assert(get32(trb[ep].at + 12) & 1);
        if (ep == 0 && kind == 2) {                                                                 // waiting for a request
            if (nextSetup == setups.size()) continue;
            memcpy(data, setups[nextSetup++].data(), 8);
            complete(0);
            event(1u << 1 | 3u << 6);                                                               // the host goes on to the next stage
        } else if (ep == 1 && kind == 5) {                                                          // the answer
            replies.push_back(std::vector<uint8_t>(data, data + length));
            complete(1);
            event(0u << 1 | 3u << 6);
        } else if (ep == 5) {
            assert(kind == 1 && nextSetup == setups.size());
            got.insert(got.end(), data, data + length);
            complete(5);
        } else complete(ep);                                                                        // a status stage
        return;
    }
}
uint64_t turns;
bool inPanic;
uint64_t model_tick() { fakeNow += 96; if (inPanic && fakeNow % (96 * 500) == 0) host(); return fakeNow; }
void IOSleep(unsigned);
#include "console.h"
void IOSleep(unsigned)
{
    if (++turns >= 400000) { fprintf(stderr, "stuck: plugs=%u requests=%zu bytes=%zu: %s", plugs, nextSetup, got.size(), lines.c_str()); abort(); }
    host();
    if (plugs == 1 && got.size() > 10000) {                                                         // pulled out and plugged in again
        for (auto &t : trb) t.armed = false;
        connected = false;
        event(1 | 1u << 8);
    }
    if (plugs == 2 && got == text) active = false;
}

int main(int, char **argv)
{
    mode = unsigned(atoi(argv[1]));
    for (unsigned n = 0; n < 60000; ++n) text.push_back(uint8_t("0123456789abcdef\n"[n % 17] ^ (n >> 9 & 1)));
    regs[kCore] = 0x01100020; regs[kCore + 4] = 2u << 24; regs[kCore + 0x20] = 1; regs[kCore + 0x420] = mode == 1 ? 0x2e1 : 0x2a0; regs[kCore + 0x430] = 0x2a0;
    regs[kCore + 0xc110] = 0x101005; regs[kCore + 0xc120] = 0x3331200a; regs[kCore + 0xc200] = 0x40102400; regs[kCore + 0xf8810] = 0x10;
    on = mode != 2;
    yoga_cdc_start();
    if (mode) {
        assert(!writes && !body && !yoga_cdc_active() && !yoga_cdc_panic());
        assert(mode == 2 ? lines.empty() : lines.find("in use as a host") != std::string::npos);
        return 0;
    }
    assert(body && yoga_cdc_active() && !(regs[kCore + 0x20] & 1) && (regs[kCore + 0xc110] >> 12 & 3) == 2 && (regs[kCore + 0xc704] >> 31));
    assert((regs[kCore + 0xc700] & 7) == 0 && (regs[kCore + 0xf8810] >> 20 & 1) && (regs[kCore + 0xf8810] >> 28 & 1));  // high speed; told that a host supplies power
    try { body(nullptr, 0); assert(false); } catch (Done &) {}
    assert(plugs == 2 && got == text && (regs[kCore + 0xc700] >> 3 & 0x7f) == 5);
    assert(replies.size() == 4 && replies[2].size() == 18 && replies[2][8] == 0x09 && replies[2][9] == 0x12 && replies[2][10] == 0x6d && replies[2][11] == 0x31 && replies[3].size() == 67);
    assert(lines.find("port opened") != std::string::npos && lines.find("controller 1 is a serial device now") != std::string::npos);
    // The system goes down with lines not yet sent: they still go out.
    for (unsigned n = 0; n < 3000; ++n) text.push_back(uint8_t('!' + n % 90));
    active = true; inPanic = true;
    const bool sent = yoga_cdc_panic();
    if (!sent || got != text) fprintf(stderr, "sent=%d got=%zu of %zu ready=%d armed=%d%d%d waiting=%u\n", sent, got.size(), text.size(), qdwc3_ready(&gadget, 0), trb[0].armed, trb[1].armed, trb[5].armed, eventsWaiting);
    assert(sent && got == text);
    puts("PASS: USB log: host to device, numbered and set up, whole log, again after a new plug-in, the rest when the system goes down; refused while in use");
}
