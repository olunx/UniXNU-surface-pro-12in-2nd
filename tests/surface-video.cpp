// SPDX-License-Identifier: BSD-2-Clause-Patent
// Built by tests/surface-video.sh: the video unit's bring-up (package/video) against a model of the chip around it: the clock blocks, which do
// not answer while their own clocks or supply are off; the power switches; the unit's registers, which are a fault while the unit is off; the
// I/O memory unit; the secure world; and a firmware that reaches its queues only through the tables, checks the core the way Microsoft's does,
// and decodes one picture. The firmware's side of the picture's exchange follows tests/session_host.cpp of yzddmr6/onepluspad-2pro-macos
// (Leo Zhang, same licence).
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <openssl/sha.h>
#include <string>
#include <vector>
#include "VideoBringup.h"
using namespace sm8750video;

static int failures;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL %d: %s\n", __LINE__, #x); ++failures; } } while (0)

struct Faults {                                             // what goes wrong in a run
  int step = 0;                                             // the firmware's or the secure world's step that fails, 1 to 5; 6 a range
  uint32_t deadSwitch = 0;                                  // this power switch never comes up
  uint32_t fuse = 0x88000800;
  const char *version = "QC_IMAGE_VERSION_STRING=video-firmware.3.6-aeb98f00";
  bool noPll = false, silent = false, taken = false, stuck = false, badPicture = false, lowContext = false;
  int badStream = -1, lostStream = -1, deafStream = -1;      // of level 5's: a picture with one wrong point; the firmware gives up; it says an error of the stream alone
};

struct Machine {
  Faults f;
  std::map<uint64_t, uint32_t> r;
  std::string log;
  std::vector<uint8_t> queues, arena;
  std::vector<uint64_t> tables;
  uint64_t clock = 0;
  unsigned violations = 0, memories = 0, given = 0, ranges = 0, steps[5] = {}, rung = 0, stages = 0;
  bool supplyOn = false, running = false, placed = false;
  static constexpr uint64_t kTablesAt = 0x8d0000000, kQueuesAt = 0x8e0000000, kArenaAt = 0x900000000;

