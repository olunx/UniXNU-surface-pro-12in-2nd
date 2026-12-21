// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>
static int budget = 100, allocated;
static void *IOMallocZero(size_t n) {
    if (!budget) return nullptr;
    --budget; ++allocated;
    return calloc(1, n);
}
static void IOFree(void *p, size_t) { --allocated; free(p); }
#include "YogaDataOverlay.h"
#include "YogaTelemetry.h"
#include "YogaAdreno.h"
#include "YogaCxVote.h"
#include "YogaGpuBringup.h"
#include "YogaKeySession.h"
#include "YogaWatchdogStatus.h"
#include "YogaBurst.h"
struct Seed {
    uint64_t bytes = 64ULL << 30;
    uint8_t first[4096];
    const uint8_t *find(uint64_t i) { return i ? nullptr : first; }
};
struct Descriptor {
    uint8_t data[8192];
    uint64_t available = sizeof(data);
    uint64_t readBytes(uint64_t at, void *p, uint64_t n) {
        if (n > available - at) n = available - at;
        memcpy(p, data + at, n);
        return n;
    }
    uint64_t writeBytes(uint64_t at, const void *p, uint64_t n) {
        assert(at + n <= sizeof(data));
        memcpy(data + at, p, n);
        return n;
    }
};
#include "YogaReadCache.h"
// Deterministic test digest for fault injection only. Kernel uses libkern SHA256.
struct SHA256_CTX { uint32_t x; };
static void SHA256_Init(SHA256_CTX *c) { c->x = 1; }
static void SHA256_Update(SHA256_CTX *c, const void *p, size_t n) {
    for (size_t i = 0; i < n; ++i) c->x = 33 * c->x + static_cast<const uint8_t *>(p)[i];
}
static void SHA256_Final(uint8_t *p, SHA256_CTX *c) { memset(p, 0, 32); memcpy(p, c, 4); }
#include "YogaDataJournal.h"

// The crash-report capture hook of YogaDataOverlay.h; the kernel defines it in YogaUsbTransport.cpp.
void yogaDataPageWritten(uint64_t, const uint8_t *) {}
static uint8_t disk[32][4096];
static int fail = -1;
bool yogaJournalOpen(bool &enabled) { enabled = true; return true; }
bool yogaJournalIO(bool write, uint32_t block, uint8_t *p, uint32_t n) {
    assert(block && n && n <= 16 && block + n <= 32);
    if (write && int(block) == fail) return false;
    if (write) memcpy(disk[block], p, n * 4096);
    else memcpy(p, disk[block], n * 4096);
    return true;
}

