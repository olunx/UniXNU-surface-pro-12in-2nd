// SPDX-License-Identifier: BSD-2-Clause-Patent
// The files the audio processor's sensor part is served (SurfaceSensorFiles.h) against a model of that processor: it reads the message, finds
// the buffers through the page's addresses as the real one does, and calls back for files. Build: c++ -std=c++17 -I package/yoga-usb tests/surface-sensor-files.cpp
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "SurfaceSensorFiles.h"
using namespace surfaceSensorFiles;
typedef std::vector<uint8_t> Bytes;

static std::string said;
static void say(const char *w, const char *n, int64_t a, int64_t b) { char t[300]; snprintf(t, sizeof t, "%s [%s] %lld %lld\n", w, n, (long long)a, (long long)b); said += t; if (getenv("SHOW")) fputs(t, stdout); }
static size_t held;
static Memory memory = {[](size_t n) { held += n; return malloc(n); }, [](void *p, size_t n) { held -= n; free(p); }};
alignas(4096) static uint8_t arena[kArena];
static constexpr uint64_t kPlace = 0x92870000;
static Store store;
static Session s;
static uint64_t now = 1000;
static bool full;                                           // the line takes nothing
static std::vector<Bytes> line;                             // messages for the processor
static bool sendTo(void *c, const uint8_t *b, uint32_t n) { assert(c == &line && n == 40); if (full) return false; line.push_back({b, b + n}); return true; }

static uint32_t r32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t r64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
struct Seen { uint32_t handle, method, in, out; uint64_t context; std::vector<std::pair<uint8_t *, uint32_t>> buffer; };
static uint8_t *reach(uint64_t a) { assert(a >> 56 == 3 && (a << 8 >> 8) >= kPlace && (a << 8 >> 8) < kPlace + kArena); return arena + ((a << 8 >> 8) - kPlace); }
static Seen look(const Bytes &m)
{
    Seen v; const uint8_t *p = m.data();
    v.handle = r32(p + 16); v.method = r32(p + 20) >> 24; v.in = r32(p + 20) >> 16 & 255; v.out = r32(p + 20) >> 8 & 255; v.context = r64(p + 8);
    assert((v.context & 0xff) == 2 && (v.context >> 8 & 0xff) && r64(p + 32) == 4096);
    const bool kernel = v.handle == 1;
    assert(r32(p) == (kernel ? 0 : kClient) && r32(p + 4) != 0);
    const uint8_t *page = reach(r64(p + 24)); const uint32_t n = v.in + v.out;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t at = r64(page + 16 * i), length = r64(page + 16 * i + 8), physical = r64(page + 24 * n + 16 * i), bytes = r64(page + 24 * n + 16 * i + 8);
        const uint32_t many = r32(page + 16 * n + 8 * i);
        assert(r32(page + 16 * n + 8 * i + 4) == i && many == (length != 0));
        if (!length) { v.buffer.push_back({nullptr, 0}); continue; }
        assert(!(physical & 4095) && !(bytes & 4095) && (at & 4095) + length <= bytes);
        v.buffer.push_back({reach(physical) + (at & 4095), uint32_t(length)});
    }
    return v;
}
static void give(uint64_t context, int32_t r) { uint8_t b[12]; memcpy(b, &context, 8); memcpy(b + 8, &r, 4); std::vector<uint8_t> exact(b, b + 12); s.packet(now, exact.data(), 12); }
static void step(unsigned ms = 2) { now += ms; s.turn(now, sendTo, &line); }
static Seen next() { for (unsigned i = 0; i < 1000 && line.empty(); ++i) step(); assert(line.size() == 1); Seen v = look(line[0]); line.clear(); return v; }