  std::function<uint8_t *(uint64_t)> chip;                  // memory by its physical address, for tests/surface-video-kernel.cpp; else the three above
  explicit Machine(Faults faults) : f(faults)
  {
    r[kGcc + kGccVideoAhb] = r[kGcc + kGccVideoXo] = r[kGcc + kGccVideoAxi0] = r[kGcc + kGccVideoAxi1] = 0x80000000;
    const uint32_t clocks[] = {kCcMvs0cClk, kCcMvs0cFreerun, kCcMvs0Clk, kCcMvs0Freerun, surfaceVideo::kClockCrystal, surfaceVideo::kClockSleep};
    for (uint32_t c : clocks) r[kVideoCc + c] = 0x80000000;
    r[kVideoCc + surfaceVideo::kClockBus] = 0x08000000;     // as on the device: not asked for, and not off
    r[kVideoCc + kCcMvs0cGdsc] = r[kVideoCc + kCcMvs0Gdsc] = 0x02222001;
    r[kVideoCc + kCcMvs0Div] = 2;
    r[kVideoCc + kCcMvs0Rcg] = 0x80000000;
    r[kSmmu + 0x20] = 0x7c0000ba | 1u << 27 | 1u << 30;     // 186 entries, as on the device
    r[kSmmu + 0x24] = 6u << 28 | 111;
    r[kSmmu + 0x28] = 1u << 12 | 2 << 4;
    const struct { unsigned at; uint32_t match, to; } there[] = {{0, 0xd00, 0}, {1, 0xd80, 1}, {2, 0x460, 2}, {3, 0x21de0, 3}, {4, 0x1420, 4}, {176, 0x1000, 0x10000},
        {177, 0x30cc0, 0x6c}, {178, 0x166, 0x6e}, {183, 0xd26, 0x6d}, {184, 0x106c, 0x100ff}, {185, 0x40100c, 0x100ff}};
    for (const auto &e : there) { r[kSmmu + 0x800 + 4 * e.at] = 1u << 31 | e.match; r[kSmmu + 0xc00 + 4 * e.at] = e.to; }
    for (unsigned b : {0u, 1u, 2u, 3u, 4u, 0x6cu, 0x6du, 0x6eu}) r[kSmmu + (128 + b) * 4096] = 1;
    if (f.lowContext) r[kSmmu + (128 + 5) * 4096] = 1;      // on, though no entry names it
    if (f.taken) { r[kSmmu + 0x800 + 4 * 9] = 1u << 31 | 0x70000 | 0x1940; r[kSmmu + 0xc00 + 4 * 9] = 9; }
  }
  uint32_t reg(uint64_t a) const { auto i = r.find(a); return i == r.end() ? 0 : i->second; }
  bool on(uint64_t a) const { const uint32_t v = reg(a); return (v & 1) && !(v >> 31); }
  bool up(uint32_t at) const { return reg(kVideoCc + at) >> 31; }
  bool block() const { return supplyOn && on(kGcc + kGccVideoAhb); }
  bool controller() const { return block() && up(kCcMvs0cGdsc) && on(kGcc + kGccVideoAxi1) && on(kVideoCc + kCcMvs0cClk) && on(kVideoCc + kCcMvs0cFreerun); }
  bool core() const { return controller() && up(kCcMvs0Gdsc) && on(kGcc + kGccVideoAxi0) && on(kVideoCc + kCcMvs0Clk) && on(kVideoCc + kCcMvs0Freerun); }
  bool answers(uint64_t a)
  {
    const bool well = a >= kIris && a < kIris + kIrisBytes ? (a - kIris < 0xa0000 ? core() : controller()) : a >= kVideoCc && a < kVideoCc + kVideoCcBytes ? block() : true;
    if (!well) { ++violations; std::printf("  access to %llx while it is off\n", (unsigned long long)a); }
    return well;
  }
  uint32_t rd(uint64_t a)
  {
    if (!answers(a)) return ~0u;
    if (a == kIris + kWrapperHwVersion) return 0x80520000;
    if (a == kIris + kFuseMonitor) return f.fuse;
    if (a == kIris + kCorePowerStatus) return up(kCcMvs0Gdsc) ? 2 : 0;
    if (a >= kIris + kVcodecIdleStatus && a < kIris + kVcodecIdleStatus + 16) return 1u << 22;
    if (a == kIris + kAonNocLpiStatus) return reg(kIris + kAonNocLpiCtl) ? 1 : 4;
    if (a == kIris + kCpuNocLpiStatus) return reg(kIris + kCpuNocLpiCtl) ? 1 : 0;
    if (a == kIris + kAonVideoCtlNocLpiStatus) return reg(kIris + kAonVideoCtlNocLpiCtl) ? 1 : 0;
    if (a == kIris + kTzCpuStatus) return !running;
    return reg(a);
  }
  void wr(uint64_t a, uint32_t v)
  {
    if (!answers(a)) return;
    const auto isClock = [&] { return a >= kGcc && a < kGcc + kGccBytes ? true : a == kVideoCc + kCcMvs0cClk || a == kVideoCc + kCcMvs0cFreerun || a == kVideoCc + kCcMvs0Clk ||
        a == kVideoCc + kCcMvs0Freerun || a == kVideoCc + surfaceVideo::kClockCrystal || a == kVideoCc + surfaceVideo::kClockSleep; };
    if (isClock()) {
      const bool needs = a == kVideoCc + kCcMvs0cClk || a == kVideoCc + kCcMvs0cFreerun ? up(kCcMvs0cGdsc) && reg(kVideoCc + kCcMvs0Rcg + 4) == 0x101 && reg(kVideoCc) >> 31
                       : a == kVideoCc + kCcMvs0Clk || a == kVideoCc + kCcMvs0Freerun ? up(kCcMvs0Gdsc) && reg(kVideoCc + kCcMvs0Rcg + 4) == 0x101 : true;
      r[a] = (v & 0x7fffffff) | ((v & 1) && needs && !(v & 4) ? 0 : 1u << 31);
      return;
    }
    if (a == kVideoCc + kCcMvs0cGdsc || a == kVideoCc + kCcMvs0Gdsc) {
      const uint32_t at = uint32_t(a - kVideoCc);
      const bool wants = !(v & 1) && at != f.deadSwitch && (at == kCcMvs0cGdsc || up(kCcMvs0cGdsc));
      r[a] = (v & 0x7fffffff) | uint32_t(wants) << 31;
      r[a + 4] = wants ? 1u << 16 : 1u << 15;
      return;
    }
    if (a == kVideoCc + kPllOpmode && (v & 1) && !f.noPll) { r[a] = v; r[kVideoCc] |= 1u << 31; return; }
    if (a == kVideoCc + kPllOpmode && !(v & 1)) { r[a] = v; r[kVideoCc] &= 0x7fffffff; return; }
    if (a == kVideoCc) { r[a] = (v & 0x7fffffff) | (reg(a) & 1u << 31); return; }
    if (a == kVideoCc + kCcMvs0Rcg) { r[a] = (v & 2) | ((v & 2) ? 0 : 1u << 31); return; }
    if (a >= kSmmu && a < kSmmu + kSmmuBytes && (a & 0xfff) == vsmmu::kFsr && a >= kSmmu + 0x80000) { r[a] = 0; return; }
    if (f.stuck && a >= kSmmu + 0x800 && a < kSmmu + 0xc00 && !v) return;
    r[a] = v;
    if (a == kIris + kCtrlInit && (v & 1)) boot();
    if (a == kIris + kCpuIcSoftInt) { ++rung; if (running) work(); }
  }
  void delayUs(uint32_t us) { clock += us; }
  void sleepMs(uint32_t ms) { clock += 1000ull * ms; }
  uint64_t nowUs() { return clock; }
  void barrier() {}
  bool ladder() { return true; }
  void clean(const void *, uint64_t) {}
  void note(const char *format, ...) __attribute__((format(printf, 2, 3)))
  {
    char b[1024];
    va_list ap;
    va_start(ap, format);
    vsnprintf(b, sizeof b, format, ap);
    va_end(ap);
    log += b;
    log += '\n';
    if (getenv("VIDEO_ECHO")) std::printf("%s\n", b);
  }
  void stage(int n, const char *what) { ++stages; note("step %d: %s", n, what); }
  void hashActive(const volatile uint8_t *base, char hash[65])
  {
    SHA256_CTX c;
    SHA256_Init(&c);
    session::activeRows(base, [&](const uint8_t *p, unsigned n) { SHA256_Update(&c, p, n); });
    uint8_t h[32];
    SHA256_Final(h, &c);
    session::hexDigest(h, hash);
  }
  SHA256_CTX total;
  void sumStart() { SHA256_Init(&total); }
  void sumAdd(const void *from, uint32_t bytes) { SHA256_Update(&total, from, bytes); }
  void sumEnd(uint8_t digest[32]) { SHA256_Final(digest, &total); }
  bool supply(bool want) { supplyOn = want; return true; }
  bool way() { return true; }

