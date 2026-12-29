// SPDX-License-Identifier: MIT
// SurfaceGpuGmu.h against a model of the GPU's power controller (its registers, its two message queues, the command database), of the I/O
// memory unit and of the command processor: every mode, what goes wrong in between, and what the controller is told about clocks.
// Arguments: mode, scenario, number of operating points. Run by tests/surface-gpu-gmu.sh. The microcode is made up here.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>
#include "SurfaceGpuGmu.h"

static std::map<uint32_t, uint32_t> cc, gpu, smmu, gcc, cx;
static std::vector<uint8_t> cmddb(0x20000);
static uint8_t misc[64 * 1024];
static bool released;
static unsigned initPolls, scenario, points;   // 0 ok, 1 perf table rejected, 2 oob never acked, 3 firmware error message,
                                       // 4 CP never reads the ring, 5 CP ignores CP_MEM_WRITE, 6 SECVID write aborts,
                                       // 7 clock protection refused
static uint8_t gpuTables[64 * 1024], gpuMem[256 * 1024];
static const uint64_t gpuTablesPa = 0x8c4000000ull, gpuMemPa = 0x8c5000000ull;
static std::vector<uint8_t> sqeFw, aqeFw;
struct Wr { uint32_t aperture, reg, value; };
static std::vector<Wr> trace;
static unsigned cpPackets, meInit, memWrites, cpErrors;

static uint8_t *phys(uint64_t pa) {
    if (pa >= gpuTablesPa && pa < gpuTablesPa + sizeof(gpuTables)) return gpuTables + (pa - gpuTablesPa);
    if (pa >= gpuMemPa && pa < gpuMemPa + sizeof(gpuMem)) return gpuMem + (pa - gpuMemPa);
    return nullptr;
}
// Stage-1 walk of SMMU context 0 as the hardware would do it: 4 KiB granule, 32-bit input, levels 1 to 3.
static uint8_t *translate(uint64_t va, bool write) {
    if (!(smmu[0x20000] & 1) || va >> 32) return nullptr;
    if (smmu[0x800] != 0x80000000u || smmu[0x804] != 0x80000001u || smmu[0xc00] != 0 || smmu[0xc04] != 0) return nullptr;
    uint64_t table = (uint64_t(smmu[0x20024] & 0xffff) << 32 | smmu[0x20020]) & ~0xfffull;
    for (int level = 1; level <= 3; ++level) {
        const unsigned shift = 12 + 9 * (3 - level);
        uint8_t *t = phys(table);
        if (!t) return nullptr;
        uint64_t desc; memcpy(&desc, t + 8 * ((va >> shift) & 511), 8);
        if ((desc & 3) != 3) return nullptr;
        table = desc & 0x0000fffffffff000ull;
        if (level == 3) {
            if (write && (desc & (1ull << 7))) return nullptr;   // AP[2]: read-only
            if (!(desc & (1ull << 10))) return nullptr;          // access flag
            uint8_t *p = phys(table);
            return p ? p + (va & 0xfff) : nullptr;
        }
    }
    return nullptr;
}
static unsigned oddParity(uint32_t v) { v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; v &= 0xf; return (~0x6996u >> v) & 1; }
static void cpService(uint32_t wptr) {
    using G = SurfaceGpuGmu;
    if (gpu[G::kCpSqeCntl] != 1 || scenario == 4) return;
    // The microcode must be what the files hold, seen through the GPU's own address space.
    uint8_t *sq = translate(gpu[G::kCpSqeInstrBase] | uint64_t(gpu[G::kCpSqeInstrBase + 1]) << 32, false);
    uint8_t *aq = translate(gpu[G::kCpAqeInstrBase0] | uint64_t(gpu[G::kCpAqeInstrBase0 + 1]) << 32, false);
    if (!sq || !aq || memcmp(sq, sqeFw.data() + 4, 4096) || memcmp(aq, aqeFw.data() + 4, 4096)) { ++cpErrors; return; }
    uint8_t *last = translate((gpu[G::kCpSqeInstrBase] + ((sqeFw.size() - 5) & ~3ull)), false);
    if (!last || memcmp(last, sqeFw.data() + 4 + ((sqeFw.size() - 5) & ~3ull), 4)) { ++cpErrors; return; }
    if (translate(gpu[G::kCpSqeInstrBase], true)) { ++cpErrors; return; }   // microcode must not be writable
    const uint64_t ringVa = gpu[G::kCpRbBase] | uint64_t(gpu[G::kCpRbBase + 1]) << 32;
    const uint32_t size = 1u << ((gpu[G::kCpRbCntl] & 0x3f) + 1);   // BUFSZ is log2 of the size in quad-words
    uint32_t rptr = gpu[G::kCpRbRptr];
    auto word = [&](uint32_t i) { uint32_t v = 0; uint8_t *p = translate(ringVa + 4ull * (i % size), false); if (!p) { ++cpErrors; return 0u; } memcpy(&v, p, 4); return v; };
    while (rptr != wptr && !cpErrors) {
        const uint32_t h = word(rptr), count = h & 0x7fff, op = (h >> 16) & 0x7f;
        if ((h >> 28) != 7 || ((h >> 15) & 1) != oddParity(count) || ((h >> 23) & 1) != oddParity(op)) { ++cpErrors; break; }
        std::vector<uint32_t> p;
        for (uint32_t i = 0; i < count; ++i) p.push_back(word(rptr + 1 + i));
        ++cpPackets;
        if (op == 0x17) { if (count != 1) ++cpErrors; }
        else if (op == 0x48) {
            if (count != 7 || p[0] != 0x14b || p[1] != 3 || p[2] != 0x20000000 || p[3] != 2 || p[6] != 0x80000000u ||
                !translate(p[4] | uint64_t(p[5]) << 32, true)) ++cpErrors; else ++meInit;
        } else if (op == 0x3d) {
            uint8_t *d = count == 3 ? translate(p[0] | uint64_t(p[1]) << 32, true) : nullptr;
            if (!d) ++cpErrors; else if (scenario != 5) { memcpy(d, &p[2], 4); ++memWrites; }
        } else ++cpErrors;
        rptr = (rptr + 1 + count) % size;
    }
    gpu[G::kCpRbRptr] = rptr;
    if (uint8_t *sh = translate(gpu[G::kCpRbRptrAddr] | uint64_t(gpu[G::kCpRbRptrAddr + 1]) << 32, true)) memcpy(sh, &rptr, 4);
}
static std::vector<std::vector<uint32_t>> received;