static void journalTests() {
    Seed s = {};
    uint8_t id[32] = {};
    Descriptor b;
    YogaDataOverlay cow;
    bool oom = false;
    budget = 100;
    auto boot = [&](bool valid) {
        YogaDataJournal j;
        assert(j.open(s, cow, id) == valid);
        if (valid && j.cursor == 1) {
            memset(b.data, 7, sizeof(b.data));
            disk[3][0] = 42;
            assert(j.transfer(s, cow, id, &b, true, 3584, 1024, oom) == 1024);
            assert(!disk[3][0]);
            fail = 3;
            assert(!j.transfer(s, cow, id, &b, true, 8192, 8192, oom));
            assert(!j.transfer(s, cow, id, &b, false, 0, 512, oom));
        } else if (valid) {
            assert(j.cursor == 3);
            assert(j.transfer(s, cow, id, &b, false, 0, 8192, oom) == 8192);
            assert(!b.data[3583] && b.data[3584] == 7 && b.data[4607] == 7 && !b.data[4608]);
            static_assert(YogaDataJournal::end == 1048575, "4 GiB with trailing anchor");
            j.cursor = YogaDataJournal::end - 1;
            assert(!j.transfer(s, cow, id, &b, true, 0, 512, oom));
        }
        cow.clear(); j.clear();
        assert(!allocated);
    };
    boot(true); boot(true);
    id[1] = 1; boot(false);
    id[1] = 0; disk[2][0] ^= 1; boot(false);
}
static void gpuBringupTests() {
    auto allocAligned = [](size_t n) -> uint8_t * {
        void *p = nullptr;
        assert(posix_memalign(&p, 4096, n) == 0 && p);
        memset(p, 0, n);
        return static_cast<uint8_t *>(p);
    };
    YogaGpuDmaArena arena{};
    arena.cb1TablesBytes = 128u * 1024u;
    arena.cb1TablesVa = allocAligned(arena.cb1TablesBytes);
    arena.cb1TablesPa = 0x90000000ULL;
    arena.gmuMiscVa = allocAligned(64u * 1024u);
    arena.gmuMiscPa = 0x90100000ULL;
    arena.icacheBytes = YogaGpuBringup::kGmuIcacheSize;
    arena.icacheVa = allocAligned(arena.icacheBytes);
    arena.cb0TablesBytes = 64u * 1024u;
    arena.cb0TablesVa = allocAligned(arena.cb0TablesBytes);
    arena.cb0TablesPa = 0x90200000ULL;
    arena.sqeVa = allocAligned(128u * 1024u);
    arena.sqePa = 0x90300000ULL;
    arena.rb0Va = allocAligned(32u * 1024u);
    arena.rb0Pa = 0x90400000ULL;
    arena.memptrsVa = allocAligned(4u * 1024u);
    arena.memptrsPa = 0x90500000ULL;
    arena.trapVa = allocAligned(4u * 1024u);
    arena.trapPa = 0x90501000ULL;
    arena.rtVa = allocAligned(64u * 1024u);
    arena.rtPa = 0x90600000ULL;

    // Synthetic gen70500 GMU firmware (ITCM + DTCM + icache blocks) and SQE firmware.
    uint8_t gmuFw[96] = {};
    auto put32 = [](uint8_t *p, uint32_t v) {
        p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); p[2] = uint8_t(v >> 16); p[3] = uint8_t(v >> 24);
    };
    put32(gmuFw + 0, 0x00000000u); put32(gmuFw + 4, 8u);
    put32(gmuFw + 16, 0x11111111u); put32(gmuFw + 20, 0x22222222u);
    put32(gmuFw + 24, 0x10007fdcu); put32(gmuFw + 28, 4u);
    put32(gmuFw + 40, 0x07050001u);
    put32(gmuFw + 44, 0x00004000u); put32(gmuFw + 48, 8u);
    put32(gmuFw + 60, 0xaaaa5555u); put32(gmuFw + 64, 0x5555aaaau);
    uint8_t sqeFw[20] = {};
    put32(sqeFw + 0, 0x00000705u);
    put32(sqeFw + 4, 0x12345678u);

    // Synthetic AOP cmd-db with all 8 required entries (gfx/gmxc/mx/cx/SH0/MC0/ACV/CN0).
    uint8_t cmdDb[4096] = {};
    put32(cmdDb + 4, 0x0c0330dbu);
    put32(cmdDb + 8, 1u | (0u << 16));          // slv_id=1, hdr_off=0
    put32(cmdDb + 12, 256u | (8u << 16));       // dat_off=256, cnt=8
    const char *keys[8] = {"gfx.lvl", "gmxc.lvl", "mx.lvl", "cx.lvl", "SH0", "MC0", "ACV", "CN0"};
    const uint32_t addrs[8] = {0x30000, 0x30004, 0x30008, 0x3000c, 0x40000, 0x40004, 0x40008, 0x4000c};
    constexpr uint32_t dataBase = 144u;
    for (unsigned i = 0; i < 8u; ++i) {
        uint8_t *ent = cmdDb + dataBase + 24u * i;
        memcpy(ent, keys[i], strlen(keys[i]));
        put32(ent + 16, addrs[i]);
        const uint16_t auxOff = uint16_t(i * 16u);
        put32(ent + 20, 8u | (uint32_t(auxOff) << 16));
        uint8_t *aux = cmdDb + dataBase + 256u + auxOff;
        if (i < 4u) {
            aux[0] = 0; aux[1] = 0;
            aux[2] = 56; aux[3] = 0;
            aux[4] = 64; aux[5] = 0;
            aux[6] = 128; aux[7] = 0;
        } else {
            put32(aux, 1000u);
        }
    }

    for (unsigned mode = 0; mode < 7u; ++mode) {
        uint32_t ccClk[8] = {0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u,
                             0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u};
        uint32_t tcmRet = 0;
        uint32_t smmuScr0 = 0x002d0406u, smr5 = 0, s2cr5 = 0, smr0 = (mode == 1u ? 0x80000001u : 0u), s2cr0 = 0;
        uint32_t cb1Sctlr = 0, cb0Sctlr = 0;
        uint32_t cm3Reset = 1u, fwInit = 0u, hfiStatus = 0u, g2hInfo = 0u, gxPwr = 3u;
        uint32_t sqeCntl = 0u, rbWptr = 0u, rbRptr = 0u, itcm0 = 0u, dtcmVer = 0u;
        unsigned fenceStage = 0;

        auto readCc = [&](uint32_t off, uint32_t &out, uint64_t &esr) -> bool {
            esr = 0;
            for (unsigned i = 0; i < 8u; ++i)
                if (off == YogaGpuBringup::kClkOffsets[i]) { out = ccClk[i]; return true; }
            if (off == YogaGpuBringup::kCxMiscTcmRetOff) { out = tcmRet; return true; }
            out = 0u;
            return true;
        };
        auto writeCc = [&](uint32_t off, uint32_t v, uint64_t &esr) -> bool {
            esr = 0;
            for (unsigned i = 0; i < 8u; ++i) {
                if (off == YogaGpuBringup::kClkOffsets[i]) {
                    ccClk[i] = (v & 1u) ? (v & ~(1u << 31)) : ((v & ~1u) | (1u << 31));
                    return true;
                }
            }
            if (off == YogaGpuBringup::kCxMiscTcmRetOff) tcmRet = v;
            return true;
        };
        auto readSmmu = [&](uint32_t off, uint32_t &out, uint64_t &esr) -> bool {
            esr = 0;
            if (mode == 3u && off == 0x0800u) { out = ~0u; esr = 0x96000010ULL; return false; }
            if (off == 0x0000u) out = smmuScr0;
            else if (off == 0x0020u) out = 0x4c017e18u;
            else if (off == 0x0024u) out = 0x40000016u;
            else if (off == 0x0028u) out = 0x00005522u;
            else if (off == 0x0800u) out = smr0;
            else if (off == 0x0800u + 20u) out = smr5;
            else if (off == 0x0c00u) out = s2cr0;
            else if (off == 0x0c00u + 20u) out = s2cr5;
            else if (off == 0x20000u) out = cb0Sctlr;
            else if (off == 0x21000u) out = cb1Sctlr;
            else out = 0u;
            return true;
        };
        auto writeSmmu = [&](uint32_t off, uint32_t v, uint64_t &esr) -> bool {
            esr = 0;
            if (mode == 4u && off == 0x0800u + 20u) { esr = 0x96000050ULL; return false; }
            if (mode == 6u && off == 0x0800u) { esr = 0x96000010ULL; return false; }
            if (off == 0x0000u) smmuScr0 = v;
            else if (off == 0x0800u) smr0 = v;
            else if (off == 0x0800u + 20u) smr5 = v;
            else if (off == 0x0c00u) s2cr0 = v;
            else if (off == 0x0c00u + 20u) s2cr5 = v;
            else if (off == 0x20000u) cb0Sctlr = v;
            else if (off == 0x21000u) cb1Sctlr = v;
            return true;
        };
        auto readGpu = [&](uint32_t dw, uint32_t &out, uint64_t &esr) -> bool {
            esr = 0;
            if (dw == YogaGpuBringup::kGmuFwInitRes) out = fwInit;
            else if (dw == YogaGpuBringup::kGmuHfiStatus) out = hfiStatus;
            else if (dw == YogaGpuBringup::kGmuG2hIrqInfo) out = g2hInfo;
            else if (dw == YogaGpuBringup::kGmuSptpracPwr) out = gxPwr;
            else if (dw == YogaGpuBringup::kRbbmStatus) out = 0x80000000u;
            else if (dw == YogaGpuBringup::kCpRbRptr) out = rbRptr;
            else if (dw == YogaGpuBringup::kCpRbWptr) out = rbWptr;
            else if (dw == YogaGpuBringup::kGmuDtcmStart + 0xff8u) out = dtcmVer;
            else out = 0u;
            return true;
        };
        auto writeGpu = [&](uint32_t dw, uint32_t v, uint64_t &esr) -> bool {
            esr = 0;
            if (dw == YogaGpuBringup::kGmuItcmStart) itcm0 = v;
            else if (dw == YogaGpuBringup::kGmuDtcmStart + 0xff7u) dtcmVer = v;
            else if (dw == YogaGpuBringup::kGmuCm3SysReset) {
                cm3Reset = v;
                if (v == 0u && mode != 2u) fwInit = 0x100u;
            } else if (dw == YogaGpuBringup::kGmuHfiCtrlInit && v == 1u) {
                hfiStatus = 1u;
            } else if (dw == YogaGpuBringup::kGmuG2hIrqClr) {
                g2hInfo &= ~v;
            } else if (dw == YogaGpuBringup::kGmuH2gIntrSet) {
                if (v & 1u) {
                    // Simulate GMU draining cmdq0 and posting ACK on msgq1.
                    uint8_t *hfiVa = arena.gmuMiscVa + 0x8000u;
                    auto *q0r = reinterpret_cast<uint32_t *>(hfiVa + 24u + 40u);
                    auto *q0w = reinterpret_cast<uint32_t *>(hfiVa + 24u + 44u);
                    auto *q1w = reinterpret_cast<uint32_t *>(hfiVa + 24u + 48u + 44u);
                    auto *q0d = reinterpret_cast<uint32_t *>(hfiVa + 4096u);
                    auto *q1d = reinterpret_cast<uint32_t *>(hfiVa + 8192u);
                    const uint32_t hdr = q0d[*q0r];
                    *q0r = *q0w;
                    const uint32_t w = *q1w;
                    q1d[w] = (3u << 8) | 126u;
                    q1d[(w + 1u) % 1024u] = hdr;
                    q1d[(w + 2u) % 1024u] = 0u;
                    *q1w = (w + 4u) % 1024u;
                    g2hInfo |= 1u;
                }
                if (v & (1u << 30)) { gxPwr = 0u; g2hInfo |= (1u << 31); }
                if (v & (1u << 31)) { gxPwr = 3u; }
            } else if (dw == YogaGpuBringup::kCpSqeCntl) {
                sqeCntl = v;
            } else if (dw == YogaGpuBringup::kCpRbWptr) {
                rbWptr = v;
                rbRptr = v;
                if (sqeCntl == 1u) {
                    auto *mp = reinterpret_cast<uint32_t *>(arena.memptrsVa);
                    if (fenceStage == 0u) {
                        mp[4] = 0xdeadbeefu;
                        ++fenceStage;
                    } else {
                        mp[5] = 0x11223344u;
                        auto *px = reinterpret_cast<uint32_t *>(arena.rtVa);
                        px[0] = 0xff2288eeu;
                        px[31u * 64u + 31u] = 0xff2288eeu;
                    }
                }
            }
            return true;
        };
        auto readCmdDb = [&](uint32_t off, uint32_t &out, uint64_t &esr) -> bool {
            esr = 0;
            if (mode == 5u && off == 4u) { out = ~0u; esr = 0x96000010ULL; return false; }
            out = off + 4u <= sizeof(cmdDb) ? YogaGpuBringup::le32(cmdDb + off) : 0u;
            return true;
        };

        YogaGpuBringupReport rep{};
        YogaGpuBringup::run(
            arena, gmuFw, 68u, sqeFw, sizeof(sqeFw),
            readCc, writeCc, readGpu, writeGpu, readSmmu, writeSmmu, readCmdDb,
            [](uint32_t off) -> uint64_t { return 0xa0000000ULL + off; },
            [](const void *, size_t) {}, [](unsigned) {}, rep);

        for (unsigned i = 0; i < 8u; ++i) assert((ccClk[i] & 1u) == 0u);
        assert(smmuScr0 == 0x002d0406u);
        if (mode == 0u) {
            assert(!strcmp(rep.phase, "a2d-ok") && rep.faultCount == 0u);
            assert(rep.clkReadyMask == 0xffu && rep.itcmWords == 2u && rep.dtcmWords == 1u && rep.icacheBytesLoaded == 8u);
            assert(rep.gmuReady && rep.hfiReady && rep.gxOn && rep.sqeFenceOk && rep.a2dOk);
            assert(rep.hfiStepMask == 0x1fu && rep.cmdDbFoundMask == 0xffu);
            assert(rep.sqeFenceGot == 0xdeadbeefu && rep.a2dFenceGot == 0x11223344u && rep.a2dPx0 == 0xff2288eeu);
            assert(rep.smr5Rb == ((1u << 31) | 5u) && rep.smr0Rb == (1u << 31));
            assert(itcm0 == 0x11111111u && tcmRet == 1u && cm3Reset == 1u && sqeCntl == 0u);
            assert(cb1Sctlr == 0u && cb0Sctlr == 0u && smr5 == 0u && smr0 == 0u);
            assert(YogaGpuBringup::le32(arena.sqeVa) == 0x12345678u);
        } else if (mode == 1u) {
            assert(!strcmp(rep.phase, "smmu-guard") && rep.smmuValidSmr == 1u && !rep.gmuReady);
        } else if (mode == 2u) {
            assert(!strcmp(rep.phase, "gmu-fw-timeout") && !rep.gmuReady && cm3Reset == 1u && cb1Sctlr == 0u && smr5 == 0u);
        } else if (mode == 3u) {
            assert(!strcmp(rep.phase, "smmu-audit-fault") && rep.faultCount == 1u && rep.faults[0].region == 2u && rep.faults[0].off == 0x0800u && rep.cmdDbMagic == 0x0c0330dbu);
        } else if (mode == 4u) {
            assert(!strcmp(rep.phase, "smmu-cb1-fault") && rep.faultCount >= 1u && rep.faults[0].region == 2u && rep.faults[0].off == 0x0814u && rep.faults[0].isWrite == 1u && !rep.gmuReady && rep.cmdDbMagic == 0x0c0330dbu);
        } else if (mode == 5u) {
            assert(!strcmp(rep.phase, "cmddb-fault") && rep.faultCount >= 1u && rep.faults[0].region == 4u && rep.gmuReady && rep.hfiReady && !rep.gxOn && cm3Reset == 1u);
        } else {
            assert(!strcmp(rep.phase, "smmu-cb0-fault") && rep.faultCount >= 1u && rep.faults[0].region == 2u && rep.faults[0].off == 0x0800u && rep.gxOn && sqeCntl == 0u && cm3Reset == 1u);
        }
    }

    free(arena.cb1TablesVa); free(arena.gmuMiscVa); free(arena.icacheVa);
    free(arena.cb0TablesVa); free(arena.sqeVa); free(arena.rb0Va);
    free(arena.memptrsVa); free(arena.trapVa); free(arena.rtVa);
}