  static uint64_t place(void *c, const volatile void *p)
  {
    Machine &m = *static_cast<Machine *>(c);
    const uint8_t *b = const_cast<const uint8_t *>(static_cast<const volatile uint8_t *>(p));
    // Each page somewhere else, as the kernel gives them.
    if (b >= m.queues.data() && b < m.queues.data() + m.queues.size()) return kQueuesAt + uint64_t((b - m.queues.data()) / 4096) * 8192;
    return kArenaAt + uint64_t((b - m.arena.data()) / 4096) * 12288;
  }
  bool memory(Memory &m)
  {
    ++memories;
    queues.assign(kUcBytes, 0);
    arena.assign(m.arenaBytes, 0);
    tables.assign(512 * Memory::kTablePages, ~0ull);        // the rest of the old use
    m.queues = reinterpret_cast<volatile uint32_t *>(queues.data());
    m.arena = arena.data();
    m.tables = tables.data();
    m.tablesAt = kTablesAt;
    m.page = place;
    m.context = this;
    return true;
  }
  void memoryBack() { ++given; }
  int firmware(FirmwareStep s)
  {
    const int n = int(s);
    ++steps[n];
    if (f.step == n + 1) return -7;
    if (s == FirmwareStep::Place) placed = true;
    if (s == FirmwareStep::Go) {
      CHECK(core() && placed);
      // Its first instruction is at address 0: the firmware's stream has to lead to its memory, privileged and executable, before this.
      CHECK(translate(surfaceVideo::kFirmwareStream, 0, true) == surfaceVideo::kFirmwareAt && translate(surfaceVideo::kFirmwareStream, 0xbff000, true) == surfaceVideo::kFirmwareAt + 0xbff000);
      CHECK(translate(surfaceVideo::kFirmwareStream, 0xc00000, true) == 0);
      running = true;
    }
    if (s == FirmwareStep::Stop) running = false;
    return 0;
  }
  int range(unsigned n) { CHECK(running && n == ranges); ++ranges; return f.step == 6 ? -1 : 0; }