// Up to the listening: what each message has to be.
static void bring(unsigned refusals = 0)
{
    for (;;) {
        Seen a = next(); assert(a.handle == 1 && a.method == 0 && a.in == 1 && !a.out && r32(a.buffer[0].first) == kClient);
        if (refusals) { --refusals; give(a.context, 5); continue; }
        give(a.context, 0); break;
    }
    Seen o = next(); assert(o.handle == 0 && !o.method && o.in == 2 && o.out == 2 && !strcmp((char *)o.buffer[1].first, "adsp_default_listener") && r32(o.buffer[0].first) == 22 && r32(o.buffer[0].first + 4) == 64);
    put32(o.buffer[2].first, 0x77); put32(o.buffer[2].first + 4, 0); give(o.context, 0);
    Seen r = next(); assert(r.handle == 0x77 && !r.method && !r.in && !r.out); give(r.context, 0);
    Seen c = next(); assert(c.handle == 0 && c.method == 1 && r32(c.buffer[0].first) == 0x77); give(c.context, 9);
    Seen i = next(); assert(i.handle == 3 && i.method == 3 && !i.in); give(i.context, 0);
}
// One call back: the inputs, the outputs' lengths; the result and the outputs.
static uint32_t turnOf;
static Seen waitingFor;
static int32_t ask(uint32_t handle, uint32_t method, std::vector<Bytes> in, std::vector<uint32_t> want, std::vector<Bytes> *out = nullptr, uint32_t shortBy = 0)
{
    Bytes b;
    for (auto &x : in) { b.resize(b.size() + 4); put32(&b[b.size() - 4], uint32_t(x.size())); if (x.size()) { b.resize((b.size() + 7) & ~size_t(7)); b.insert(b.end(), x.begin(), x.end()); } }
    // The model's own reader takes lengths that do not lie on four; so does the real one.
    for (uint32_t n : want) { b.resize(b.size() + 4); put32(&b[b.size() - 4], n); }
    Seen &w = waitingFor;
    assert(b.size() <= w.buffer[3].second); if (b.size()) memcpy(w.buffer[3].first, b.data(), b.size());
    put32(w.buffer[2].first, ++turnOf); put32(w.buffer[2].first + 4, handle);
    put32(w.buffer[2].first + 8, method << 24 | uint32_t(in.size()) << 16 | uint32_t(want.size()) << 8); put32(w.buffer[2].first + 12, uint32_t(b.size()) - shortBy);
    give(w.context, 0);
    w = next(); assert(w.handle == 3 && w.method == 4 && w.in == 2 && w.out == 2 && r32(w.buffer[0].first) == turnOf && r32(w.buffer[0].first + 12) == kInRoom);
    const int32_t r = int32_t(r32(w.buffer[0].first + 4)); const uint32_t length = r32(w.buffer[0].first + 8);
    assert(length == w.buffer[1].second);
    if (r) { assert(!length); return r; }
    uint32_t at = 0; if (out) out->clear();
    for (uint32_t n : want) { assert(r32(w.buffer[1].first + at) == n); at += 4; if (n) { at = (at + 7) & ~7u; if (out) out->push_back({w.buffer[1].first + at, w.buffer[1].first + at + n}); at += n; } else if (out) out->push_back({}); }
    assert(at == length);
    return 0;
}
static Bytes words(std::vector<uint32_t> v) { Bytes b(4 * v.size()); if (b.size()) memcpy(b.data(), v.data(), b.size()); return b; }
static Bytes str(const std::string &t) { return Bytes(t.c_str(), t.c_str() + t.size() + 1); }
static uint32_t std_;
static int32_t openFile(const std::string &n, const char *mode, uint32_t *h) { std::vector<Bytes> o; const int32_t r = ask(std_, 0, {words({uint32_t(n.size() + 1), 2}), str(n), str(mode)}, {4}, &o); if (!r) *h = r32(o[0].data()); return r; }
static Bytes readFile(uint32_t h, uint32_t n, bool *end = nullptr) { std::vector<Bytes> o; assert(!ask(std_, 4, {words({h, n})}, {8, n}, &o)); if (end) *end = r32(&o[0][4]); return Bytes(o[1].begin(), o[1].begin() + r32(&o[0][0])); }
static int32_t writeFile(uint32_t h, const Bytes &d) { std::vector<Bytes> o; const int32_t r = ask(std_, 5, {words({h, uint32_t(d.size())}), d}, {8}, &o); if (!r) assert(r32(&o[0][0]) == d.size()); return r; }
static int32_t closeFile(uint32_t h) { return ask(std_, 3, {words({h})}, {}); }
static std::string whole(const std::string &n) { uint32_t h; if (openFile(n, "r", &h)) return "-"; Bytes b = readFile(h, 5000); assert(!closeFile(h)); return std::string(b.begin(), b.end()); }