static void cacheTests() {
    static uint8_t cache[4096 * YogaReadCache::slots], dma[65536], out[65536];
    YogaReadCache c = {};
    c.data = cache;
    auto fetch = [](uint64_t at, unsigned n) {
        assert(n && n <= 16 && at + n <= 164);
        for (unsigned i = 0; i < n; ++i) memset(dma + 4096 * i, at + i, 4096);
        return at != 25;
    };
    for (unsigned i = 100; i < 164; ++i) {
        assert(c.read(i, 1, 164, out, dma, fetch) == 1 && out[4095] == i);
    }
    assert(c.commands == 5 && c.fetched == 64 && c.hits == 59);
    assert(!c.read(164, 1, 164, out, dma, fetch));
    assert(!c.read(25, 1, 164, out, dma, fetch));
    assert(!c.read(25, 1, 164, out, dma, fetch));
    assert(c.read(100, 1, 164, out, dma, fetch) == 1 && out[0] == 100);
    assert(c.read(98, 5, 164, out, dma, fetch) == 5);
    assert(c.fetched == 66 && c.hits == 63 && c.full == 3);
    for (unsigned i = 0; i < 5; ++i) assert(out[i * 4096] == i + 98);
    auto alias = [](uint64_t at, unsigned n) {
        assert(n == 1);
        memset(dma, at / YogaReadCache::sets, 4096);
        return true;
    };
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned i = 0; i < 4; ++i) {
            assert(c.read(400 + i * YogaReadCache::sets, 1, 5000, out, dma, alias) == 1);
            assert(out[4095] == i);
        }
    }
    assert(c.fetched == 70 && c.hits == 67);
    YogaDemand d;
    assert(!d.update(90, 4, 10, 570) && d.update(90, 4, 10, 570) == 1);
    assert(!d.update(98, 4, 0, -9999) && d.update(97, 4, 10, 810) == -1);
}
int main() {
    using K = YogaKeySession;
    K session{};
    assert(session.request(17,0,0,false,false,false) == K::NotReady);
    assert(session.request(0,0,0,false,false,true) == K::Invalid);
    assert(session.request(0,0,0,false,false,false) == K::Success);
    assert(session.request(14,0,1,false,true,false) == K::System);
    assert(session.request(7,1,1,false,true,false) == K::Invalid);
    assert(session.request(7,1,1,true,true,false) == K::LockState);
    assert(session.request(17,1,0,true,false,true) == K::DeviceState);
    assert(session.request(35,1,0,true,false,true) == K::DeviceState);
    assert(session.request(40,2,1,true,true,false) == K::Generation);
    assert(session.request(10,2,1,true,true,true) == K::Wrap);
    assert(session.request(11,2,0,true,false,true) == K::Unwrap);
    assert(session.request(23,1,0,true,false,true) == K::BagUuid);
    assert(session.request(160,0,0,false,false,false) == K::Success);
    assert(session.request(142,1,0,true,false,false) == K::Unsupported);
    assert(K::kDefaultLockState == 0);
    assert(!K::isPerUserHandle(0, 0) && !K::isPerUserHandle(1, 0) &&
           !K::isPerUserHandle(1, static_cast<uint64_t>(-3)) &&
           K::isPerUserHandle(1, static_cast<uint64_t>(-501)));
    uint8_t der[192] = {};
    const size_t derLen = K::encodeDeviceState(der, sizeof(der));
    assert(derLen > 20 && derLen < sizeof(der) && der[0] == 0x31);
    assert(K::encodeDeviceState(der, 8) == 0);
    const uint8_t id[] = "YOGA-TEST-UUID-0001";
    uint8_t devKey[32] = {}, uuid1[16] = {}, uuid2[16] = {};
    K::deriveDeviceKey(id, sizeof(id) - 1, devKey);
    K::bagUuid(devKey, uuid1);
    K::bagUuid(devKey, uuid2);
    assert(!memcmp(uuid1, uuid2, sizeof(uuid1)));
    const uint8_t secret[32] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,
                                17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32};
    uint8_t blob[K::kTagBytes + sizeof(secret)] = {}, plain[sizeof(secret)] = {};
    K::wrapKey(devKey, secret, sizeof(secret), blob);
    assert(memcmp(blob + K::kTagBytes, secret, sizeof(secret)) != 0);
    assert(K::unwrapKey(devKey, blob, sizeof(blob), plain) && !memcmp(plain, secret, sizeof(secret)));
    blob[0] ^= 1;
    assert(!K::unwrapKey(devKey, blob, sizeof(blob), plain));
    blob[0] ^= 1;
    blob[K::kTagBytes + 3] ^= 0x80;
    assert(!K::unwrapKey(devKey, blob, sizeof(blob), plain));
    assert(!K::unwrapKey(devKey, blob, K::kTagBytes, plain));
    using WD = YogaWatchdogStatus;
    assert(WD::allowType(0) && WD::allowType(1) && !WD::allowType(2) && !WD::allowType(~0u));
    for (unsigned i = 0; i < 256; ++i) {
        const auto q = WD::query(i, 0, 1, true, false, false, 0, false);
        assert(q == (i == 0 || i == 5 ? WD::Scalar : i == 9 ? WD::BadShape : WD::Unsupported));
    }
    assert(WD::query(9,0,0,false,false,false,2,true) == WD::Pair);
    assert(WD::query(9,0,0,false,false,false,1,true) == WD::BadShape);
    assert(WD::query(9,0,0,false,false,true,2,true) == WD::BadShape);
    assert(WD::query(0,0,1,false,false,false,0,false) == WD::BadShape);
    assert(WD::query(0,1,1,true,false,false,0,false) == WD::BadShape);
    YogaOpenPacer pacer{};
    for (unsigned i=0; i<8; ++i) assert(!pacer.burst(112, 900000));
    for (unsigned i=0; i<100; ++i) assert(pacer.burst(112, 999999));
    assert(!pacer.burst(113, 999999) && pacer.burst(112, 999999));
    assert(!pacer.burst(144, 999999) && !pacer.burst(112, 999999));
    for (unsigned i=0; i<8; ++i) pacer.burst(112, 999999);
    assert(!pacer.burst(112, 1000000));
    for (unsigned scenario=0; scenario<10; ++scenario) {
        using C = YogaCxVote;
        uint32_t vote = C::baseline;
        if (scenario == 1) vote &= ~1u;
        unsigned writes = 0, delay = 0, reads = 0, clockSamples = 0;
        C test{};
        const char *result = test.run([&]() { return vote; }, [&]() -> uint32_t {
            ++reads;
            if (scenario == 2 && reads == 2) return C::power;
            if (scenario == 3 && writes == 1) return ~0u;
            if (scenario == 4 && reads == 4) return C::physicalOff;
            if (scenario == 5 || writes != 1) return C::physicalOff;
            return C::power | C::physicalOff;
        }, [&](uint32_t v) {
            assert(((v ^ (vote & C::controlMask)) == 1u) && ++writes <= 2);
            if ((scenario == 6 && writes == 1) || (scenario == 7 && writes == 2)) return;
            vote = v;
            if (scenario == 8 && writes == 1) vote |= C::power;
            // Scenario 9 mirrors real #59 X1E hardware RO FSM status bits (0x08 / 0x68).
            if (scenario == 9 && writes == 1) vote |= 0x08000000u;
            if (scenario == 9 && writes == 2) vote |= 0x68000000u;
        }, [&](unsigned us) { delay += us; },
        [&](uint32_t &busClk, uint32_t &gmuClk) {
            ++clockSamples;
            busClk = 0x80000000u;
            gmuClk = 0x00000001u;
        });
        const char *expected[] = {"cx-confirmed","skip-state","skip-changing","bad-status",
                                  "unstable","timeout","vote-rejected","restore-mismatch",
                                  "cx-confirmed","cx-confirmed"};
        assert(!strcmp(result, expected[scenario]) && delay <= 2504);
        if (scenario == 0 || scenario == 8 || scenario == 9)
            assert(clockSamples == 1 && test.busClock == 0x80000000u && test.gmuClock == 1u);
        else if (scenario == 7) assert(clockSamples == 1);
        else assert(clockSamples == 0 && test.busClock == 0 && test.gmuClock == 0);
        if (scenario == 1 || scenario == 2) assert(!writes);
        else if (scenario != 7) assert((vote & C::controlMask) == C::baseline);
        if (scenario == 5) assert(test.polls == C::maxPoll);
    }
    // Stage-3 X1-85 GCC/GPUCC clock enable, SMMU GR0 read gating, and clean restore.
    for (unsigned s3case = 0; s3case < 2; ++s3case) {
        YogaGpuStage3 s3{};
        uint32_t ccAhb = 0x80000000u, ccSmmu = 0x80000000u;
        unsigned smmuReads = 0, smmuPolls = 0;
        s3.run(
            [](uint32_t off) -> uint32_t {
                if (off == 0x004) return 0x80000003u;
                if (off == 0x15c) return 0x80000000u;
                return 0x11000000u | off;
            },
            []() -> uint32_t { return 0x00018000u; },
            [&](uint32_t off) -> uint32_t {
                if (off == 0x911c) return ccAhb;
                if (off == 0x7000) {
                    if (s3case == 0 && (ccSmmu & 1u) && ++smmuPolls >= 2) ccSmmu &= ~(1u << 31);
                    return ccSmmu;
                }
                return 0x22000000u | off;
            },
            [&](uint32_t off, uint32_t val) {
                if (off == 0x911c) ccAhb = val;
                if (off == 0x7000) ccSmmu = val;
            },
            [&](uint32_t off) -> uint32_t {
                ++smmuReads;
                if (off == 0x000) return 0x00000400u;
                if (off == 0x020) return 0x00000004u; // 4 SMRs
                if (off == 0x024) return 0x00000008u; // 8 CBs
                if (off == 0x808) return 0x80000005u; // SMR 2 valid
                if (off == 0xc08) return 0x00010001u; // S2CR 2
                return 0;
            },
            [](unsigned) {});
        assert(s3.gccCfgAhb == 0x80000003u && s3.gccDdrssAxi == 0x80000000u && s3.gccPllVote == 0x00018000u);
        assert(s3.enabledAhb && s3.enabledSmmuClk);
        assert((ccAhb & 1u) == 0 && (ccSmmu & 1u) == 0);
        if (s3case == 0) {
            assert(s3.clocksReady && s3.smmuRead && smmuReads > 0);
            assert(s3.smrValidCount == 1 && s3.smrFirstIdx == 2 && s3.smrFirstVal == 0x80000005u && s3.s2crFirstVal == 0x00010001u);
        } else {
            assert(!s3.clocksReady && !s3.smmuRead && smmuReads == 0);
        }
    }
    YogaAdreno::State state{};
    constexpr uint32_t on = 1u << 31;
    uint32_t regs[] = {0x22f801, 0, 1, 1, on, 0, 0, 0, 1, 0x20c, 3, 3};
    const uint32_t addresses[] = {0x03d99108,0x03d9953c,0x03d9911c,0x03d9913c,
        0x03d9953c,0x03d7e340,0x03d8ec4c,0x03d00840,0x03d02020,0x03d02008,0x03d02018,0x03d0201c};
    unsigned index = 0;
    auto gpuSample = [&]() {
        index = 0;
        return state.sample([&](uint32_t a, uint32_t &v){
            assert(index < 12 && a == addresses[index]); v=regs[index++]; return true;
        });
    };
    assert(!strcmp(gpuSample(), "cx-off") && index==2);
    regs[1]=~0u;
    assert(!strcmp(gpuSample(), "cx-unavailable") && index==2);
    regs[1]=on;
    assert(!strcmp(gpuSample(), "cx-external") && index==2);
    regs[0]=on; regs[2]=on;
    assert(!strcmp(gpuSample(), "clocks-halted") && index==4);
    regs[2]=1; regs[3]=0;
    assert(!strcmp(gpuSample(), "clocks-unvoted") && index==4);
    regs[3]=1; regs[4]=0;
    assert(!strcmp(gpuSample(), "cx-changing") && index==5);
    regs[4]=on; regs[5]=2;
    assert(!strcmp(gpuSample(), "gx-clock-off") && index==6);
    regs[5]=0; regs[6]=1;
    assert(!strcmp(gpuSample(), "ahb-fenced") && index==7);
    regs[6]=0;
    assert(!strcmp(gpuSample(), "ring-idle-unowned") && state.words==8192);
    regs[11]=8192;
    assert(!strcmp(gpuSample(), "bad-pointer"));
    YogaAdreno::Fence f{};
    assert(f.encode(0x400000, 7, 8188, 8192) && f.packet[0]==0x703d8003);
    assert(!f.complete(6,0) && !f.complete(7,8191) && f.complete(7,0));
    assert(!f.encode(1,1,0,8192) && !f.complete(7,0));
    assert(!f.encode(4096,1,8190,8192));
    uint8_t companion[] = {6, 0x30, 15, 0, 0, 0};
    assert(yogaBulkBurst(companion, 6, 4, 1024) == 15);
    assert(!yogaBulkBurst(companion, 5, 4, 1024));
    assert(!yogaBulkBurst(companion, 6, 3, 512));
    companion[2] = 16;
    assert(!yogaBulkBurst(companion, 6, 4, 1024));
    uint32_t addr = 0;
    assert(YogaAdreno::registerAddress(0x03d6a000, 0x34ffc, addr) && addr == 0x03d9effc);
    assert(!YogaAdreno::registerAddress(0x03d6a000, 0x35000, addr));
    assert(!YogaAdreno::registerAddress(0x03d00000, 1, addr));
    assert(!YogaAdreno::registerAddress(0, 0, addr));
    assert(!strcmp(YogaAdreno::probe([](const char *, uint32_t &) { return false; }), "chip-id"));
    cacheTests(); journalTests(); gpuBringupTests();
    puts("Journal recovery, cache, GPU bringup and governor PASS");
    Seed seed;
    memset(seed.first, 42, 4096);
    Descriptor b;
    YogaDataOverlay d;
    bool oom = false;
    auto io = [&](bool w, uint64_t pos, uint64_t n) {
        return d.transfer(seed, &b, w, pos, n, oom);
    };
    assert(io(false, 0, 8192) == 8192 && b.data[0] == 42 && !b.data[4096] && !allocated);
    memset(b.data, 8, 1024);
    assert(io(true, 3584, 1024) == 1024 && !oom);
    assert(io(false, 0, 8192) == 8192 && seed.first[3584] == 42);
    assert(b.data[3583] == 42 && b.data[3584] == 8 && b.data[4607] == 8 && !b.data[4608]);
    b.available = 17;
    assert(io(true, seed.bytes - 512, 512) == 17);
    assert(io(false, seed.bytes - 512, 512) == 512 && b.data[16] == 42 && !b.data[17]);
    assert(!io(true, seed.bytes - 1, 2) && !io(false, UINT64_MAX, 1));
    budget = 0;
    assert(!io(true, 12288, 512) && oom);
    d.clear();
    assert(!allocated && !d.resident);
    int dc;
    assert(!yogaTemperature(123, dc) && yogaTemperature(0x200000 | 605, dc) && dc == 605);
    assert(yogaTemperature(0x200fff, dc) && dc == -1 && !yogaTemperature(0x2007ff, dc));
    YogaCoreSample sample;
    sample.update(1, 100, 200);
    sample.update(100001, 270000100, 1920200);
    assert(sample.recent(100002) == 2700 && !sample.recent(2300000));
    sample.update(200001, 270000100, 1920200);
    assert(!sample.recent(200002));
    assert(sample.takeHighLoad() == (1ULL << 32) + 2700);
    assert(!sample.takeHighLoad());
    sample.update(300001, 405000100, 2880200);
    assert(sample.recent(300002) == 2700 && !sample.takeHighLoad());
    puts("Data COW and telemetry PASS");
}