  // ---- the way of an access, as the unit takes it
  uint64_t translate(uint16_t stream, uint32_t address, bool program = false)
  {
    int bank = -1;
    for (unsigned n = 0; n < 186; ++n) {
      const uint32_t m = reg(kSmmu + 0x800 + 4 * n), a = reg(kSmmu + 0xc00 + 4 * n);
      if (!(m >> 31) || ((m ^ stream) & ~(m >> 16) & 0x7fff)) continue;
      if (bank != -1 || (a >> 16 & 3)) return 0;            // two entries for one stream are a fault
      bank = int(a & 0xff);
    }
    if (bank < 0) return 0;
    const uint64_t cb = kSmmu + (128 + unsigned(bank)) * 4096;
    if (!(reg(cb) & 1) || reg(kSmmu + 0x1000 + 4 * unsigned(bank)) >> 16 != 1 || !(reg(kSmmu + 0x1800 + 4 * unsigned(bank)) & 1) || (reg(cb + 0x30) & 0x3f) != 32) return 0;
    uint64_t at = (uint64_t(reg(cb + 0x24)) << 32 | reg(cb + 0x20)) & 0xffffffffffffull, d = 0;
    const unsigned shifts[] = {30, 21, 12};
    for (unsigned s : shifts) {
      const uint32_t index = address >> s & (s == 30 ? 3 : 511);
      if (chip) {
        const uint8_t *entry = chip(at + 8 * index);
        if (!entry) return 0;
        memcpy(&d, entry, 8);
      } else {
        if (at < kTablesAt || at >= kTablesAt + 8 * tables.size()) return 0;
        d = tables[(at - kTablesAt) / 8 + index];
      }
      if ((d & 3) != 3) return 0;
      at = d & 0xfffffffff000ull;
    }
    if (!(d & 1 << 10) || !(d & 1 << 11)) return 0;         // used, and this context's own
    CHECK(program == !(d & 1 << 6));                        // what others may write is no program
    return at | (address & 4095);
  }
  uint8_t *behind(uint32_t address, uint16_t stream = 0x1940)
  {
    const uint64_t p = translate(stream, address);
    if (chip && p)
      if (uint8_t *there = chip(p)) return there;
    if (p >= kQueuesAt && p < kQueuesAt + 2 * queues.size() && !((p - kQueuesAt) & 4096)) return queues.data() + (p - kQueuesAt) / 8192 * 4096 + (p & 4095);
    if (p >= kArenaAt && (p - kArenaAt) / 4096 % 3 == 0 && (p - kArenaAt) / 12288 * 4096 < arena.size()) return arena.data() + (p - kArenaAt) / 12288 * 4096 + (p & 4095);
    std::printf("  the firmware's access to %x is refused\n", address);
    ++violations;
    static uint8_t nothing[4096];
    return nothing;
  }
  uint32_t word(uint32_t address) { uint32_t v; memcpy(&v, behind(address), 4); return v; }
  void word(uint32_t address, uint32_t v) { memcpy(behind(address), &v, 4); }