static Bytes packOf(std::vector<std::pair<std::string, std::string>> files, uint32_t key = 0)
{
    Bytes b(32); 
    for (auto &f : files) { const size_t at = b.size(); b.resize(at + 8); put32(&b[at], uint32_t(f.first.size())); put32(&b[at + 4], uint32_t(f.second.size())); b.insert(b.end(), f.first.begin(), f.first.end()); b.insert(b.end(), f.second.begin(), f.second.end()); while (b.size() & 3) b.push_back(0); }
    memcpy(b.data(), kMark, 8); put32(&b[8], key); put32(&b[12], uint32_t(files.size())); put32(&b[16], uint32_t(b.size() - 32)); put32(&b[20], Store::sum(b.data() + 32, b.size() - 32));
    return b;
}
static void fresh() { for (unsigned i = 0; i < kFiles; ++i) if (store.file[i].used) store.drop(i); assert(!store.taken && !held); store = {}; store.memory = memory; said.clear(); line.clear(); full = false; }
static bool told(const char *t) { return said.find(t) != std::string::npos; }

int main()
{
    char p[kName];
    assert(plain("/vendor//etc/./sensors/../x", p) && !strcmp(p, "vendor/etc/x"));
    assert(plain("/mnt/vendor/persist/sensors", p) && !strcmp(p, "persist/sensors") && plain("../../a", p) && !strcmp(p, "a") && plain("", p) && !*p);
    assert(!plain(std::string(200, 'x').c_str(), p));

    const Bytes settings = packOf({{"vendor/etc/sensors/sns_reg_config", "version=1\n"}, {"vendor/etc/sensors/config/json.lst", "8480_lsm6dso_SAE.json\r\nb.json"}, {"vendor/etc/sensors/config/8480_lsm6dso_sae.json", "{1}"},
                                   {"vendor/etc/sensors/config/empty.json", ""}});
    const std::string base = "/vendor/etc/sensors/";
    fresh();
    for (size_t cut = 0; cut < settings.size(); ++cut) { Bytes b(settings.begin(), settings.begin() + cut); assert(store.unpack(b.data(), b.size(), false) == -1); }
    { Bytes b = settings; b[40] ^= 1; assert(store.unpack(b.data(), b.size(), false) == -1); }
    assert(store.unpack(settings.data(), settings.size(), false) == 4 && store.fixed("sys/devices/soc0/soc_id", (const uint8_t *)"728\n", 4));

    // Nothing without the channel; a line that is full; an attach refused twice; the whole way up; then calls.
    s.begin(&store, arena, kPlace, say, now); step(); assert(line.empty());
    s.channel(true, now); full = true; step(); step(); assert(line.empty()); full = false;
    bring(2); assert(s.serving() && told("attached") && told("listening"));
    waitingFor = next(); assert(waitingFor.handle == 3 && waitingFor.method == 4 && r32(waitingFor.buffer[0].first) == 0 && r32(waitingFor.buffer[0].first + 4) == 0xffffffff && !waitingFor.buffer[1].second);
    s.packet(now, (const uint8_t *)"\xcd\xab\xcd\xab\0\0\0\0\0\0\0\0", 12); assert(s.waiting);      // a notice
    now += 3600000; step(); assert(s.serving() && s.waiting && line.empty() && !s.lively(now));       // it may take as long as it likes

    std::vector<Bytes> o;
    assert(ask(0, 0, {words({9, 64}), str("apps_mem")}, {8, 64}) == -5 && told("an interface not here [apps_mem]"));
    assert(!ask(0, 0, {words({9, 64}), str("apps_std")}, {8, 64}, &o)); std_ = r32(o[0].data()); assert(std_ == kStd && !r32(&o[0][4]));
    assert(whole(base + "sns_reg_config") == "version=1\n" && whole(base + "config/8480_lsm6dso_SAE.json") == "{1}" && whole("/sys/devices/soc0/soc_id") == "728\n" && whole(base + "config/none") == "-" && whole(base + "config/empty.json").empty());
    uint32_t h, g;
    assert(!openFile(base + "config/json.lst", "r", &h));                       // lines, places
    assert(!ask(std_, 20, {words({h, 100})}, {4, 100}, &o) && !r32(o[0].data()) && !strcmp((char *)o[1].data(), "8480_lsm6dso_SAE.json\r\n"));
    assert(!ask(std_, 8, {words({h})}, {4}, &o) && r32(o[0].data()) == 23);
    assert(!ask(std_, 20, {words({h, 100})}, {4, 100}, &o) && !strcmp((char *)o[1].data(), "b.json") && !ask(std_, 20, {words({h, 100})}, {4, 100}, &o) && r32(o[0].data()) == 1);
    assert(!ask(std_, 12, {words({h})}, {4}, &o) && r32(o[0].data()) == 1 && !ask(std_, 9, {words({h, uint32_t(-6), 2})}, {}) && !ask(std_, 10, {words({h})}, {8}, &o) && r64(o[0].data()) == 29);
    bool end; Bytes b = readFile(h, 10, &end); assert(std::string(b.begin(), b.end()) == "b.json" && end && ask(std_, 9, {words({h, uint32_t(-1), 0})}, {}) == kFailed && !ask(std_, 11, {words({h})}, {}));
    assert(readFile(h, 4, &end).size() == 4 && !end && !closeFile(h) && closeFile(h) == kBad && ask(std_, 4, {words({h, 1})}, {8, 1}) == kBad);
    assert(openFile(base + "config/new", "w", &h) == kFailed && openFile(base + "sns_reg_config", "r+", &h) == kFailed && told("not written"));       // the settings are never changed

    // Its register: written to a temporary name, given its real one, listed, read again, cut, taken away.
    const std::string reg = "/persist/sensors/registry/registry/";
    assert(!ask(std_, 22, {words({9}), str("/persist/sensors")}, {1}, &o) && o[0][0] == 1 && !ask(std_, 22, {words({9}), str(reg + "a")}, {1}, &o) && !o[0][0]);
    assert(!ask(std_, 29, {words({9, 0777}), str(reg)}, {}) && openFile(reg + "a", "r", &h) == kFailed);
    assert(!openFile(reg + "fstempfile", "w", &h) && !writeFile(h, str("hello")) && !writeFile(h, Bytes(700, 'x')) && !ask(std_, 2, {words({h})}, {}) && !ask(std_, 23, {words({h})}, {}) && !closeFile(h));
    assert(!ask(std_, 31, {words({33, 1, 1}), str(reg + "fstempfile"), str("/mnt/vendor" + reg + "a")}, {}) && whole(reg + "fstempfile") == "-" && whole(reg + "a").size() == 706);
    assert(!openFile(reg + "fstempfile", "w", &h) && !writeFile(h, str("two")) && !openFile(reg + "a", "r", &g) && !ask(std_, 31, {words({33, 1, 1}), str(reg + "fstempfile"), str(reg + "a")}, {}));
    assert(ask(std_, 4, {words({g, 1})}, {8, 1}) == kBad && !closeFile(h) && whole(reg + "a") == std::string("two\0", 4));       // the one it took the place of is gone, for its reader too
    assert(!openFile(reg + "a", "a", &h) && !writeFile(h, str("3")) && !ask(std_, 31, {words({32, h, 5})}, {}) && !closeFile(h) && whole(reg + "a") == std::string("two\0" "3", 5));
    assert(!openFile("/persist/sensors/registry/sns_reg_version", "w", &h) && !writeFile(h, str("1")) && !closeFile(h));
    assert(!ask(std_, 31, {words({31, 9}), str(reg + "a")}, {96}, &o) && r32(&o[0][24]) == 0100644 && r64(&o[0][40]) == 5 && r64(&o[0][64]) == 1230768000);
    assert(!ask(std_, 31, {words({31, 9}), str(base + "config")}, {96}, &o) && r32(&o[0][24]) == 040755 && ask(std_, 31, {words({31, 9}), str(base + "nothing")}, {96}) == kFailed);
    const auto list = [&](const std::string &d) { std::string r; if (ask(std_, 26, {words({9}), str(d)}, {8}, &o)) return std::string("-"); const Bytes dh = o[0];
        for (;;) { assert(!ask(std_, 28, {dh}, {264}, &o)); if (r32(&o[0][260])) break; r += std::string((char *)&o[0][4]) + " "; } assert(!ask(std_, 27, {dh}, {}) && ask(std_, 28, {dh}, {264}) == kBad); return r; };
    assert(list(reg) == "a " && list("/persist/sensors/registry") == "sns_reg_version " && list(base + "config") == "json.lst 8480_lsm6dso_sae.json empty.json " && list("/nowhere") == "-");

    // "Is the directory there": yes for one with something in it and for its own places, no for others; nothing is read from the answer or written to it.
    assert(!openFile("/mnt/vendor/persist/sensors/DIR", "r", &h) && told("the directory is there [persist/sensors]") && readFile(h, 4, &end).empty() && end && writeFile(h, str("x")) == kFailed && !closeFile(h));
    assert(!openFile(base + "config/DIR", "r", &h) && !closeFile(h) && openFile("/nowhere/DIR", "r", &h) == kFailed && told("no such directory [nowhere]") && ask(std_, 31, {words({32, 1, 0})}, {}) == kFailed);

    // Each of the first eighty calls is told with what it names and how it ended; what is written is not.
    assert(told("exists [/persist/sensors] 0 1") && told("exists [/persist/sensors/registry/registry/a] 0 0") && told("interface [apps_mem] -5") && told("open [/vendor/etc/sensors/config/none] 1") && told("write [] 0") && told("a later call [/persist/sensors/registry/registry/fstempfile] 0 33"));

    // What would end the sensor part: an empty colour calibration is not there; call 36 is refused and the listener goes on.
    assert(!openFile(reg + "color_calibration.bin", "w", &h) && !closeFile(h) && whole(reg + "color_calibration.bin") == "-");
    assert(!openFile(reg + "color_calibration.bin", "w", &h) && !writeFile(h, str("c")) && !closeFile(h) && whole(reg + "color_calibration.bin").size() == 2);
    assert(ask(std_, 31, {words({36, 9, 0, 0}), str("a"), {}, str("x"), {}}, {4}) == kNotHere && told("a call not served") && ask(0x99, 0, {}, {}) == kNotHere && whole(reg + "a").size() == 5);
    assert(!ask(std_, 24, {words({9}), str(reg + "a")}, {}) && whole(reg + "a") == "-" && ask(std_, 24, {words({9}), str(base + "sns_reg_config")}, {}) == kFailed);
    // Variables and libraries.
    assert(!ask(std_, 16, {words({18, 64}), str("ADSP_LIBRARY_PATH")}, {4, 64}, &o) && !strncmp((char *)o[1].data(), "/vendor/dsp/adsp;", 17) && ask(std_, 16, {words({2, 64}), str("X")}, {4, 64}) == -1);
    assert(ask(std_, 19, {words({1, 1, 1, 1}), str("ADSP_LIBRARY_PATH"), str(";"), str("sns_tppe.so"), str("r")}, {4}) == kFailed && told("not there [sns_tppe.so]"));
    // Calls that are not whole: refused, nothing read or written beside the buffers.
    assert(ask(std_, 0, {words({9, 2}), str("/a"), str("r")}, {4}, nullptr, 8) == kBad && ask(std_, 4, {words({1, 1 << 20})}, {8, 1 << 20}) == kNoMemory && ask(std_, 0, {words({9, 2}), Bytes(5, 'x'), str("r")}, {4}) == kBad);
    assert(ask(std_, 0, {words({9, 2}), str(std::string(300, 'y')), str("r")}, {4}) == kFailed && ask(std_, 28, {}, {264}) == kBad);
    // All handles, and one too many.
    std::vector<uint32_t> hs(kOpens); for (auto &x : hs) assert(!openFile(base + "sns_reg_config", "r", &x)); assert(openFile(base + "sns_reg_config", "r", &h) == kNoMemory); for (auto x : hs) assert(!closeFile(x));
    // Too much written: refused before the memory is.
    assert(!openFile(reg + "big", "w", &h)); uint32_t n = 0; while (!writeFile(h, Bytes(0x20000, 1))) ++n; assert(n == 8 && !closeFile(h) && told("could not be written") && store.taken <= kAll);
    assert(!ask(std_, 24, {words({9}), str(reg + "big")}, {}));

    // Kept over a start: only what it wrote, and never over what is there.
    assert(!openFile(reg + "k", "w", &h) && !writeFile(h, str("kept")) && !closeFile(h));
    Bytes disk(4096); assert(!store.pack(disk.data(), 40, 7)); const uint32_t size = store.pack(disk.data(), uint32_t(disk.size()), 7); assert(size && size < 4096 && r32(&disk[8]) == 7);
    s.channel(false, now); assert(s.stage == Over && told("the channel went away"));
    fresh(); assert(store.unpack(settings.data(), settings.size(), false) == 4 && store.unpack(disk.data(), disk.size(), true) == 3 && store.find("persist/sensors/registry/registry/k") >= 0 && store.find("persist/sensors/registry/sns_reg_version") >= 0);
    { Bytes bad = packOf({{"vendor/etc/sensors/sns_reg_config", "evil"}, {"persist/y", "z"}}); assert(store.unpack(bad.data(), bad.size(), true) == 2 && store.file[store.find("vendor/etc/sensors/sns_reg_config")].size == 10 && store.find("persist/y") >= 0); }

    // The ways it can fail: never up; a listener that does not open; silence in between; the listener's end. After an attach there is always a release.
    fresh(); s.begin(&store, arena, kPlace, say, now); s.channel(true, now); for (unsigned i = 0; i < kTries; ++i) { Seen a = next(); assert(a.handle == 1 && !a.method); give(a.context, 7); } step(); assert(s.stage == Over && s.failure == 7 && line.empty());
    const auto released = [&] { Seen r = next(); assert(r.handle == 1 && r.method == 1 && r32(r.buffer[0].first) == kClient); give(r.context, 0); assert(s.stage == Over && told("released")); };
    fresh(); s.begin(&store, arena, kPlace, say, now); s.channel(true, now); { Seen a = next(); give(a.context, 0); Seen op = next(); put32(op.buffer[2].first + 4, 3); give(op.context, 0); assert(s.failedAt == Open && s.failure == 3); released(); }
    fresh(); s.begin(&store, arena, kPlace, say, now); s.channel(true, now); { Seen a = next(); give(a.context, 0); next(); for (unsigned i = 0; i < 600 && s.stage != Release; ++i) step(10); assert(s.failure == -2 && s.failedAt == Open); released(); }
    fresh(); s.begin(&store, arena, kPlace, say, now); s.channel(true, now); { next(); for (unsigned i = 0; i < 600 && s.stage != Release; ++i) step(10); assert(s.failedAt == Attach); next(); for (unsigned i = 0; i < 600 && s.stage != Over; ++i) step(10); assert(s.stage == Over); }
    fresh(); s.begin(&store, arena, kPlace, say, now); s.channel(true, now); bring(); { Seen w = next(); give(w.context, 39); assert(s.failedAt == Serve); released(); }
    fresh();
    puts("PASS: the files the sensor part is served: the way up, every call, its own register kept, what would end it kept away, and the release after every failure");
}
