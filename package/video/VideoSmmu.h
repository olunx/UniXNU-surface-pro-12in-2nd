// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the video unit sees of the memory: two contexts of the chip's I/O memory unit (an SMMU-500 at 0x15000000), made for its streams and
// taken down again. Rewritten for this port after VideoSmmu.h of yzddmr6/onepluspad-2pro-macos 1.0.1 (Leo Zhang; LICENSE here): the tables,
// the context's words and their order (Linux's arm_smmu_write_context_bank) are from there. Different here:
//   - No hypervisor stands between this system and the unit, so the firmware's own stream needs an entry as well: the memory its program was
//     loaded into, seen at address 0, readable, writable and executable for the privileged side only (iris_firmware.c; memory a program without
//     privilege may write is not executable for one with it). That is the first context; the queues and buffers are the second.
//   - Contexts are taken from the lowest free one up, as Linux takes them. The two starts that ended in a second with a context of the audio
//     processor's (porting.toml, boots 54 and 55) had taken the highest: the firmware's own lie there (108 to 110 of this unit).
//   - Only the context's own translations are thrown away, never everybody's.
// The owner calls stage() before every group of accesses, so that a start that ends here names the group.
#pragma once
#include "VideoOps.h"

namespace sm8750video {
namespace vsmmu {

constexpr uint32_t kScr0 = 0x000, kIdr0 = 0x020, kIdr1 = 0x024, kIdr2 = 0x028;
constexpr uint32_t smrOffset(unsigned n) { return 0x800 + 4 * n; }
constexpr uint32_t s2crOffset(unsigned n) { return 0xc00 + 4 * n; }
constexpr uint32_t kSctlr = 0x000, kResume = 0x008, kTcr2 = 0x010, kTtbr0Lo = 0x020, kTtbr0Hi = 0x024, kTtbr1Lo = 0x028, kTtbr1Hi = 0x02c, kTcr = 0x030,
                   kContextIdr = 0x034, kMair0 = 0x038, kMair1 = 0x03c, kFsr = 0x058, kFarLo = 0x060, kFarHi = 0x064, kFsynr0 = 0x068, kTlbiAll = 0x618,
                   kTlbSync = 0x7f0, kTlbStatus = 0x7f4;
constexpr uint32_t kSctlrM = 1u << 0, kSctlrVideo = 1u << 0 | 1u << 1 | 1u << 2 | 1u << 5 | 1u << 12;   // M TRE AFE CFRE ASIDPNE
constexpr uint32_t kCbarStage1 = 1u << 16 | 0xfu << 12 | 3u << 8, kCba2rVa64 = 1;
constexpr uint32_t kTcrVideo = 32u | 1u << 8 | 1u << 10 | 3u << 12 | 1u << 23;   // 4 GiB, walks shared and cached, the upper half off
constexpr uint32_t kMair0Video = 0xf404ff44u;
constexpr uint32_t kFsrFaults = 0xc00001feu, kFsrSs = 1u << 30, kS2crFields = 0x300ffu;
constexpr unsigned kPaBits[6] = {32, 36, 40, 42, 44, 48}, kSyncPolls = 10000;
constexpr uint32_t kZeroCopyBase = 0x40000000u, kZeroCopyEnd = kIovaBase;   // for buffers of other owners, later

// ---------------------------------------------------------------------------------------------------------------------- tables
// 4 KiB pages below 4 GiB: one first table (four entries of 1 GiB), then second and third ones as they are needed.
constexpr uint64_t kOutMask = 0x0000fffffffff000ull, kTableEntry = 3, kPageEntry = 3 | 1ull << 10 | 1ull << 11;   // page, used, this context's own
constexpr uint64_t kShared = 3ull << 8 | 1ull << 2 | 1ull << 6;     // as the processor's cached memory, for both sides
constexpr uint64_t kProgram = 2ull << 8;                            // not cached, for the privileged side alone: the firmware
struct Tables {
  uint64_t *cpu = nullptr, pa = 0;
  unsigned pages = 0, used = 0;
  bool reset()
  {
    if (!cpu || (pa & 4095) || !pages) return false;
    for (unsigned i = 0; i < 512; ++i) cpu[i] = 0;
    used = 1;
    return true;
  }
  bool map(uint32_t iova, uint64_t physical, uint64_t how)
  {
    if (!used || ((iova | physical) & 4095)) return false;
    uint64_t *table = cpu;
    const unsigned at[2] = {iova >> 30, iova >> 21 & 511};
    for (const unsigned i : at) {
      if (!(table[i] & 1)) {
        if (used == pages) return false;
        uint64_t *next = cpu + 512 * used;
        for (unsigned k = 0; k < 512; ++k) next[k] = 0;
        table[i] = (pa + 4096ull * used++) | kTableEntry;
      }
      table = cpu + ((table[i] & kOutMask) - pa) / 8;
    }
    table[iova >> 12 & 511] = physical | kPageEntry | how;
    return true;
  }
  // What the unit will make of an address, 0: a fault. For the check before it is used.
  uint64_t walk(uint32_t iova) const
  {
    const uint64_t *table = cpu;
    const unsigned at[2] = {iova >> 30, iova >> 21 & 511};
    for (const unsigned i : at) {
      if ((table[i] & 3) != 3) return 0;
      table = cpu + ((table[i] & kOutMask) - pa) / 8;
    }
    const uint64_t leaf = table[iova >> 12 & 511];
    return (leaf & 3) == 3 ? (leaf & kOutMask) | (iova & 4095) : 0;
  }
};

// ---------------------------------------------------------------------------------------------------------------------- the unit
struct Plan {                                               // one context and the entries that send streams to it
  unsigned bank = ~0u, pages = 0, pasize = 0;
  uint32_t cb() const { return (pages + bank) * 4096; }
};
constexpr unsigned kFirmwareSide = 0, kBufferSide = 1, kEntries = 5;
struct Routes {
  Plan side[2];
  uint16_t stream[kEntries] = {surfaceVideo::kFirmwareStream, surfaceVideo::kStreams[0], surfaceVideo::kStreams[1], surfaceVideo::kStreams[2], surfaceVideo::kStreams[3]};
  unsigned group[kEntries] = {};
  unsigned contexts = 0, entries = 0;                       // how many of each are written
  static unsigned sideOf(unsigned entry) { return entry ? kBufferSide : kFirmwareSide; }
};

// Looks only. nullptr: two contexts and five entries are free and nobody's entry covers a stream of the unit's.
template <class O>
const char *plan(O &ops, Routes &r, unsigned physicalBits)
{
  const uint32_t scr0 = ops.rd(kSmmu + kScr0), id0 = ops.rd(kSmmu + kIdr0), id1 = ops.rd(kSmmu + kIdr1), id2 = ops.rd(kSmmu + kIdr2);
  const unsigned groups = id0 & 0xff, banks = id1 & 0xff, second = id1 >> 16 & 0xff, pages = 2u << (id1 >> 28 & 7), size = id2 >> 4 & 15;
  ops.hw.note("I/O memory unit: control %08x, ids %08x %08x %08x: %u entries, %u contexts (%u for the second stage only) after %u pages", scr0, id0, id1, id2, groups, banks,
              second, pages);
  if (scr0 == ~0u || id1 == ~0u || (scr0 & 1) || (scr0 >> 3 & 1) || !(id0 >> 27 & 1) || !(id0 >> 30 & 1) || !(id2 >> 12 & 1) || (id1 >> 31) || !groups || groups > 224 ||
      !banks || banks > 128 || uint64_t(pages + banks) * 4096 > kSmmuBytes || size > 5 || kPaBits[size] < physicalBits)
    return "the unit is not as expected";
  uint32_t named[4] = {};
  unsigned have = 0;
  for (unsigned n = 0; n < groups; ++n) {
    const uint32_t m = ops.rd(kSmmu + smrOffset(n)), a = ops.rd(kSmmu + s2crOffset(n));
    if (m == ~0u || a == ~0u) return "an entry cannot be read";
    if (!(m >> 31)) continue;
    for (const uint16_t s : r.stream)
      if (!((m ^ s) & ~(m >> 16) & 0x7fff)) return "somebody's entry covers a stream of the video unit's already";
    if (!(a >> 16 & 3)) named[(a & 127) >> 5] |= 1u << (a & 31);
  }
  for (unsigned n = groups; n-- > 0 && have < kEntries;)    // the highest free ones, as the audio driver takes them
    if (!(ops.rd(kSmmu + smrOffset(n)) >> 31)) r.group[have++] = n;
  if (have < kEntries) return "not enough free entries";
  unsigned found = 0;
  for (unsigned b = second; b < banks && found < 2; ++b) {
    if (named[b >> 5] >> (b & 31) & 1) continue;
    const uint32_t on = ops.rd(kSmmu + (pages + b) * 4096 + kSctlr);
    if (on == ~0u || (on & kSctlrM)) continue;
    r.side[found].bank = b;
    r.side[found].pages = pages;
    r.side[found++].pasize = size;
  }
  ops.hw.note("I/O memory unit: contexts named by entries %08x %08x %08x %08x; taken: %u for the firmware, %u for the buffers; entries %u %u %u %u %u", named[0], named[1],
              named[2], named[3], r.side[0].bank, r.side[1].bank, r.group[0], r.group[1], r.group[2], r.group[3], r.group[4]);
  return found == 2 ? nullptr : "not enough free contexts";
}

template <class O>
bool tlbSync(O &ops, uint32_t cb)
{
  ops.wr(kSmmu + cb + kTlbiAll, 0, "context: its translations thrown away");
  ops.wr(kSmmu + cb + kTlbSync, 0, "context: wait for that");
  return ops.poll(kSmmu + cb + kTlbStatus, 1, 0, kSyncPolls, 1);
}
template <class O>
const char *context(O &ops, Routes &r, unsigned which, uint64_t tables)
{
  const Plan &p = r.side[which];
  const uint32_t cb = p.cb();
  r.contexts = which + 1;
  const struct { uint32_t at, value, mask; const char *what; } words[] = {
      {cb + kSctlr, 0, kSctlrM, "context: off while it is written"},
      {0x1800 + 4 * p.bank, kCba2rVa64, 1, "context: long addresses"},
      {0x1000 + 4 * p.bank, kCbarStage1, 3u << 16, "context: one stage"},
      {cb + kTcr2, p.pasize | 7u << 15, 7, "context: the size of what it puts out"},
      {cb + kTcr, kTcrVideo, kTcrVideo, "context: the size of what it takes"},
      {cb + kTtbr0Lo, uint32_t(tables), ~0u, "context: its tables"},
      {cb + kTtbr0Hi, uint32_t(tables >> 32) | p.bank << 16, ~0u, "context: its tables, its number"},
      {cb + kTtbr1Lo, 0, ~0u, "context: no second tables"},
      {cb + kTtbr1Hi, p.bank << 16, ~0u, "context: no second tables"},
      {cb + kMair0, kMair0Video, ~0u, "context: kinds of memory"},
      {cb + kMair1, 0, ~0u, "context: kinds of memory"},
  };
  for (const auto &w : words) ops.wr(kSmmu + w.at, w.value, w.what);
  const uint32_t old = ops.rd(kSmmu + cb + kFsr);
  if (old & kFsrFaults) ops.wr(kSmmu + cb + kFsr, old & kFsrFaults, "context: an old fault cleared");
  if (!tlbSync(ops, cb)) return "a context does not finish";
  for (const auto &w : words) {
    const uint32_t now = ops.rd(kSmmu + w.at);
    if ((now ^ w.value) & w.mask) {
      ops.hw.note("I/O memory unit: %#x reads %08x, written %08x (%s)", w.at, now, w.value, w.what);
      return "a context does not read back";
    }
  }
  ops.wr(kSmmu + cb + kSctlr, kSctlrVideo, "context: on");
  return ops.rd(kSmmu + cb + kSctlr) & kSctlrM ? nullptr : "a context does not switch on";
}
template <class O>
const char *entry(O &ops, Routes &r, unsigned n)
{
  const uint32_t to = r.side[Routes::sideOf(n)].bank, match = 1u << 31 | r.stream[n];
  r.entries = n + 1;
  ops.wr(kSmmu + s2crOffset(r.group[n]), to, "entry: to the context");
  ops.wr(kSmmu + smrOffset(r.group[n]), match, "entry: this stream");
  return ops.rd(kSmmu + smrOffset(r.group[n])) == match && (ops.rd(kSmmu + s2crOffset(r.group[n])) & kS2crFields) == to ? nullptr : "an entry does not read back";
}
// Entries first, then the contexts. false: something did not go away, and the memory behind it has to stay.
template <class O>
bool down(O &ops, Routes &r)
{
  bool well = true;
  for (; r.entries; --r.entries) {
    const unsigned g = r.group[r.entries - 1];
    ops.wr(kSmmu + smrOffset(g), 0, "entry: gone");
    ops.wr(kSmmu + s2crOffset(g), 2u << 16, "entry: refuses, as an unused one");
    well = well && !(ops.rd(kSmmu + smrOffset(g)) >> 31);
  }
  for (; r.contexts; --r.contexts) {
    const uint32_t cb = r.side[r.contexts - 1].cb();
    ops.wr(kSmmu + cb + kSctlr, 0, "context: off");
    well = tlbSync(ops, cb) && !(ops.rd(kSmmu + cb + kSctlr) & kSctlrM) && well;
  }
  return well;
}

struct Fault { uint32_t fsr = 0, farLo = 0, farHi = 0, fsynr0 = 0, cbfrsynra = 0; };
template <class O>
Fault fault(const Plan &p, O &ops)
{
  Fault f;
  const uint32_t cb = p.cb();
  f.fsr = ops.rd(kSmmu + cb + kFsr);
  if (!(f.fsr & kFsrFaults)) return f;
  f.farLo = ops.rd(kSmmu + cb + kFarLo);
  f.farHi = ops.rd(kSmmu + cb + kFarHi);
  f.fsynr0 = ops.rd(kSmmu + cb + kFsynr0);
  f.cbfrsynra = ops.rd(kSmmu + 0x1400 + 4 * p.bank);
  return f;
}

}  // namespace vsmmu
}  // namespace sm8750video