static void put32(size_t off, uint32_t v) { memcpy(&cmddb[off], &v, 4); }
struct Res { std::string name; uint32_t addr; std::vector<uint8_t> aux; };
static std::vector<uint8_t> levels(std::initializer_list<uint16_t> l) {
    std::vector<uint8_t> v; for (uint16_t x : l) { v.push_back(x & 0xff); v.push_back(x >> 8); } return v; }
static std::vector<uint8_t> bcm(uint32_t unit, uint16_t width, uint8_t vcd) {
    return {uint8_t(unit), uint8_t(unit >> 8), uint8_t(unit >> 16), uint8_t(unit >> 24), uint8_t(width), uint8_t(width >> 8), vcd, 0}; }
static void buildCmdDb(const std::vector<Res> &arc, const std::vector<Res> &bcms) {
    put32(4, 0x0c0330db);
    const uint32_t dataBase = 8 + 16 * 8 + 8;
    uint32_t hdr = 0, dat = 0x4000;
    unsigned slave = 0;
    for (auto *list : {&arc, &bcms}) {
        put32(8 + 16 * slave, (slave + 1) | (hdr << 16));
        put32(8 + 16 * slave + 4, dat | (uint32_t(list->size()) << 16));
        uint32_t off = 0;
        for (size_t i = 0; i < list->size(); ++i) {
            const Res &r = (*list)[i];
            const uint32_t ent = dataBase + hdr + 24 * uint32_t(i);
            memcpy(&cmddb[ent], r.name.c_str(), r.name.size());
            put32(ent + 16, r.addr);
            put32(ent + 20, uint32_t(r.aux.size()) | (off << 16));
            memcpy(&cmddb[dataBase + dat + off], r.aux.data(), r.aux.size());
            off += uint32_t((r.aux.size() + 3) & ~3u);
        }
        hdr += 24 * uint32_t(list->size());
        dat += 0x400;
        ++slave;
    }
}