  // ---- the firmware
  void boot()
  {
    CHECK(running && ranges == 3);
    const uint32_t table = reg(kIris + kQtblAddr), region = reg(kIris + kUcRegionAddr), size = reg(kIris + kUcRegionSize), last = reg(kIris + kSfrAddr) & ~4095u;
    const bool fits = table == region && !(region & 0xfffff) && size == 0x400000 && last > region && last < region + size && reg(kIris + kQtblInfo) == 1 && !reg(kIris + kSciaCmdArg3) &&
                      word(table + 16) == 3 && word(last) == 4096;
    CHECK(fits);
    r[kIris + kCtrlStatus] = fits ? 1 : 4;
  }
  uint32_t head(unsigned q, uint32_t field) { return reg(kIris + kQtblAddr) + 288 + 56 * q + field; }
  void say(unsigned q, const std::vector<uint32_t> &b)
  {
    const uint32_t start = word(head(q, 4));
    uint32_t w = word(head(q, 52));
    for (uint32_t v : b) { word(start + 4 * w, v); w = (w + 1) % (kHfiQueueBytes / 4); }
    word(head(q, 52), w);
  }
  static std::vector<uint32_t> packet(uint32_t type, uint32_t flags, uint32_t port, uint32_t kind, const std::vector<uint32_t> &v = {})
  {
    std::vector<uint32_t> p = {uint32_t(32 + 4 * v.size()), type, flags, kind, port, 0xeeee, 0, 0};
    p.insert(p.end(), v.begin(), v.end());
    return p;
  }
  void reply(uint32_t session, const std::vector<std::vector<uint32_t>> &packets)
  {
    std::vector<uint32_t> b = {32, session, 0xdddd, 0, 0, 0, 0, uint32_t(packets.size())};
    for (const auto &p : packets) b.insert(b.end(), p.begin(), p.end());
    b[0] = uint32_t(4 * b.size());
    say(1, b);
  }
  void write(const char *text)
  {
    std::vector<uint8_t> b(17 + strlen(text) + 1);
    b.resize((b.size() + 3) & ~size_t(3));
    memcpy(b.data() + 17, text, strlen(text));
    std::vector<uint32_t> w(b.size() / 4);
    memcpy(w.data(), b.data(), b.size());
    w[0] = uint32_t(b.size());
    say(2, w);
  }
  uint32_t session = 0, coreIndex = 0, coreAtPicture = 9;
  std::vector<uint32_t> named;
  bool input = false, output = false, dead = false;
  unsigned released = 0, pictures = 0;
  std::vector<std::vector<uint32_t>> raws, kept;
  bool disabled(uint32_t id) const { return id & (f.fuse >> 27 & 3) && strstr(f.version, "video-firmware"); }
  void work()
  {
    if (f.silent) return;
    uint32_t at = word(head(0, 48));
    const uint32_t start = word(head(0, 4)), to = word(head(0, 52));
    while (at != to) {
      std::vector<uint32_t> b(word(start + 4 * at) / 4);
      for (uint32_t &v : b) { v = word(start + 4 * at); at = (at + 1) % (kHfiQueueBytes / 4); }
      word(head(0, 48), at);
      for (size_t p = 8, n = 0; n < b[7]; ++n, p += b[p] / 4) one(b[1], &b[p]);
    }
  }
  // ---- a stream of level 5: one access unit in, one picture out, once both ports run and the unit has its buffers
  bool closed = false;
  int sample = -1;
  unsigned units = 0, streams = 0, drains = 0;
  std::vector<std::vector<uint32_t>> waiting, reference, scratch;
  static const std::vector<uint8_t> &pictures_of(int n)
  {
    static std::map<int, std::vector<uint8_t>> kept;
    auto &v = kept[n];
    if (v.empty()) {
      const std::string path = std::string(getenv("SURFACE_VIDEO_PICTURES")) + "/" + std::to_string(n) + ".raw";
      if (FILE *from = std::fopen(path.c_str(), "rb")) {
        std::fseek(from, 0, SEEK_END);
        v.resize(size_t(std::ftell(from)));
        std::rewind(from);
        CHECK(std::fread(v.data(), 1, v.size(), from) == v.size());
        std::fclose(from);
      }
      CHECK(!v.empty());
    }
    return v;
  }
  void put(uint32_t to, const uint8_t *from, uint32_t bytes)
  {
    while (bytes) {
      const uint32_t n = std::min(bytes, 4096 - (to & 4095));
      memcpy(behind(to, 0x1943), from, n);
      to += n; from += n; bytes -= n;
    }
  }
  void decode()
  {
    const session::Sample &x = session::kSamples[sample];
    const unsigned scratches = x.codec == caps::CodecId::Avc || x.codec == caps::CodecId::Hevc ? 4 : x.codec == caps::CodecId::Vp9 ? 2 : 4;
    if (!output || raws.empty() || reference.size() < 5 || scratch.size() < scratches) return;
    while (!waiting.empty() && !raws.empty()) {
      auto in = waiting.front(), out = raws.front();
      waiting.erase(waiting.begin());
      raws.erase(raws.begin());
      const unsigned n = in[8] - (session::kTimestamp + 1000 * unsigned(sample));
      const uint32_t line = x.width * (x.bits > 8 ? 2 : 1), stride = (line + (x.bits > 8 ? 255 : 127)) & ~(x.bits > 8 ? 255u : 127u), rows = (x.codedHeight + 31) & ~31u;
      const uint8_t *from = pictures_of(sample).data() + size_t(line) * x.height * 3 / 2 * n;
      CHECK(n < session::kSampleFrames && reportedStride == ((stride / (x.bits > 8 ? 2 : 1)) << 16 | rows));
      for (uint32_t y = 0; y < x.height; ++y) put(out[2] + stride * y, from + line * y, line);
      for (uint32_t y = 0; y < x.height / 2; ++y) put(out[2] + stride * (rows + y), from + line * (x.height + y), line);
      if (f.badStream == sample && n == 2) *behind(out[2] + stride * 7 + 9, 0x1943) ^= 1;
      out[7] = out[5]; out[8] = in[8]; out[9] = in[9]; out[10] = 0;
      ++pictures;
      reply(session, {packet(0x01000009, 0, 2, 5, out), packet(0x03000162, 0, 2, 1, {n ? 2u : 1u})});
      in[7] = in[8] = in[9] = 0;
      reply(session, {packet(0x01000009, 0, 1, 5, in)});
    }
  }
  uint32_t reportedStride = 0;
  void stream(uint32_t type, uint32_t, const uint32_t *p)
  {
    const session::Sample &x = session::kSamples[sample];
    switch (type) {
    case 0x03000100: CHECK(p[8] == (x.codec == caps::CodecId::Avc ? 1u : x.codec == caps::CodecId::Hevc ? 3u : x.codec == caps::CodecId::Vp9 ? 5u : 7u)); break;
    case 0x03000101: CHECK(p[8] == (x.bits > 8 ? 3u : 1u)); break;
    case 0x03000104: reportedStride = p[8]; break;
    case 0x01000009: {
      std::vector<uint32_t> b(p + 8, p + 24);
      (void)behind(b[2]);
      (void)behind(b[2] + b[5] - 1);
      CHECK(b[0] != 5 || x.codec == caps::CodecId::Av1);      // that one is for AV1
      if (b[10] & 1) { ++released; b[10] = 1; reply(session, {packet(0x01000009, 0, 1, 5, b)}); break; }
      if (b[0] == 2) raws.push_back(b);
      else if (b[0] == 6) reference.push_back(b);
      else if (b[0] == 1) {
        uint32_t at = 0;
        for (unsigned n = 0; n < units; ++n) at += x.unit[n];
        CHECK(input && units < session::kSampleFrames && b[7] == x.unit[units]);
        for (uint32_t k = 0; k < b[7]; ++k) if (*behind(b[2] + k) != x.bytes[at + k]) { CHECK(!"the access unit's bytes"); break; }
        coreAtPicture = coreIndex;
        if (!units++) {
          ++streams;
          scratch.clear();                                    // the ones from now on are for the size it has just told
          if (f.lostStream == sample) { dead = true; write("gives up"); return reply(0, {packet(0x05000001, 8, 0, 0)}); }
          if (f.deafStream == sample) { write("does not take this stream"); return reply(session, {packet(0x04000006, 4, 1, 0)}); }
          const uint32_t depth = x.bits << 16 | x.bits;
          reply(session, {packet(0x0100000c, 0, 1, 0), packet(0x03000103, 0, 1, 1, {x.codedWidth << 16 | x.codedHeight}),
                          packet(0x03000105, 0, 1, 13, {0, (x.codedWidth - x.width) << 16 | (x.codedHeight - x.height)}), packet(0x0300010f, 0, 1, 1, {depth}),
                          packet(0x03000124, 0, 1, 1, {5}), packet(0x03000107, 0, 1, 1, {x.profile}), packet(0x03000108, 0, 1, 1, {x.level})});
        }
        waiting.push_back(b);
      } else scratch.push_back(b);
      decode();
      break;
    }
    case 0x01000005: decode(); break;
    case 0x01000007: {
      CHECK(output && waiting.empty() && !raws.empty());
      ++drains;
      reply(session, {packet(type, 1, 1, 0)});
      auto b = raws.front();
      raws.erase(raws.begin());
      b[7] = 0; b[10] = 0x10000000;
      reply(session, {packet(0x01000009, 0, 2, 5, b)});
      break;
    }
    }
  }
  void refuse(const char *why, uint32_t type) { write(why); dead = true; reply(session, {packet(0x04000003, 4, 0, 1, {type})}); }
  void one(uint32_t from, const uint32_t *p)
  {
    const uint32_t type = p[1], port = p[4];
    if (!from) {
      if (type == 0x01000001) { CHECK(p[8] == 1); reply(0, {packet(type, 1, 0, 0)}); }
      if (type == 0x03000001) {
        std::vector<uint32_t> t(32);
        memcpy(t.data(), f.version, strlen(f.version));
        reply(0, {packet(type, 0, 0, 12, t)});
      }
      if (type == 0x01000003) {
        CHECK(!session || closed);
        session = p[8];
        closed = input = output = false;
        sample = int(session - session::kSessionId) - 1;
        raws.clear(); waiting.clear(); reference.clear(); scratch.clear();
        units = coreIndex = 0;
      }
      return;
    }
    CHECK(from == session);
    if (dead && type != 0x01000004) { if (type == 0x01000006) reply(session, {packet(type, 4, port, 0)}); return; }
    switch (type) {
    case 0x030001a9:                                         // the core: refused by the fuses as they are read; 4 is not looked at
      named.push_back(p[8]);
      if (disabled(p[8])) return refuse("vDec_SetProperty_c2: Configured core 1 is not supported", type);
      coreIndex = p[8] >> 1 & 1;
      break;
    case 0x01000005:
      if (disabled(1u << coreIndex)) return refuse("vDec_Start: Configured core 0 is not supported", type);
      (port == 1 ? input : output) = true;
      if (sample >= 0) stream(type, port, p);
      break;
    case 0x01000008:
      for (const auto &b : kept) reply(session, {packet(0x01000009, 0, 1, 5, b)});
      kept.clear();
      break;
    case 0x03000100: case 0x03000101: case 0x03000104:
      if (sample >= 0) stream(type, port, p);
      break;
    case 0x01000009: {
      if (sample >= 0) { stream(type, port, p); break; }
      std::vector<uint32_t> b(p + 8, p + 24);
      (void)behind(b[2]);
      (void)behind(b[2] + b[5] - 1);                         // the whole buffer is there
      CHECK(b[0] != 5);                                      // that one is for AV1
      if (b[10] & 1) { ++released; b[10] = 1; kept.push_back(b); break; }
      if (b[0] == 2) raws.push_back(b);
      if (b[0] == 1) {
        CHECK(input && b[7] == sizeof session::kAccessUnit && !memcmp(behind(b[2]), session::kAccessUnit, sizeof session::kAccessUnit));
        coreAtPicture = coreIndex;
        if (coreIndex) break;                                // the core that is not there: silence
        b[7] = b[8] = b[9] = 0;
        reply(session, {packet(type, 0, 1, 5, b)});
        reply(session, {packet(0x0100000c, 0, 1, 0), packet(0x03000103, 0, 1, 1, {0x014000f0}), packet(0x03000105, 0, 1, 13, {0, 0}), packet(0x0300010f, 0, 1, 1, {0x00080008}),
                        packet(0x03000120, 0, 1, 1, {1}), packet(0x03000124, 0, 1, 1, {4}), packet(0x03000128, 0, 1, 1, {2}), packet(0x03000107, 0, 1, 1, {0}),
                        packet(0x03000108, 0, 1, 1, {4}), packet(0x03000155, 0, 1, 1, {0x14000003})});
      }
      break;
    }
    case 0x01000007: {
      if (sample >= 0) { stream(type, port, p); break; }
      CHECK(output && raws.size() == 4 && !coreIndex);
      reply(session, {packet(type, 1, 1, 0)});
      auto b = raws.back();
      b[7] = 147456; b[8] = session::kTimestamp; b[9] = 0; b[10] = 0;
      for (unsigned y = 0; y < 240; ++y) for (unsigned x = 0; x < 320; ++x) *behind(b[2] + y * 384 + x, 0x1943) = f.badPicture && !x ? 65 : 64;
      for (unsigned y = 0; y < 120; ++y) for (unsigned x = 0; x < 320; ++x) *behind(b[2] + 98304 + y * 384 + x, 0x1943) = x & 1 ? 160 : 96;
      ++pictures;
      reply(session, {packet(0x01000009, 0, 2, 5, b), packet(0x03000162, 0, 2, 1, {1})});
      b = raws.front();
      b[10] = 0x10000000;
      reply(session, {packet(0x01000009, 0, 2, 5, b)});
      break;
    }
    case 0x01000006: reply(session, {packet(type, 1, port, 0)}); break;
    case 0x01000004: closed = true; reply(session, {packet(type, 1, 0, 0)}); break;
    }
  }
};

