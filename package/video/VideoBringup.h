// SPDX-License-Identifier: GPL-2.0-only
// The video unit brought up by hand, one step further with each level, and everything taken back at the end whatever happened:
//   1  power and clocks on, its registers looked at, off
//   2  and the two contexts of the I/O memory unit, with the memory for the queues behind them
//   3  and the firmware: loaded, checked and started by the secure world, first words exchanged, its version asked
//   4  and one small H.264 picture, which is in this file set (VideoFixture.h), decoded and compared with what it has to be
//   5  and short streams of real sizes (VideoSamples.h: H.264, H.265, VP9 and AV1 at 1920x1080, H.264 and ten-bit H.265 at 3840x2160), each a
//      session of its own the way a player would run it, every picture compared. One that fails does not keep the others from being tried
//      as long as the firmware goes on. Written 2027-01-01, host tests only.
// Written for this port after VideoBringup.h and VideoFirmware.h of yzddmr6/onepluspad-2pro-macos 1.0.1 (Leo Zhang, BSD-2-Clause-Patent; LICENSE
// here), whose session (VideoSession.h) runs unchanged on what this class offers it. The order is Linux's (iris_core.c iris_core_init, and
// iris_firmware.c for a machine without Qualcomm's hypervisor).
//
// The owner's Hw (package/yoga-usb/SurfaceVideo.cpp, and the model in tests/surface-video.cpp), besides VideoOps.h's and VideoPower.h's:
//   bool memory(Memory &) / void memoryBack()        the queues, the tables and the pictures' memory, zeroed; cached, whole 4 KiB pages
//   void clean(const void *, uint64_t)               the processor's caches written out for this piece
//   void sumStart() / sumAdd(const void *, uint32_t) / sumEnd(uint8_t [32])      a SHA-256, one at a time
//   int firmware(FirmwareStep)                       0, or the number that says why not (the Hw has logged it)
//   int range(unsigned n)                            the secure world told of kRanges[n]
#pragma once
#include "VideoPower.h"
#include "VideoSmmu.h"
#include "VideoSession.h"
#include "VideoSamples.h"

namespace sm8750video {

struct Memory {
  static constexpr unsigned kTablePages = 212;              // two sets: 8 for the firmware's 12 MiB, the rest for the queues and pictures
  static constexpr unsigned kFirmwareTablePages = 9;
  volatile uint32_t *queues = nullptr;                      // kUcBytes
  uint64_t *tables = nullptr;                               // kTablePages pages, one piece
  uint64_t tablesAt = 0;
  volatile uint8_t *arena = nullptr;                        // arenaBytes, which is asked for
  uint32_t arenaBytes = session::kAvcArenaBytes;
  uint64_t (*page)(void *, const volatile void *) = nullptr;   // the physical address of a page of the two above, 0: not to be had
  void *context = nullptr;
  unsigned physicalBits = 36;
};
enum class FirmwareStep { Fetch, Hand, Place, Go, Stop };

template <class Hw>
class Bringup {
 public:
  static constexpr uint32_t kSampleArena = 384u << 20;      // level 5: the largest sample needs 367 MiB
  explicit Bringup(Hw &hw) : hw(hw), ops(hw, log), power(ops, pst) {}
  Hw &hw;
  WriteLog log;
  Ops<Hw> ops;
  PowerState pst;
  Power<Ops<Hw>> power;
  vsmmu::Routes routes;
  vsmmu::Tables firmwareTables, tables;
  vsmmu::Plan &plan = routes.side[vsmmu::kBufferSide];
  Memory memory;
  hfi::Mem mem;
  hfi::Ids ids;
  hfi::Router router;
  uint32_t tx[hfi::kBufferWords] = {}, rx[hfi::kBufferWords] = {};
  struct { uint32_t fsr = 0; } rep;
  unsigned watchdogSamples = 0, watchdogSeen = 0, rxEvents = 0, firmwareLines = 0;
  uint32_t fuses = 0;
  char version[kHfiVersionChars] = {};
  session::Layout layout;
  session::Result picture;
  unsigned samplesRight = 0;
  uint8_t row[8192] = {};                                   // one row of a picture, out of memory that is not in a cache
  bool started = false, taken = false;