static bool rscAsleep, wokenBeforeRelease;                         // the GMU's power controller after rest(), until it is woken; it was awake when the core was let go
// The GMU side of the two queues.
static void gmuService() {
    auto *t = reinterpret_cast<uint32_t *>(misc + 0x8000);
    uint32_t *q0h = t + 6, *q1h = t + 18;
    auto *q0 = reinterpret_cast<uint32_t *>(misc + 0x9000), *q1 = reinterpret_cast<uint32_t *>(misc + 0xa000);
    while (q0h[10] != q0h[11]) {
        const uint32_t hdr = q0[q0h[10]], words = (hdr >> 8) & 0xff;
        std::vector<uint32_t> msg;
        for (uint32_t i = 0; i < words; ++i) msg.push_back(q0[(q0h[10] + i) % 1024]);
        received.push_back(msg);
        q0h[10] = (q0h[10] + ((words + 3) & ~3u)) % 1024;
        uint32_t w = q1h[11];
        if (scenario == 3 && (hdr & 0xff) == 3) {
            q1[w] = (4u << 8) | 100u; q1[w + 1] = 0x77; q1[w + 2] = 0x11; q1[w + 3] = 0x22;
        } else {
            uint32_t err = (scenario == 1 && (hdr & 0xff) == 15) || (scenario == 7 && (hdr & 0xff) == 7) ? 5u : 0u;
            if ((hdr & 0xff) == 7 && words != 37) err = 3;
            if ((hdr & 0xff) == 30 && rscAsleep) err = 5;       // no vote through a power controller that sleeps (the machine, build 1621796)
            if ((hdr & 0xff) == 3 && words != 160) err = 3;
            q1[w] = (1u << 16) | (3u << 8) | (hdr & 0xff); q1[w + 1] = hdr; q1[w + 2] = err; q1[w + 3] = 0;
        }
        q1h[11] = (w + 4) % 1024;
        gpu[SurfaceGpuGmu::kG2hIrqInfo] |= 1;
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    assert(argc == 4);
    const unsigned asked = unsigned(atoi(argv[1])), mode = asked == 5 ? 4 : asked;       // 5: started, off for a sleep, and started again
    scenario = unsigned(atoi(argv[2]));
    points = unsigned(atoi(argv[3]));
    for (auto *v : {&sqeFw, &aqeFw}) for (unsigned i = 0; i < 20004; ++i) v->push_back(uint8_t(i * 37 + (i >> 8) + (v == &sqeFw)));
    std::vector<uint8_t> fw;
    auto word = [&](uint32_t v) { for (unsigned i = 0; i < 4; ++i) fw.push_back(uint8_t(v >> 8 * i)); };
    word(0); word(64); word(0); word(0); for (unsigned i = 0; i < 16; ++i) word(0x1000 + i);
    word(0x10007fe0); word(16); word(0); word(0); word(0x40010009); word(0); word(0); word(0);         // where the version word is read
    cc[0x9080] = 0xfa22f800; cc[0x90bc] = 0x08000000; cc[0x90d4] = 0x08002001; cc[0x90e4] = 0x08000001;
    cc[0x90e8] = 0x08000001; cc[0x93e8] = 0x08000001; cc[0x7000] = 0x00000000;
    gcc[0x10] = 0x08000001; cx[0x21c] = 3; cx[0x1000] = 7;
    smmu[0x0] = 0x00260406; smmu[0x20] = 0x7c017e19; smmu[0x24] = 0x40000019; smmu[0x28] = 0x5522;
    gpu[SurfaceGpuGmu::kPwrClkStatus] = 3;
    buildCmdDb({{"cx.lvl", 0x30000, levels({0, 16, 48, 52, 56, 64, 128, 192, 256, 384, 416})},
                {"mx.lvl", 0x30010, levels({0, 48, 64, 128, 256, 384, 416, 0})},
                {"gfx.lvl", 0x30080, levels({0, 16, 52, 56, 60, 64, 128, 144, 192, 224, 256, 320, 384, 416})},
                {"gmxc.lvl", 0x30090, levels({0, 56, 64, 128, 256, 384})},
                {"gbx.lvl", 0x300a0, levels({0, 60, 128, 256})}},
               {{"SH0", 0x50004, bcm(1000, 8, 3)}, {"MC0", 0x50000, bcm(76295, 4, 3)}, {"ACV", 0x5000c, bcm(1, 1, 3)},
                {"CN0", 0x50020, bcm(1, 1, 0)}});
    const auto initial_cc = cc;
    static uint8_t tables[128 * 1024], debug[32 * 1024];
    static uint8_t *icache = static_cast<uint8_t *>(aligned_alloc(4096, 0xffc000));
    SurfaceGmuArena a;
    a.cb1TablesVa = tables; a.cb1TablesPa = 0x8c1000000ull; a.cb1TablesBytes = sizeof(tables);
    a.miscVa = misc; a.miscPa = 0x8c2000000ull; a.debugVa = debug; a.debugPa = 0x8c3000000ull;
    a.icacheVa = icache; a.icacheBytes = 0xffc000;
    a.gpuTablesVa = gpuTables; a.gpuTablesPa = gpuTablesPa; a.gpuTablesBytes = sizeof(gpuTables);
    a.gpuMemVa = gpuMem; a.gpuMemPa = gpuMemPa; a.gpuMemBytes = sizeof(gpuMem);
    static const SurfaceGmuArena::Point table[4] = {{410000, 64, 6074219, 0}, {572000, 128, 12449219, 0xe02d5ffd}, {760000, 192, 12449219, 0xc0285ffd}, {915000, 256, 16500000, 0x882d5ffd}};
    if (points) { a.points = points; for (unsigned i = 0; i < points; ++i) a.point[i] = table[i]; }
    SurfaceGmuReport rep;
    std::vector<std::string> stages;
    const auto start = [&](unsigned how) {
    SurfaceGpuGmu::run(how, a, fw.data(), uint32_t(fw.size()), sqeFw.data(), uint32_t(sqeFw.size()), aqeFw.data(), uint32_t(aqeFw.size()),
        [](uint32_t off, uint32_t &v, uint64_t &) { v = cc.count(off) ? cc[off] : 0; return true; },
        [](uint32_t off, uint32_t v, uint64_t &) { if (off == 0x90bc) v &= ~1u; cc[off] = v & ~(1u << 31); return true; },
        [](uint32_t dw, uint32_t &v, uint64_t &) {
            if (dw == SurfaceGpuGmu::kFwInitResult && released) { v = ++initPolls > 7 ? 0x100 : 0; return true; }
            if (dw == SurfaceGpuGmu::kHfiStatus) { v = gpu[SurfaceGpuGmu::kHfiCtrlInit] ? 1 : 0; return true; }
            if (dw == SurfaceGpuGmu::kRscStatus0Drv0) { v = gpu[SurfaceGpuGmu::kRscControlReq] == 1 ? 1u << 16 : 0; return true; }
            if (dw == SurfaceGpuGmu::kGbifHaltAck) { v = gpu[SurfaceGpuGmu::kGbifHalt]; return true; }
            v = gpu.count(dw) ? gpu[dw] : 0; return true; },
        [](uint32_t dw, uint32_t v, uint64_t &) {
            if (dw < 0x1b400) trace.push_back({gpu[SurfaceGpuGmu::kApertureHost], dw, v});
            if (dw == SurfaceGpuGmu::kSecvidTrustCntl && scenario == 6) return false;
            if (dw == SurfaceGpuGmu::kCpRbWptr) { gpu[dw] = v; cpService(v); return true; }
            if (dw == SurfaceGpuGmu::kCm3SysReset) { released = v == 0; if (released) wokenBeforeRelease = !rscAsleep; }
            if (dw == SurfaceGpuGmu::kRscControlReq) {         // bit 0 asks it to sleep, bit 1 to wake; the acknowledgement follows the request
                assert(v <= 2);
                if (v == 1) rscAsleep = true;
                if (v == 2) { assert(!released); rscAsleep = false; }
                gpu[SurfaceGpuGmu::kRscControlAck] = v;
            }
            if (dw == SurfaceGpuGmu::kG2hIrqClr) { gpu[SurfaceGpuGmu::kG2hIrqInfo] &= ~v; return true; }
            if (dw == SurfaceGpuGmu::kH2gIrqSet) {
                if (v & 1) gmuService();
                if ((v >> 30) & 1) { if (scenario != 2) { gpu[SurfaceGpuGmu::kG2hIrqInfo] |= 1u << 31; gpu[SurfaceGpuGmu::kPwrClkStatus] = 0; gpu[SurfaceGpuGmu::kRbbmStatus] = 0x1234; } }
                if (v >> 31) gpu[SurfaceGpuGmu::kPwrClkStatus] = 3;
                return true; }
            gpu[dw] = v; return true; },
        [](uint32_t off, uint32_t &v, uint64_t &) { v = smmu.count(off) ? smmu[off] : 0; return true; },
        [](uint32_t off, uint32_t v, uint64_t &) { smmu[off] = v; return true; },
        [](uint32_t off, uint32_t &v, uint64_t &) { v = gcc[off]; return true; },
        [](uint32_t off, uint32_t v, uint64_t &) { gcc[off] = v; return true; },
        [](uint32_t off, uint32_t &v, uint64_t &) { v = cx.count(off) ? cx[off] : 0; return true; },
        [](uint32_t off, uint32_t &v, uint64_t &) { memcpy(&v, &cmddb[off], 4); return true; },
        [](uint32_t off) { return 0x900000000ull + off; },
        [](const void *, size_t) {}, [](unsigned) {},
        [&](const char *name) { stages.push_back(name); }, rep);
    };
    start(mode);
    if (asked == 5) {
        using G = SurfaceGpuGmu;
        // The driver's own entries of the I/O memory unit stay through a sleep; the core is found off, its controller stopped, its clocks on.
        smmu[0x800] = 0x80000000u; smmu[0x804] = 0x80000001u; smmu[0xc00] = smmu[0xc04] = 0; smmu[0x20000] = 0x1167;
        const auto clocks = cc; const auto kept = smmu;
        const size_t sent = received.size();
        const G::Rest r = G::rest(misc + 0x8000, [](uint32_t dw) { return dw == G::kRscStatus0Drv0 ? (gpu[G::kRscControlReq] == 1 ? 1u << 16 : 0u) : dw == G::kGbifHaltAck ? gpu[G::kGbifHalt] : gpu[dw]; },
            [](uint32_t dw, uint32_t v) { if (dw == G::kG2hIrqClr) gpu[G::kG2hIrqInfo] &= ~v; else if (dw == G::kH2gIrqSet) { if (v & 1) gmuService(); if (v >> 31) gpu[G::kPwrClkStatus] = 3; } else gpu[dw] = v; if (dw == G::kCm3SysReset) released = v == 0; if (dw == G::kRscControlReq && v == 1) rscAsleep = true; },
            [](const void *, size_t) {}, [](unsigned) {}, rep);
        assert(!r.slumber && r.quiet && r.slept && r.power == 3 && r.gbifAck[0] == 1 && r.gbifAck[1] == 2 && gpu[G::kCm3SysReset] == 1 && gpu[G::kGbifHalt] == 0 && gpu[G::kRscControlReq] == 0);
        assert(received.size() == sent + 1 && (received.back()[0] & 0xff) == 33 && cc == clocks && smmu == kept && rscAsleep);
        gpu.erase(G::kRscControlReq); gpu[G::kH2gIrqSet] = 0; received.clear(); initPolls = 0;
        // Something else in the unit: not started. Then as it should be.
        smmu[0x800 + 12] = 0x80000003u; start(5); assert(!strcmp(rep.phase, "smmu-guard")); smmu[0x800 + 12] = 0;
        start(5);
        assert(smmu[0x800] == 0x80000000u && smmu[0x804] == 0x80000001u && smmu[0x20000] == 0x1167);
        // The power controller was woken before the firmware started, with the request taken back, and the vote went through.
        assert(!rscAsleep && rep.rscWoken && rep.rscWakeAck == 2 && !rep.rscWakeBusy && gpu[G::kRscControlReq] == 0 && wokenBeforeRelease);
    }
    printf("mode=%u scenario=%u phase=%s step=%u faults=%u stages=%zu\n", mode, scenario, rep.phase, rep.lastStep, rep.faultCount, stages.size());
    if (mode >= 2) {
        printf("  cmddb magic=%x found=%x counts gfx=%u sec=%u mx=%u cx=%u gbx=%u\n", rep.cmdDbMagic, rep.cmdDbFound, rep.gfxCount, rep.secCount, rep.mxCount, rep.cxCount, rep.gbxCount);
        printf("  votes gx=%x/%x dep=%x/%x cx=%x/%x bw1=%x/%x/%x wait=%x\n", rep.gxVote[0], rep.gxVote[1], rep.depVote[0], rep.depVote[1], rep.cxVote[0], rep.cxVote[1], rep.bwVote[1][0], rep.bwVote[1][1], rep.bwVote[1][2], rep.ddrWait);
        printf("  hfi steps=%x err=%d rx_id=%u fw_err=%x | oob=%x gx=%u rbbm=%x | slumber=%d ok=%u rsc_slept=%u | msgs=%zu\n", rep.hfiStepMask, rep.hfiLastErr, rep.hfiRxId, rep.hfiErrCode, rep.oobG2h, rep.gxOn, rep.rbbmStatus, rep.slumberErr, rep.slumbered, rep.rscSlept, received.size());
        for (auto &m : received) { printf("   msg id=%u words=%zu:", m[0] & 0xff, m.size()); for (size_t i = 1; i < m.size() && i < 17; ++i) printf(" %x", m[i]); printf("\n"); }
    }
    if (mode == 4) {
        using G = SurfaceGpuGmu;
        if (scenario == 0) {
            // Held: nothing is taken down, GPU_SET stays requested.
            assert(!strcmp(rep.phase, "gx-held") && rep.gxOn && rep.faultCount == 0);
            assert(gpu[G::kCm3SysReset] == 0 && gpu[G::kPwrClkStatus] == 0 && (asked == 5 ? gpu[G::kRscControlReq] == 0 : !gpu.count(G::kRscControlReq)));   // a first start never touches the power controller's request
            assert(smmu[0x800 + 20] == 0x80000005u && smmu[0xc00 + 20] == 1 && (smmu[0x21000] & 1));
            assert(cc[0x7000] & 1);
            // The helpers the driver glue calls afterwards.
            std::vector<Wr> t2;
            uint32_t ap = 0;
            auto wr = [&](uint32_t dw, uint32_t v) { if (dw == G::kApertureHost) ap = v; t2.push_back({ap, dw, v}); gpu[dw] = v; };
            auto rdr = [&](uint32_t dw) { return dw == G::kRbbmCgcP2sStatus ? 1u : (0xab000000u | dw); };
            const uint32_t gp = G::hwInitRegs(wr, rdr);
            assert(gp == 0x15000000 && ap == 0);
            static uint32_t iv[G::kIfpcCount], pv[G::kPwrupCount], dv[3 * G::kDynMax];
            const unsigned n = G::readPwrupValues(wr, rdr, iv, pv, dv);
            printf("  n=%u ap=%x iv0=%x pvlast=%x\n", n, ap, iv[0], pv[G::kPwrupCount - 1]);
            assert(n == 62 && ap == 0 && iv[0] == (0xab000000u | kSurfaceGpuX2Ifpc[0]) && pv[G::kPwrupCount - 1] == (0xab000000u | kSurfaceGpuX2Pwrup[G::kPwrupCount - 1]));
            for (unsigned i = 0; i < n; ++i) assert(dv[3 * i] >= 1u << 12 && dv[3 * i] <= 7u << 12 && !(dv[3 * i] & 0xfff) && dv[3 * i + 2] == (0xab000000u | dv[3 * i + 1]));
            assert(dv[0] == 1u << 12 && dv[3 * 61] == 7u << 12);
            uint32_t p2s = 0;
            assert(G::enableHwcg(wr, rdr, [](unsigned) {}, p2s) && p2s == 1 && gpu[G::kRbbmClockCntlGlobal] == 0 && gpu[G::kAoCgcDelay] == 0x110111);
            // What the controller was told: a row for every point and for off, the bus rows beside them, the protection words, the first point.
            auto of = [&](uint32_t id) { std::vector<uint32_t> *m = nullptr; for (auto &x : received) if ((x[0] & 0xff) == id) { assert(!m); m = &x; } return m; };
            const unsigned n2 = points ? points : 1;
            const auto &perf = *of(15), &bus = *of(3), &first = *of(30);
            assert(perf.size() == 1 + 4 + 3 * (n2 + 1) + 6 && perf[3] == n2 + 1 && perf[4] == 3 && perf[7] == 0 && perf[6] == 0xffffffff);
            const unsigned rowOf[5] = {0, 1, 2, 2, 3}, rows = points ? rowOf[points] : 1;                  // 572 and 760 MHz share a bandwidth
            assert(bus.size() == 160 && bus[1] == rows + 1 && rep.bwLevels == rows && first[1] == 1 && first[2] == 1 && first[3] == 1);
            static const uint32_t gfxLevel[5] = {0, 64, 128, 192, 256};
            for (unsigned k = 1; k <= n2; ++k) {
                assert(perf[5 + 3 * k + 2] == (points ? table[k - 1].khz : 310000));
                if (points) assert(perf[5 + 3 * k] >> 16 == gfxLevel[k]);
                const unsigned row = points ? rowOf[k] : 1;
                assert(rep.bwIndex[k] == row && bus[32 + 8 * row] == rep.bwVote[row][0] && (bus[32 + 8 * row] >> 29 & 1) && (row == 1 || (bus[32 + 8 * row] & 0x3fff) >= (bus[24 + 8 * row] & 0x3fff)));
                assert(bus[34 + 8 * row] == ((points && k == 4) ? (rep.bwVote[1][2] | 4u) : rep.bwVote[1][2]));
            }
            if (points > 1) {
                const auto &on = *of(11), &acd = *of(7);
                assert(on.size() == 4 && on[1] == 12 && on[2] == 1 && on[3] == 0);
                assert(acd.size() == 37 && acd[1] == 1 && acd[2] == ((2u << points) - 4u) && acd[3] == 1 && acd[4] == points - 1);
                for (unsigned k = 2; k <= points; ++k) assert(acd[3 + k] == table[k - 1].acd);
                size_t iPerf = 0, iAcd = 0, iStart = 0;
                for (size_t i = 0; i < received.size(); ++i) { const uint32_t id = received[i][0] & 0xff; if (id == 3) iPerf = i; if (id == 7) iAcd = i; if (id == 14) iStart = i; }
                assert(iPerf < iAcd && iAcd < iStart);
                // Later changes of the clock use the same queues, past their end and round again.
                for (unsigned k = 0; k < 600; ++k) {
                    const uint32_t vote[3] = {1, 1 + k % points, rep.bwIndex[1 + k % points]};
                    const int32_t sent = G::hfiMessage(misc + 0x8000, 30, vote, 3, [](uint32_t dw) { return gpu[dw]; },
                        [](uint32_t dw, uint32_t v) { if (dw == G::kG2hIrqClr) gpu[G::kG2hIrqInfo] &= ~v; else if (dw == G::kH2gIrqSet) gmuService(); }, [](const void *, size_t) {}, [](unsigned) {}, rep);
                    assert(!sent && received.back().size() == 4 && received.back()[2] == vote[1] && received.back()[3] == vote[2]);
                }
            } else assert(!of(11) && !of(7));
            printf("  mode 4: held; hwInitRegs %zu writes, pwrup list %u/%u/%u, hwcg ok\n", t2.size(), G::kIfpcCount, G::kPwrupCount, n);
            return 0;
        }
        assert(strcmp(rep.phase, "gx-held") != 0);
    }
    assert(cc == initial_cc && gcc[0x10] == 0x08000001);
    assert(smmu[0x0] == 0x00260406 && smmu[0x800 + 20] == 0 && smmu[0xc00 + 20] == (2u << 16) && smmu[0x21000] == 0);
    assert(gpu[SurfaceGpuGmu::kCm3SysReset] == 1);
    if (mode >= 2) assert(gpu[SurfaceGpuGmu::kRscControlReq] == 0 && gpu[SurfaceGpuGmu::kPwrClkStatus] == 3);
    if (mode == 3) {
        using G = SurfaceGpuGmu;
        printf("  gpu phase=%s pt=%u smr=%x/%x s2cr0=%x sctlr=%x | init wptr=%u rptr=%u polls=%u ok=%u | secvid=%x gmem=%x | fence wptr=%u rptr=%u got=%x polls=%u shadow=%u ok=%u | gbif=%x/%x\n",
               rep.gpuPhase, rep.cb0TablesUsed, rep.smr0Rb, rep.smr1Rb, rep.s2cr0Rb, rep.cb0SctlrRb, rep.cpInitWptr, rep.cpInitRptr,
               rep.cpInitPolls, unsigned(rep.cpInitOk), rep.secvidRb, rep.gmemProtectRb, rep.fenceWptr, rep.fenceRptr, rep.fenceGot,
               rep.fencePolls, rep.shadowRptr, unsigned(rep.fenceOk), rep.gbifAck[0], rep.gbifAck[1]);
        printf("  cp model: packets=%u me_init=%u mem_writes=%u errors=%u trace=%zu\n", cpPackets, meInit, memWrites, cpErrors, trace.size());
        assert(!cpErrors);
        // Context 0 is either untouched (the GPU stage never started) or fully taken down again.
        if (!strcmp(rep.gpuPhase, "not-run")) { assert(!smmu.count(0x800) && !smmu.count(0x20000)); for (const Wr &w : trace) assert(w.reg != G::kCpSqeCntl && w.reg != G::kApertureHost && w.reg != G::kSecvidTrustCntl && w.reg != G::kGbifHalt); }
        else assert(smmu[0x800] == 0 && smmu[0x804] == 0 && smmu[0xc00] == (2u << 16) && smmu[0xc04] == (2u << 16) && smmu[0x20000] == 0);
        assert(gpu[G::kGbifHalt] == 0);
        // Order and aperture checks on the register trace.
        size_t iSqe = 0, iSecvid = 0, iWptr1 = 0, nProtect = 0, nGmemBr = 0, nProtPipeBr = 0, nProtPipeBv = 0, nNonctxt = 0;
        bool apertureLeftOpen = false;
        for (size_t i = 0; i < trace.size(); ++i) {
            const Wr &w = trace[i];
            if (w.reg == G::kCpSqeCntl && w.value == 1) iSqe = i;
            if (w.reg == G::kSecvidTrustCntl) iSecvid = i;
            if (w.reg == G::kCpRbWptr && !iWptr1) iWptr1 = i;
            if (w.reg >= G::kCpProtectGlobal && w.reg < G::kCpProtectGlobal + 64) { ++nProtect; assert(w.aperture == 0 && w.value == kSurfaceGpuX2Protect[w.reg - G::kCpProtectGlobal]); }
            if (w.reg == G::kRbGmemProtect) { assert(w.aperture == 1u << 12 && w.value == 0x15000000); ++nGmemBr; }
            if (w.reg == G::kCpProtectPipe + 15) { assert(w.value == kSurfaceGpuX2Protect[51]); (w.aperture == 1u << 12 ? nProtPipeBr : nProtPipeBv) += 1; }
            for (const auto &r : kSurfaceGpuX2Nonctxt)
                if (w.reg == r.reg && w.value == r.value && (r.pipes & (1u << (w.aperture >> 12)))) { ++nNonctxt; break; }
            // Registers that are not per pipe must be written with the aperture closed.
            if ((w.reg == G::kCpSqeInstrBase || w.reg == G::kCpRbBase || w.reg == G::kCpIntMaskGlobal || w.reg == G::kSecvidTrustCntl ||
                 w.reg == G::kCpRbWptr || w.reg == G::kCpSqeCntl) && w.aperture != 0) apertureLeftOpen = true;
        }
        printf("  trace: protect=%zu gmem_protect(BR)=%zu protect_pipe15 br/bv=%zu/%zu nonctxt_hits=%zu sqe@%zu wptr@%zu secvid@%zu\n",
               nProtect, nGmemBr, nProtPipeBr, nProtPipeBv, nNonctxt, iSqe, iWptr1, iSecvid);
        assert(!apertureLeftOpen);
        if (scenario == 0) {
            assert(nProtect == 52 && nGmemBr == 2 && nProtPipeBr == 1 && nProtPipeBv == 1);
            assert(iSqe && iSqe < iWptr1 && iWptr1 < iSecvid);
            assert(rep.fenceOk && meInit == 1 && memWrites == 1 && cpPackets == 4 && !strcmp(rep.gpuPhase, "cp-fence-ok"));
            size_t want = 0;
            for (const auto &r : kSurfaceGpuX2Nonctxt) want += __builtin_popcount(r.pipes & 0xf7u);
            assert(nNonctxt >= want);
        }
    }
    printf("  state restored\n");
    return 0;
}
