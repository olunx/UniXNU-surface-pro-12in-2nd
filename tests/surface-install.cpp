// SPDX-License-Identifier: BSD-2-Clause-Patent
// g++ -std=c++17 -DSURFACE_INNER_WRITES=1 -Ipackage/yoga-usb -I<RamBlock checkout> tests/surface-install.cpp package/yoga-usb/SurfaceInner.cpp surface_inner.o surface_ufs.o
//
// The copy of a system in use onto the internal disk, whole: SurfaceDataSource.h over the framework's own Data store (RamBlock,
// PersistOverlay.h, in write-back mode as the kernel uses it), surface_inner.c, the gate, and surface_ufs.c on a simulated drive that knows
// which blocks were written. The store is written to, and flushed, before, between and after every read of the copy, and one page is
// written before the copy begins and gets its bit on the disk only during it. The copy is then opened by the same store code and
// must hold exactly what the source held at the instant it was held still: every page whose bit was on the disk then.
// With the gate shut (built without the define) every write is refused and the drive is not touched.
#include "PersistOverlay.h"
#include "SurfaceDataSource.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>

// --- the internal drive: enough of a host controller for surface_ufs.c -----------------------------------------------------------------
static constexpr uint32_t kDisk = 40000;
static std::vector<uint8_t> drive(size_t(kDisk) * 4096), before;
static uint32_t regs[64];
alignas(4096) static uint8_t memory[UFS_DATA_AT + 0x40000];
static uint32_t lowest = ~0u, highest, writes;
static uint32_t be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
static void command()
{
    uint8_t *c = memory + 0x1000, *answer = c + 0x200, *data = memory + UFS_DATA_AT;
    const uint8_t *cdb = c + 16;
    memory[8] = 0;                                          // the request went through
    answer[0] = c[0] ? 0x21 : 0x20;
    if (!c[0]) return;
    const uint32_t at = be32(cdb + 2), n = uint32_t(cdb[7]) << 8 | cdb[8];
    if (cdb[0] == 0x28) { assert(at + n <= kDisk); memcpy(data, &drive[size_t(at) * 4096], n * 4096); }
    else if (cdb[0] == 0x2a) { assert(at + n <= kDisk); memcpy(&drive[size_t(at) * 4096], data, n * 4096); ++writes; if (at < lowest) lowest = at; if (at + n > highest) highest = at + n; }
    else if (cdb[0] == 0x25) { const uint32_t last = kDisk - 1; for (int i = 0; i < 4; ++i) data[i] = uint8_t(last >> (24 - 8 * i)); data[4] = data[5] = data[7] = 0; data[6] = 0x10; }
    else assert(cdb[0] == 0x35);
}
static int rd(void *, uint32_t at, uint32_t *v) { *v = regs[at / 4]; return 0; }
static int wr(void *, uint32_t at, uint32_t v) { if (at == 0x58) command(); else regs[at / 4] = v; return 0; }
static ufs *start()
{
    static ufs u;
    u = {};
    regs[0] = 1u << 24; regs[0x30 / 4] = 0xf; regs[0x34 / 4] = 1;
    u.rd = rd; u.wr = wr; u.wait_us = [](void *, uint32_t) {}; u.publish = [](void *) {};
    u.memory = memory; u.address = 0x80000000; u.bytes = sizeof memory;
    uint32_t blocks = 0, size = 0;
    assert(!ufs_take(&u) && !ufs_capacity(&u, 0, &blocks, &size) && blocks == kDisk);
    return &u;
}
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static constexpr uint32_t kStoreAt = 5120, kStoreEnd = 38000, kLoaderAt = 38144, kLoaderEnd = 38655;
static void table()
{
    static const uint8_t types[3][16] = {{0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44, 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7},
        {0x1e, 0xa7, 0xb3, 0xc7, 0x7d, 0x1d, 0xe0, 0x4e, 0xb6, 0xdc, 0x84, 0xeb, 0xfc, 0x3e, 0x15, 0x63}, {0x42, 0x4a, 0x66, 0x2e, 0x93, 0xac, 0x0c, 0x49, 0xa5, 0xe1, 0x48, 0x9e, 0xd2, 0x2f, 0x39, 0x03}};
    const uint32_t first[3] = {256, kStoreAt, kLoaderAt}, last[3] = {kStoreAt - 1, kStoreEnd, kLoaderEnd};
    std::vector<uint8_t> e(16384), h(4096);
    for (int n = 0; n < 3; ++n) { memcpy(&e[size_t(n) * 128], types[n], 16); e[size_t(n) * 128 + 16] = uint8_t(n + 1); put64(&e[size_t(n) * 128 + 32], first[n]); put64(&e[size_t(n) * 128 + 40], last[n]); }
    for (int copy = 0; copy < 2; ++copy) {
        std::fill(h.begin(), h.end(), 0);
        memcpy(&h[0], "EFI PART", 8); put32(&h[8], 0x10000); put32(&h[12], 92);
        put64(&h[24], copy ? kDisk - 1 : 1); put64(&h[32], copy ? 1 : kDisk - 1); put64(&h[40], 6); put64(&h[48], kDisk - 6);
        put64(&h[72], copy ? kDisk - 5 : 2); put32(&h[80], 128); put32(&h[84], 128);
        put32(&h[88], inner_crc32(e.data(), 16384, 0)); put32(&h[16], inner_crc32(h.data(), 92, 0));
        memcpy(&drive[size_t(copy ? kDisk - 1 : 1) * 4096], h.data(), 4096);
        memcpy(&drive[size_t(copy ? kDisk - 5 : 2) * 4096], e.data(), 16384);
    }
}