struct Outcome { int rc; std::string log; };
// One run, and what has to be true after each, however it ended.
static Machine *run(unsigned level, Faults f, int expected, bool kept = false)
{
  auto *m = new Machine(f);
  const auto before = m->r;
  auto *b = new Bringup<Machine>(*m);
  const int rc = b->run(level);
  if (rc != expected) { std::printf("level %u ended with %d (%s), not %d\n%s", level, rc, errorName(rc), expected, m->log.c_str()); ++failures; }
  CHECK(!m->violations && (!m->running || f.step == 5) && !m->supplyOn && !b->pst.on);
  for (uint32_t c : {kGccVideoAhb, kGccVideoXo, kGccVideoAxi0, kGccVideoAxi1}) CHECK(m->reg(kGcc + c) == before.at(kGcc + c));
  for (uint32_t g : {kCcMvs0cGdsc, kCcMvs0Gdsc}) CHECK(!(m->reg(kVideoCc + g) >> 31) && (m->reg(kVideoCc + g) & 1) && !(m->reg(kVideoCc + g) & 2));
  for (uint32_t c : {kCcMvs0cClk, kCcMvs0cFreerun, kCcMvs0Clk, kCcMvs0Freerun}) CHECK(!(m->reg(kVideoCc + c) & 5));
  for (uint32_t c : {surfaceVideo::kClockBus, surfaceVideo::kClockSleep, surfaceVideo::kClockCrystal}) CHECK(m->reg(kVideoCc + c) == before.at(kVideoCc + c));
  CHECK(!(m->reg(kVideoCc) & 1) && !(m->reg(kVideoCc + kPllOpmode) & 1));
  if (!kept) for (const auto &e : before) if (e.first >= kSmmu && e.first < kSmmu + kSmmuBytes) CHECK(m->reg(e.first) == e.second);   // others' entries and contexts
  if (!kept) for (unsigned n = 0; n < 186; ++n) if (!before.count(kSmmu + 0x800 + 4 * n)) CHECK(!(m->reg(kSmmu + 0x800 + 4 * n) >> 31));
  CHECK(m->given == (level >= 2 && m->memories && !kept));
  CHECK(!m->steps[int(FirmwareStep::Hand)] || f.step == 2 || m->steps[int(FirmwareStep::Stop)] == 1);
  delete b;
  return m;
}
static bool has(const Machine *m, const char *text) { return m->log.find(text) != std::string::npos; }