  // Which number selects the one core, and which one the firmware wants to hear while a port starts. The core of this chip is core 0 (number 1).
  // Its fuse word marks one of two; firmware up to January 2026 (video-firmware.3.6-aeb98f00, Microsoft's) reads the marks the wrong way round
  // and refuses the core that is there: "Configured core 1 is not supported, Monitor=88000800". It checks the number when it is named and when a
  // port starts, and uses it per picture. 4 names core 0 and passes the first check; 2 passes the second. Found and shown to work, with every
  // codec, by theflyingrahul/linux-hp-omnibook-5-glymur (846cc5c6: docs/video-iris-firmware-2026-12-24.md, docs/video-late-core-2026-12-25.md,
  // patch 0179). Qualcomm's own later firmware (vfw-3.6:rel0048 of October) needs none of it and takes 1.
  bool turned() const
  {
    if ((fuses & (surfaceVideo::kFuse0 | surfaceVideo::kFuse1)) != surfaceVideo::kFuse0) return false;
    for (const char *v = version; *v; ++v)
      if (v[0] == 'v' && v[1] == 'f' && v[2] == 'w' && v[3] == '-') return false;
    return true;
  }
  uint32_t sessionCore() const { return turned() ? surfaceVideo::kCoreAlias : 1; }
  uint32_t startCore() const { return turned() ? 2 : 0; }

  int run(unsigned level)
  {
    int rc = level >= 3 ? firmware(FirmwareStep::Fetch, kStepFwFile, "the firmware from the system disk") : kOk;
    if (!rc && level >= 2) rc = prepare(level);
    if (!rc) rc = up(level);
    const int back = down();
    if (taken) {
      if (back != kErrSmmu) hw.memoryBack();
      else hw.note("the memory is kept: the I/O memory unit still knows it");
    }
    return rc ? rc : back;
  }

  // ---- what VideoSession.h uses ------------------------------------------------------------------------------------------------------------
  int send(uint32_t bytes, const char *what)
  {
    const int rc = hfi::write(mem, hfi::kCmdq, tx, bytes, [this] { hw.barrier(); });
    if (rc) {
      hw.note("queue: no room for %s (%d)", what, rc);
      return kErrHfi;
    }
    hw.barrier();
    hw.wr(kIris + kCpuIcSoftInt, kSoftIntH2a);              // rung every time: not one of the writes that are logged once
    return kOk;
  }
  void packetTrace(const char *, unsigned, const uint32_t *, uint32_t) {}     // the session logs what it reads
  void drainDebug()
  {
    char line[160];
    for (unsigned n = 0; n < 64; ++n) {
      uint32_t bytes = 0;
      if (hfi::read(mem, hfi::kDbgq, rx, sizeof rx, &bytes, [this] { hw.barrier(); })) return;
      if (hfi::debugText(rx, bytes, line, sizeof line) && ++firmwareLines <= 400) hw.note("firmware: %s", line);
    }
  }