// --- the USB disk: the Data store in use, with the transport's watch ----------------------------------------------------------------------
static constexpr uint64_t kPages = 9000, kWindow = 1 + 1 + kPages, kBase = 777;
static std::vector<uint8_t> source(size_t(kBase + kWindow) * 4096), instant;
static std::vector<uint8_t> watch;
static uint64_t touched;
static bool held, busy_;
static unsigned steps, most = 6000;
struct Ops {
    bool read(uint64_t b, uint32_t n, void *d) { memcpy(d, &source[size_t(kBase + b) * 4096], n * 4096ull); return true; }
    bool write(uint64_t b, uint32_t n, const void *s)
    {
        assert(!held && b + n <= kWindow);
        for (uint32_t i = 0; i < n; ++i) surfaceDataMark(b + i);
        memcpy(&source[size_t(kBase + b) * 4096], s, n * 4096ull);
        return true;
    }
    bool sync() { return true; }
} ops;
static persist::Overlay store;
static uint8_t bitmap[4096], dirty[8];
void surfaceDataMark(uint64_t b) { if (watch.empty() || watch[b]) return; watch[b] = 1; ++touched; }
uint64_t surfaceDataTouchedCount() { return touched; }
bool surfaceDataTake(uint64_t *block, uint32_t *count, uint32_t limit)
{
    for (uint64_t b = 0; b < kWindow; ++b) {
        if (!watch[b]) continue;
        *block = b;
        for (*count = 0; *count < limit && b < kWindow && watch[b]; ++b, ++*count) { watch[b] = 0; --touched; }
        return true;
    }
    return false;
}
static void use()                                           // what macOS does meanwhile: a few pages written, now and then a flush
{
    if (held || busy_ || steps >= most) return;
    busy_ = true;
    static uint32_t seed = 9;
    uint8_t page[2 * 4096];
    for (int n = 0; n < 2; ++n) {
        seed = seed * 1664525u + 1013904223u;
        memset(page, int(seed >> 24), sizeof page);
        assert(store.writeRun(ops, seed % (kPages - 2), 2, page));
    }
    if (++steps % 7 == 0) assert(store.flush(ops));
    busy_ = false;
}
bool surfaceCopyRead(uint64_t block, uint32_t count, uint8_t *out)
{
    use();
    assert(block + count <= kBase + kWindow);
    memcpy(out, &source[size_t(block) * 4096], count * 4096ull);
    use();
    return true;
}
bool surfaceCopyHold(bool on) { assert(held != on); held = on; if (on) instant.assign(source.begin() + long(kBase) * 4096, source.end()); return true; }