int main()
{
  Machine *m = run(1, {}, kOk);
  CHECK(!m->memories && has(m, "version 80520000 fuses 88000800") && !m->steps[0]);
  m = run(2, {}, kOk);
  CHECK(has(m, "taken: 5 for the firmware, 6 for the buffers; entries 182 181 180 179 175"));   // the lowest contexts, the highest entries
  m = run(3, {}, kOk);
  CHECK(has(m, "IT ANSWERS") && has(m, "video-firmware.3.6-aeb98f00") && m->ranges == 3 && !m->session);
  m = run(4, {}, kOk);                                      // Microsoft's firmware: 4 to name it, 2 while a port starts, 4 again
  CHECK(has(m, "picture: DONE: decoded 1, as it has to be 1") && m->pictures == 1 && m->coreAtPicture == 0 && m->released == 4);
  CHECK((m->named == std::vector<uint32_t>{4, 2, 4, 2, 4}));
  Faults late;
  late.version = "QC_IMAGE_VERSION_STRING=vfw-3.6:rel0048";  // Qualcomm's later one: the core's own number, once
  m = run(4, late, kOk);
  CHECK((m->named == std::vector<uint32_t>{1}) && m->pictures == 1);
  Faults whole;
  whole.fuse = 0x80000800;                                  // a chip whose fuses mark no core
  m = run(4, whole, kOk);
  CHECK((m->named == std::vector<uint32_t>{1}));

  // Everything that can go wrong leaves the machine as it was.
  Faults f;
  f.deadSwitch = kCcMvs0cGdsc; run(4, f, kErrGdsc);
  f.deadSwitch = kCcMvs0Gdsc; run(4, f, kErrGdsc);
  f = {}; f.noPll = true; run(1, f, kErrPll);
  f = {}; f.taken = true; m = run(2, f, kErrSmmu); CHECK(has(m, "somebody's entry covers a stream"));
  f = {}; f.lowContext = true; m = run(2, f, kOk); CHECK(has(m, "taken: 6 for the firmware, 7 for the buffers"));
  f = {}; f.step = 1; m = run(4, f, kErrFwFile); CHECK(!m->memories && !has(m, "supply"));      // no firmware: nothing is even switched on
  f.step = 2; run(4, f, kErrScm);
  f.step = 3; run(4, f, kErrFwImage);
  f.step = 4; run(4, f, kErrScm);
  f.step = 5; run(3, f, kErrSmmu, true);                    // it does not stop: its memory is not given back
  f.step = 6; run(3, f, kErrScm);
  f = {}; f.silent = true; m = run(4, f, kErrHfiTimeout); CHECK(has(m, "no answer: started 0, version 0"));
  f = {}; f.badPicture = true; m = run(4, f, kErrHfi); CHECK(has(m, "NOT done"));
  f = {}; f.stuck = true; run(2, f, kErrSmmu, true);        // an entry that does not go away

  // Level 5: the streams of real sizes.
  const bool streams = getenv("SURFACE_VIDEO_PICTURES") != nullptr;
  if (streams) {
    const unsigned all = session::kSampleCount, each = session::kSampleFrames;
    m = run(5, {}, kOk);
    CHECK(has(m, "streams: 6 of 6 right") && m->streams == all && m->pictures == 1 + all * each && m->drains == all && m->coreAtPicture == 0);
    m = run(5, late, kOk);
    CHECK(has(m, "streams: 6 of 6 right"));
    f = {}; f.badStream = 2; m = run(5, f, kErrHfi);        // one wrong point in one picture of one stream, and the others go on
    CHECK(has(m, "VP9 1920x1080: NOT right: 3 of 4 pictures right") && has(m, "VP9 1920x1080: picture 2 is not as it has to be") && has(m, "streams: 5 of 6 right"));
    f = {}; f.lostStream = 3; m = run(5, f, kErrSysError);    // the firmware itself gives up: no other stream is tried
    CHECK(has(m, "AV1 1920x1080: NOT right: 0 of 4") && has(m, "not asked for the other 2") && has(m, "streams: 3 of 6 right"));
    f = {}; f.deafStream = 0; m = run(5, f, kErrHfi);       // a stream it does not take: the others go on
    CHECK(has(m, "H.264 1920x1080: NOT right: 0 of 4") && has(m, "streams: 5 of 6 right"));
  } else std::printf("no ffmpeg here: level 5 (streams of real sizes) is not tried\n");
  if (failures) return 1;
  std::printf("PASS: the video unit up to a decoded picture, %sand everything taken back after each of %u failures\n", streams ? "six streams of real sizes, " : "", streams ? 16u : 13u);
  return 0;
}