 private:
  int firmware(FirmwareStep what, int step, const char *words)
  {
    hw.stage(step, words);
    const int rc = hw.firmware(what);
    if (rc) hw.note("firmware: not done: %d", rc);
    return !rc ? kOk : what == FirmwareStep::Fetch ? kErrFwFile : what == FirmwareStep::Place ? kErrFwImage : kErrScm;
  }
  int prepare(unsigned level)
  {
    hw.stage(kStepSmmuTables, "memory for the queues, the tables and the pictures");
    taken = true;                                           // also what was had when it was not enough
    memory.arenaBytes = level >= 5 ? kSampleArena : session::kAvcArenaBytes;
    if (!hw.memory(memory) || !memory.queues || !memory.tables || !memory.arena || !memory.page) return kErrNoMemory;
    firmwareTables.cpu = memory.tables;
    firmwareTables.pa = memory.tablesAt;
    firmwareTables.pages = Memory::kFirmwareTablePages;
    tables.cpu = memory.tables + 512 * Memory::kFirmwareTablePages;
    tables.pa = memory.tablesAt + 4096 * Memory::kFirmwareTablePages;
    tables.pages = Memory::kTablePages - Memory::kFirmwareTablePages;
    bool well = firmwareTables.reset() && tables.reset() && layout.init();
    for (uint32_t at = 0; well && at < surfaceVideo::kFirmwareRoom; at += 4096) well = firmwareTables.map(at, surfaceVideo::kFirmwareAt + at, vsmmu::kProgram);
    auto put = [&](uint32_t address, const volatile uint8_t *from, uint32_t bytes) {
      for (uint32_t at = 0; well && at < bytes; at += 4096) {
        const uint64_t physical = memory.page(memory.context, from + at);
        well = physical && !(physical >> memory.physicalBits) && tables.map(address + at, physical, vsmmu::kShared) && tables.walk(address + at) == physical;
      }
    };
    put(kIovaBase, reinterpret_cast<const volatile uint8_t *>(memory.queues), kUcBytes);
    layout.place(session::kArenaBase, memory.arena);
    if (level >= 5) put(session::kArenaBase, memory.arena, memory.arenaBytes);   // the plans change from stream to stream, the memory stays
    else if (level >= 4)
      for (unsigned i = 0; well && i < layout.used; ++i) put(layout.buf[i].iova(), memory.arena + layout.buf[i].off, (layout.buf[i].capacity + 4095) & ~4095u);
    mem.uc = memory.queues;
    mem.iova = kIovaBase;
    hfi::initQueues(mem);
    hw.barrier();
    hw.clean(memory.tables, 4096ull * Memory::kTablePages);
    hw.note("memory: tables at %llx, %u and %u pages of them used; queues at %x, pictures at %x (%u KiB): %s", (unsigned long long)memory.tablesAt, firmwareTables.used, tables.used,
            kIovaBase, session::kArenaBase, layout.bytes / 1024, well ? "each page found again" : "NOT usable");
    return well ? kOk : kErrNoMemory;
  }
  int up(unsigned level)
  {
    int rc = power.on();
    if (rc) return rc;
    hw.stage(kStepReadout, "the unit's registers read");
    power.registers();
    const uint32_t is = ops.rd(kIris + kWrapperHwVersion), status = ops.rd(kIris + kCtrlStatus);
    fuses = ops.rd(kIris + kFuseMonitor);
    if (is == ~0u || !is || status || !(ops.rd(kIris + kCorePowerStatus) & kCorePowered)) return kErrReadout;
    if (level < 2) return kOk;

    hw.stage(kStepSmmuPlan, "the I/O memory unit read: free entries and contexts");
    if (const char *why = vsmmu::plan(ops, routes, memory.physicalBits)) return refused(why);
    hw.stage(kStepSmmuRoute, "a context for the firmware's stream");
    if (const char *why = vsmmu::context(ops, routes, vsmmu::kFirmwareSide, firmwareTables.pa)) return refused(why);
    hw.stage(kStepSmmuRoute, "a context for the buffers' streams");
    if (const char *why = vsmmu::context(ops, routes, vsmmu::kBufferSide, tables.pa)) return refused(why);
    hw.stage(kStepSmmuRoute, "the five streams sent to them");
    for (unsigned n = 0; n < vsmmu::kEntries; ++n)
      if (const char *why = vsmmu::entry(ops, routes, n)) return refused(why);
    if (level < 3) return faults("with nothing running") ? kErrFault : kOk;

    if ((rc = firmware(FirmwareStep::Hand, kStepPasInit, "the firmware's header to the secure world"))) return rc;
    started = true;                                         // from here on the secure world is told to stop it
    if ((rc = firmware(FirmwareStep::Place, kStepPasSegments, "the firmware into its memory"))) return rc;
    if ((rc = firmware(FirmwareStep::Go, kStepPasAuth, "the firmware checked and the unit's processor started"))) return rc;
    hw.stage(kStepMpVideoVar, "the secure world told which addresses are whose");
    for (unsigned n = 0; n < 3; ++n)
      if (hw.range(n)) return kErrScm;
    hw.stage(kStepBoot, "the firmware told where its queues are");
    uint32_t said = 0;
    rc = hfi::boot(ops, kIovaBase, &said);
    if (faults("after the firmware's start") || rc) {
      reason();
      return rc ? rc : int(kErrFault);
    }
    hw.stage(kStepHwMode, "the core's power to the firmware");
    if (!power.toFirmware()) return kErrGdsc;
    if ((rc = greet())) {
      faults("after the first words");
      reason();
      power.registers();
      return rc;
    }
    if (level < 4) return kOk;
    session::SelfTest<Bringup<Hw>> test(*this, layout);
    hw.note("picture: %u bytes of H.264, 320x240; the core is named with %u%s", unsigned(sizeof session::kAccessUnit), sessionCore(),
            startCore() ? ", and with 2 while a port starts (this firmware reads the fuses the wrong way round)" : "");
    rc = test.run();
    picture = test.r;
    faults("after the picture");
    if (rc) {
      reason();
      power.registers();
    }
    hw.note("picture: %s: decoded %u, as it has to be %u, sent %u and given back %u, format told %u, buffers released %u, stopped %u %u, closed %u",
            rc ? "NOT done" : "DONE", picture.decoded, unsigned(picture.checksum), picture.etb, picture.ebd, picture.psc, picture.releases, unsigned(picture.stopRaw),
            unsigned(picture.stopInput), unsigned(picture.closed));
    return rc || level < 5 ? rc : samples();
  }
  // Every sample in turn. The result is the first failure's; the log has one line for each.
  int samples()
  {
    int first = kOk;
    for (unsigned n = 0; n < session::kSampleCount; ++n) {
      bool on = false;
      const int rc = sample(session::kSamples[n], n, &on);
      if (rc && !first) first = rc;
      if (on) continue;
      hw.note("streams: the firmware is not asked for the other %u", session::kSampleCount - 1 - n);
      break;
    }
    hw.note("streams: %u of %u right", samplesRight, session::kSampleCount);
    return first;
  }
  bool same(const session::Sample &x, const volatile uint8_t *from, unsigned n)
  {
    const uint32_t bytes = x.width * (x.bits > 8 ? 2 : 1);
    if (bytes > sizeof row) return false;
    hw.sumStart();
    for (unsigned plane = 0; plane < 2; ++plane)
      for (uint32_t y = 0; y < (plane ? x.height / 2 : x.height); ++y) {
        memcpy(row, const_cast<const uint8_t *>(from) + (plane ? layout.geo.uvOffset : 0) + uint64_t(layout.geo.stride) * y, bytes);
        hw.sumAdd(row, bytes);
      }
    uint8_t digest[32];
    hw.sumEnd(digest);
    return !memcmp(digest, x.sum[n], 32);
  }
  // `on`: the firmware is in order and the next stream may be tried.
  int sample(const session::Sample &x, unsigned number, bool *on)
  {
    *on = true;
    layout.limit = memory.arenaBytes;
    if (!layout.initCodec(x.codec, x.codedWidth, x.codedHeight, x.bits, x.references)) {
      hw.note("stream %s: no plan for its buffers", x.name);
      return kErrNoMemory;
    }
    layout.place(session::kArenaBase, memory.arena);
    hw.note("stream %s: %u buffers, %u MiB, %u pictures for reference and %u to give out", x.name, layout.used, layout.bytes >> 20, layout.dpbCount, layout.rawCount);
    session::SelfTest<Bringup<Hw>> t(*this, layout);
    t.streaming = true;
    t.checkGolden = false;
    t.sessionId = session::kSessionId + 1 + number;
    t.activeWidth = x.width;
    t.activeHeight = x.height;
    t.expectedPoc = 0;
    t.expectedProfile = x.profile;
    t.expectedLevel = x.level;
    t.expectedDepth = x.bits;
    t.psc.poc = 0;
    t.psc.profile = x.profile;
    t.psc.level = x.level;
    t.psc.depth = x.bits << 16 | x.bits;
    t.psc.n = caps::findById(x.codec)->defaultMinOutput;
    t.psc.resolution = x.codedWidth << 16 | x.codedHeight;
    t.psc.crop[0] = 0;
    t.psc.crop[1] = (x.codedWidth - x.width) << 16 | (x.codedHeight - x.height);
    t.initialPsc = t.psc;

    const uint64_t base = session::kTimestamp + 1000ull * number;
    const uint8_t *from[session::kSampleFrames];
    uint64_t sent[session::kSampleFrames] = {};
    uint32_t took[session::kSampleFrames] = {}, at = 0;
    for (unsigned n = 0; n < session::kSampleFrames; at += x.unit[n++]) from[n] = x.bytes + at;
    unsigned given = 1, back = 0, right = 0, wrong = 0;
    sent[0] = hw.nowUs();
    t.token = base;
    t.accessUnit = from[0];
    t.accessUnitBytes = x.unit[0];
    int rc = t.transaction();
    while (!rc && back < session::kSampleFrames) {
      if ((rc = t.pump())) break;
      typename session::SelfTest<Bringup<Hw>>::OutputFrame f;
      while (!rc && t.popOutput(f)) {
        const uint64_t n = f.token - base;
        ++back;
        if (n < session::kSampleFrames) took[n] = uint32_t(hw.nowUs() - sent[n]);
        if (f.index == ~0u || n >= session::kSampleFrames) { ++wrong; rc = kErrHfi; break; }
        hw.barrier();
        const session::Buffer *b = layout.find(session::Raw, f.index);
        if (b && f.bytes && same(x, memory.arena + b->off, unsigned(n))) ++right;
        else {
          ++wrong;
          if (b) hw.note("stream %s: picture %u is not as it has to be: %u bytes, begins %02x %02x %02x %02x, colours %02x %02x %02x %02x", x.name, unsigned(n), f.bytes,
                         memory.arena[b->off], memory.arena[b->off + 1], memory.arena[b->off + 2], memory.arena[b->off + 3], memory.arena[b->off + layout.geo.uvOffset],
                         memory.arena[b->off + layout.geo.uvOffset + 1], memory.arena[b->off + layout.geo.uvOffset + 2], memory.arena[b->off + layout.geo.uvOffset + 3]);
        }
        rc = t.releaseOutput(f.index, f.token);
      }
      if (!rc && given < session::kSampleFrames) {
        sent[given] = hw.nowUs();
        const int r = t.streamSubmit(from[given], x.unit[given], base + given);
        if (!r) ++given;
        else if (r != 1) rc = r;                            // 1: both inputs are still in use
      }
      if (!rc && back < session::kSampleFrames) hw.sleepMs(1);
    }
    if (!rc) rc = t.beginDrain();                           // the end of the stream, as a player says it
    while (!rc) {
      if ((rc = t.pump())) break;
      const int s = t.drainStatus();
      if (s == 1) break;
      if (s == 2) rc = kErrHfi;
      else if (s < 0) rc = s;
      else hw.sleepMs(1);
    }
    const bool recover = rc && t.sessionRecoverable();
    const int closed = t.shutdown(true, recover);
    const bool fault = faults("after the stream");
    *on = !closed && !fault && !t.coreFatal && (!rc || recover);
    if (!rc && wrong) rc = kErrHfi;
    if (!rc && (closed || fault)) rc = closed ? closed : int(kErrFault);
    if (!rc) ++samplesRight;
    hw.note("stream %s: %s: %u of %u pictures right (%u given, %u back), us for each %u %u %u %u; the firmware wanted %u for reference, told coded %ux%u, profile %u, level %u; "
            "closed %d",
            x.name, rc ? "NOT right" : "RIGHT", right, session::kSampleFrames, given, back, took[0], took[1], took[2], took[3], t.psc.n, t.psc.resolution >> 16, t.psc.resolution & 65535,
            t.psc.profile, t.psc.level, closed);
    if (rc) reason();
    return rc;
  }
  // The first words: start, write your log, what are you, and the core may sleep between pictures.
  int greet()
  {
    hw.stage(kStepHfiSend, "the first words to the firmware");
    const uint64_t t0 = hw.nowUs();
    int rc = send(hfi::sysInit(tx, ids), "its start");
    if (!rc) rc = send(hfi::debugLog(tx, ids, 0x1b), "the log it is to write");
    if (!rc) rc = send(hfi::imageVersion(tx, ids), "the question for its version");
    if (!rc) rc = send(hfi::interframePowerCollapse(tx, ids), "sleep between pictures");
    if (rc) return rc;
    hfi::Reply r;
    while (!r.initDone || !r.version) {
      for (unsigned n = 0; n < 16; ++n) {
        uint32_t bytes = 0;
        const int got = hfi::read(mem, hfi::kMsgq, rx, sizeof rx, &bytes, [this] { hw.barrier(); });
        if (got == 1) break;
        ++rxEvents;
        if (got || !hfi::parse(rx, bytes, r)) {
          hw.note("firmware: an answer that cannot be read (%d, %u bytes)", got, bytes);
          return kErrHfi;
        }
      }
      drainDebug();
      if (r.sysError || r.initFailed) {
        hw.note("firmware: refuses to start: %08x (%08x)", r.errorType, r.errorFlags);
        return kErrSysError;
      }
      if (ops.rd(kIris + kWrapperIntrStatus) & kWrapperIntrA2hWd) return kErrWatchdog;
      if (hw.nowUs() - t0 > 2 * kHfiResponseMs * 1000ull) {
        hw.note("firmware: no answer: started %u, version %u; commands read %u of %u words, answers written %u", unsigned(r.initDone), unsigned(r.version),
                mem.ld(hfi::qhdr(hfi::kCmdq) + hfi::kQRead), mem.ld(hfi::qhdr(hfi::kCmdq) + hfi::kQWrite), mem.ld(hfi::qhdr(hfi::kMsgq) + hfi::kQWrite));
        return kErrHfiTimeout;
      }
      hw.sleepMs(1);
    }
    unsigned n = 0, i = 0;                                  // the text comes with a line's worth of blanks or a label in front
    while (r.text[i] == ' ') ++i;
    for (; r.text[i] && n + 1 < sizeof version; ++i) version[n++] = r.text[i];
    while (n && version[n - 1] == ' ') --n;
    version[n] = 0;
    hw.note("firmware: IT ANSWERS after %llu us: %s", (unsigned long long)(hw.nowUs() - t0), version);
    return kOk;
  }
  int down()
  {
    bool stopped = true;
    if (started) {
      stopped = !firmware(FirmwareStep::Stop, kStepPasShutdown, "the firmware stopped");
      pst.pasUnloaded = true;
    }
    started = false;
    int rc = kOk;
    if (routes.contexts || routes.entries) {
      hw.stage(kStepSmmuTeardown, "the streams and contexts away again");
      if (!vsmmu::down(ops, routes)) rc = kErrSmmu;
    }
    if (pst.supply) {
      const int off = power.off();
      if (!rc) rc = off;
    }
    // A firmware that did not stop may still use the memory: it is kept.
    return !stopped ? int(kErrSmmu) : rc;
  }
  int refused(const char *why)
  {
    hw.note("I/O memory unit: %s", why);
    return kErrSmmu;
  }
  bool faults(const char *when)
  {
    bool any = false;
    for (unsigned s = 0; s < routes.contexts; ++s) {
      const vsmmu::Fault f = vsmmu::fault(routes.side[s], ops);
      if (!(f.fsr & vsmmu::kFsrFaults)) continue;
      any = true;
      rep.fsr |= f.fsr & vsmmu::kFsrFaults;
      hw.note("I/O memory unit %s: the %s context refused an access: status %08x, address %x%08x, access %08x, stream %x", when, s ? "buffers'" : "firmware's", f.fsr, f.farHi,
              f.farLo, f.fsynr0, f.cbfrsynra & 0xffff);
    }
    return any;
  }
  void reason()                                             // what the firmware leaves when it gives up
  {
    char text[160];
    drainDebug();
    hfi::sfrText(mem, text, sizeof text);
    if (text[0]) hw.note("firmware: its last words: %s", text);
  }
};

}  // namespace sm8750video