static int plain(void *c, uint64_t block, uint32_t count, uint8_t *out) { memset(out, int(block / 64) + *static_cast<int *>(c), count * 4096ull); return 0; }

int main()
{
    for (size_t n = 0; n < drive.size(); ++n) drive[n] = uint8_t(n * 2654435761u >> 11);
    table();
    before = drive;
    uint8_t seed[32] = {1, 2, 3};
    store.dirty = dirty;
    assert(store.open(ops, kPages, seed, false, bitmap, true) == persist::Open::Fresh);
    std::vector<uint8_t> page(4096, 0x42);
    for (uint64_t p = 0; p < 3000; p += 2) assert(store.writeRun(ops, p, 1, page.data()));
    assert(store.flush(ops));
    std::vector<uint8_t> early(4096, 0x99);
    assert(store.writeRun(ops, 8999, 1, early.data()));     // on the disk, its bit not yet, and nobody watches

    ufs *u = start();
    inner_io io = surface_inner_io(u);
    std::vector<uint8_t> scratch((2 * INNER_PIECE + 1) * 4096), bits(4096), head(4096);
    inner_place place = {};
    assert(inner_find(&io, kDisk, scratch.data(), &place) == INNER_OK && place.store_first == kStoreAt && place.loader_first == kLoaderAt);

    SurfaceDataSource data = {};
    memcpy(head.data(), &source[size_t(kBase) * 4096], 4096);
    assert(data.look(kBase, kWindow, head.data()) && data.maps == 1 && data.pages == kPages);
    assert(!data.look(kBase, kWindow - 1, head.data()) && data.look(kBase, kWindow, head.data()));
    int salt[2] = {10, 90};
    const uint64_t need[INNER_REGIONS] = {4000, 700, kWindow};
    uint64_t room[INNER_REGIONS];
    assert(inner_rooms(place.store_blocks, need, room, nullptr) == INNER_OK);

    // Not opened, or the gate shut: the first write is refused and the drive is as it was.
    watch.assign(kWindow, 0);
    assert(data.begin(bits.data()));
    const inner_source from[INNER_REGIONS] = {{&salt[0], 4000, plain, nullptr, nullptr, nullptr, nullptr}, {&salt[1], 700, plain, nullptr, nullptr, nullptr, nullptr}, data.source()};
    assert(inner_install(&io, &place, from, room, scratch.data(), nullptr, nullptr) == INNER_IO && u->refused == 1 && !writes && drive == before);
#if !SURFACE_INNER_WRITES
    assert(!surface_inner_gate(u, &place, nullptr, SURFACE_GATE_STORE) && !surface_inner_gate(u, &place, nullptr, SURFACE_GATE_LOADER) && !u->write_end);
    assert(inner_install(&io, &place, from, room, scratch.data(), nullptr, nullptr) == INNER_IO && !writes && !u->written && drive == before);
    puts("PASS: installer with the gate shut: every write refused before the drive");
#else
    assert(surface_inner_gate(u, &place, nullptr, SURFACE_GATE_STORE));
    assert(inner_install(&io, &place, from, room, scratch.data(), nullptr, nullptr) == INNER_OK && !held);
    assert(lowest == kStoreAt && highest <= kStoreEnd + 1);
    inner_store made = {};
    assert(inner_open(&io, &place, scratch.data(), &made) == INNER_OK);
    for (int n = 0; n < 3; ++n) assert(made.region[n].state == INNER_COMPLETE);

    // The copy through the store's own code, against the source at the instant it was held.
    const uint8_t *copy = &drive[size_t(kStoreAt + made.region[2].first) * 4096];
    struct Image { const uint8_t *at; bool read(uint64_t b, uint32_t n, void *d) { memcpy(d, at + b * 4096, n * 4096ull); return true; } bool write(uint64_t, uint32_t, const void *) { return false; } bool sync() { return true; } };
    Image a{copy}, b{instant.data()};
    static uint8_t mapA[4096], mapB[4096];
    persist::Overlay one, two;
    assert(one.open(a, kPages, seed, true, mapA) == persist::Open::Resumed && two.open(b, kPages, seed, true, mapB) == persist::Open::Resumed);
    assert(one.present == two.present && !memcmp(mapA, mapB, 4096) && one.has(8999) && one.present > 1500);
    for (uint64_t p = 0; p < kPages; ++p)
        if (one.has(p)) assert(!memcmp(copy + (2 + p) * 4096, instant.data() + (2 + p) * 4096, 4096));
    assert(copy[(2 + 8999) * 4096] == 0x99 && steps > 50);

    // The loader's volume through its own opening; the store is shut again then.
    std::vector<uint8_t> image(300 * 4096);
    plain(&salt[0], 0, 64, image.data());
    for (uint32_t at = 0; at < 300; ++at) memset(&image[at * 4096ull], int(at / 64) + salt[0], 4096);
    assert(surface_inner_gate(u, &place, nullptr, SURFACE_GATE_LOADER) && ufs_write(u, 0, kStoreAt, 1, 4096) == UFS_FORBIDDEN);
    lowest = ~0u; highest = 0;
    // pieces begin at block 1 there, so the source is asked block by block
    const inner_source volume = {&image, 300, [](void *c, uint64_t at, uint32_t n, uint8_t *out) { memcpy(out, &(*static_cast<std::vector<uint8_t> *>(c))[at * 4096], n * 4096ull); return 0; }, nullptr, nullptr, nullptr, nullptr};
    assert(inner_loader(&io, &place, &volume, inner_crc32(image.data(), uint32_t(image.size()), 0), scratch.data()) == INNER_OK && lowest == kLoaderAt && highest == kLoaderAt + 300);

    // A start from it opens the logs and the Data, never the system and never the store's first block.
    assert(surface_inner_gate(u, &place, &made, SURFACE_GATE_RUNNING));
    assert(u->write_first == kStoreAt + made.region[1].first && u->write_end == kStoreAt + made.region[2].first + made.region[2].blocks && u->write_end <= kStoreEnd + 1);
    assert(ufs_write(u, 0, kStoreAt, 1, 4096) == UFS_FORBIDDEN && ufs_write(u, 0, uint32_t(kStoreAt + made.region[1].first - 1), 1, 4096) == UFS_FORBIDDEN);
    inner_store odd = made; odd.store_blocks--; ufs_allow(u, 0, 0);
    assert(!surface_inner_gate(u, &place, &odd, SURFACE_GATE_RUNNING) && !u->write_end);

    // Windows' blocks, both tables, and what lies between the partitions.
    assert(!memcmp(drive.data(), before.data(), size_t(kStoreAt) * 4096) && !memcmp(&drive[size_t(kStoreEnd + 1) * 4096], &before[size_t(kStoreEnd + 1) * 4096], size_t(kLoaderAt - kStoreEnd - 1) * 4096) &&
           !memcmp(&drive[size_t(kLoaderAt + 300) * 4096], &before[size_t(kLoaderAt + 300) * 4096], size_t(kDisk - kLoaderAt - 300) * 4096));

    // A Data partition that is only marked new is copied as that.
    memcpy(head.data(), "SURFNEW1", 8);
    SurfaceDataSource fresh = {};
    assert(fresh.look(kBase, kWindow, head.data()) && fresh.begin(nullptr) && fresh.wanted == 1);
    uint64_t at = 0; uint32_t count = 0;
    assert(SurfaceDataSource::next(&fresh, &at, &count) && count == 1);
    at = 1; assert(!SurfaceDataSource::next(&fresh, &at, &count));
    uint8_t note[INNER_BLOCK]; uint32_t blocks = 0, crc = 0;
    memset(note, 0, sizeof note); assert(inner_image(note, &blocks, &crc) == INNER_NO_STORE);
    printf("PASS: installer: a Data store in use copied as it was at one instant (%u writes meanwhile), through the gate and the driver; nothing outside the two partitions changed; a start opens logs and Data only\n", steps * 2);
#endif
}
