// SPDX-License-Identifier: MIT
// The Data channel of YogaUsbTransport.cpp (extracted by data-partition.py) under UniXNU RamBlock's own persistent store, on a disk
// image file. The mock disk has a volatile write cache: a power loss keeps an arbitrary part of what was not flushed.
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
#include <fcntl.h>
#include <unistd.h>
#include "DirectDisk.h"
#define YOGA_USB_READ_BYTES 65536u
// A read's data is in a place of its own (in) and may be 32 blocks long (most); what a write sends is in buffer, 16 blocks at most. A read
// scribbles over buffer, so that anything still looking there for what was read is found out.
struct SystemDisk { uint32_t sectors; uint8_t buffer[YOGA_USB_READ_BYTES]; uint8_t far[2 * YOGA_USB_READ_BYTES]; const uint8_t *in = far; uint32_t most = 32;
                    int read(uint32_t lba, uint32_t n); int write(uint32_t lba, uint32_t n); int sync(); void clear(); } disk;
bool surfaceInnerData(uint64_t *, uint64_t *) { return false; }           // a start from the USB disk
constexpr uint32_t kSectorsPerBlock = 8;
int file, fail; unsigned cleared;
std::map<uint64_t, std::vector<uint8_t>> cache;
bool storageReady = true;
uint64_t firstSector, endSector, logSector; uint32_t logBlocks;
const char *argument; bool off;
using IOLock = int; IOLock lockStorage, *ioLock = &lockStorage;
void IOLockLock(IOLock *l) { assert(!*l); *l = 1; }
void IOLockUnlock(IOLock *l) { assert(*l); *l = 0; }
bool held;
unsigned longReads;
bool claimNormalBus() { assert(!held); return held = true; }
void releaseBus() { assert(held); held = false; }
void *IOMallocZero(size_t n) { return calloc(1, n); }
void IOFree(void *p, size_t) { free(p); }
uint64_t xhci_now_us() { static uint64_t t; return ++t; }
bool PE_parse_boot_argn(const char *, void *v, unsigned) { if (off) *static_cast<unsigned *>(v) = 1; return off; }
bool PE_parse_boot_arg_str(const char *, char *v, unsigned n) { if (!argument) return false; snprintf(v, n, "%s", argument); return true; }
int SystemDisk::read(uint32_t lba, uint32_t n) {
    assert(held && n && n <= most * 8 && lba < sectors && n <= sectors - lba && !(lba % 8) && !(n % 8));
    if (fail > 0 && !--fail) return -1;
    for (uint32_t i = 0; i < n; i += 8) {
        auto it = cache.find(lba + i);
        if (it != cache.end()) memcpy(far + i * 512, it->second.data(), 4096);
        else assert(pread(file, far + i * 512, 4096, off_t(lba + i) * 512) == 4096);
    }
    memset(buffer, 0xa5, sizeof buffer);
    if (n > 128) ++longReads;
    return 0;
}
int SystemDisk::write(uint32_t lba, uint32_t n) {
    assert(held && n && n * 512 <= YOGA_USB_READ_BYTES && lba < sectors && n <= sectors - lba && !(lba % 8) && !(n % 8));
    if (fail > 0 && !--fail) return -1;
    for (uint32_t i = 0; i < n; i += 8) cache[lba + i] = {buffer + i * 512, buffer + i * 512 + 4096};
    return 0;
}
void toDisk(uint64_t lba, const std::vector<uint8_t> &d) { assert(pwrite(file, d.data(), 4096, off_t(lba) * 512) == 4096); }
int SystemDisk::sync() { assert(held); for (auto &c : cache) toDisk(c.first, c.second); cache.clear(); return 0; }
void SystemDisk::clear() { assert(held); ++cleared; }
void yogaDataPageWritten(uint64_t, const uint8_t *) {}                     // the crash report excerpt has no part here
void powerLoss() { for (auto &c : cache) if (rand() & 1) toDisk(c.first, c.second); cache.clear(); }
#include "data-channel.h"

struct Store {
    bool read(uint64_t b, uint32_t n, void *d) { return yogaUsbDataIO(false, b, static_cast<uint8_t *>(d), n); }
    bool write(uint64_t b, uint32_t n, const void *s) { return yogaUsbDataIO(true, b, static_cast<uint8_t *>(const_cast<void *>(s)), n); }
    bool sync() { return yogaUsbDataSync(); }
};
struct Buffer {
    uint8_t *data;
    uint64_t read(uint64_t at, void *p, uint64_t n) { memcpy(p, data + at, n); return n; }
    uint64_t copy(uint64_t at, const void *p, uint64_t n) { memcpy(data + at, p, n); return n; }
};
using Pages = std::map<uint64_t, std::vector<uint8_t>>;

int main(int argc, char **argv) {
    assert(argc == 8);
    file = open(argv[1], O_RDWR); assert(file >= 0);
    argument = argv[2];
    firstSector = strtoull(argv[3], nullptr, 0); endSector = strtoull(argv[4], nullptr, 0); logSector = strtoull(argv[5], nullptr, 0);
    logBlocks = 1027;
    disk.sectors = uint32_t(lseek(file, 0, SEEK_END) / 512);
    FILE *f = fopen(argv[6], "rb"); assert(f);
    std::vector<uint8_t> packed; int c; while ((c = fgetc(f)) != EOF) packed.push_back(uint8_t(c)); fclose(f);
    // The seed and its identity by the kernel's own code; the hash function is the test's (data-partition.py compares the digest).
    SeedDisk seed; uint64_t logical = 0, nonzero = 0;
    assert(ramPackedLayout(packed.data(), packed.size(), &logical) && seedCountNonzero(packed.data(), packed.size(), &nonzero));
    std::vector<uint64_t> index(nonzero); std::vector<uint8_t *> page(nonzero);
    seed.bytes = logical; seed.capacity = nonzero; seed.index = index.data(); seed.page = page.data();
    struct { uint8_t *allocate() { return static_cast<uint8_t *>(calloc(1, 4096)); } } ops;
    assert(seedImportSparse(seed, packed.data(), packed.size(), ops));
    FILE *hash = fopen("identity.bin", "wb");
    uint8_t digest[32];
    seedIdentity(seed, hash, [](FILE *) {}, [](FILE *h, const void *p, size_t n) { fwrite(p, 1, n, h); }, [](FILE *, uint8_t *) {}, digest);
    fclose(hash);
    for (unsigned i = 0; i < 32; ++i) { unsigned v; sscanf(argv[7] + 2 * i, "%2x", &v); digest[i] = uint8_t(v); }

    const uint64_t pages = logical / 4096;
    std::vector<uint8_t> bits(persist::bitmapBlocks(pages) * 4096), dirty(persist::bitmapBlocks(pages)), stage(32 * 4096), io(200 * 4096);
    const char *why = nullptr;
    // Refusals first: each leaves the window closed.
    dataSector = 0;
    assert(yogaUsbDataConfigured());
    const uint64_t at = dataSector, size = dataSectors;
    dataSectors = 8 * 1000;                assert(!yogaUsbDataOpen(persist::windowBlocks(pages), &why) && *why); dataSectors = size;
    dataSector = firstSector;              assert(!yogaUsbDataOpen(persist::windowBlocks(pages), &why) && *why);
    dataSector = logSector - 8;            assert(!yogaUsbDataOpen(persist::windowBlocks(pages), &why) && *why);
    dataSector = disk.sectors - 8;      assert(!yogaUsbDataOpen(persist::windowBlocks(pages), &why) && *why); dataSector = at;
    assert(!yogaUsbDataIO(false, 0, stage.data(), 1));

    srand(33);
    Pages promised, latest;                // content as of the last flush; content as last written
    for (unsigned boot = 0; boot < 12; ++boot) {
        dataWindow = 0; dataFresh = false;
        assert(yogaUsbDataOpen(persist::windowBlocks(pages), &why));
        assert(!yogaUsbDataOpen(persist::windowBlocks(pages), &why));
        persist::Overlay ov; Store store;
        const auto result = ov.open(store, pages, digest, false, bits.data(), yogaUsbDataFresh());
        assert(result == (boot ? persist::Open::Resumed : persist::Open::Fresh));
        std::fill(dirty.begin(), dirty.end(), 0); ov.dirty = dirty.data(); ov.dirtyBlocks = 0;
        bool storeError = false;
        auto check = [&](uint64_t i, const Pages &a, const Pages &b) {
            Buffer buf{io.data()};
            assert(directDiskIO(seed, ov, store, stage.data(), 32, false, i * 4096, 4096, buf, &storeError) == 4096 && !storeError);
            static const uint8_t zero[4096] = {};
            const uint8_t *base = seed.find(i) ? seed.find(i) : zero;
            auto x = a.find(i), y = b.find(i);
            return !memcmp(io.data(), x == a.end() ? base : x->second.data(), 4096) || !memcmp(io.data(), y == b.end() ? base : y->second.data(), 4096);
        };
        // After a power loss a page reads as flushed or as written since, never as anything else.
        for (auto &p : latest) assert(check(p.first, promised, latest));
        for (uint64_t k = 0; k < seed.count; k += 7) assert(check(seed.index[k], promised, latest));
        for (auto &p : latest) { check(p.first, latest, latest); p.second.assign(io.data(), io.data() + 4096); }
        promised = latest;
        for (unsigned op = 0; op < 150; ++op) {
            const uint64_t n = 1 + uint64_t(rand()) % 150, first = (op % 3 ? uint64_t(rand()) % 5000 : pages - 5000 + uint64_t(rand()) % 4800);
            for (uint64_t k = 0; k < n * 4096; ++k) io[k] = uint8_t(rand());
            if (op % 40 == 7) fail = 1 + rand() % 3;
            Buffer buf{io.data()};
            assert(directDiskIO(seed, ov, store, stage.data(), 32, true, first * 4096, n * 4096, buf, &storeError) == n * 4096 && !storeError);
            for (uint64_t k = 0; k < n; ++k) latest[first + k].assign(&io[k * 4096], &io[k * 4096] + 4096);
            if (op % 25 == 24 && op < 140) { assert(ov.flush(store)); promised = latest; }
        }
        for (unsigned k = 0; k < 40; ++k) { auto it = latest.begin(); std::advance(it, rand() % latest.size()); assert(check(it->first, latest, latest)); }
        if (boot == 11) assert(ov.flush(store)); else powerLoss();
    }
    assert(cleared && dataRetries == cleared && !dataErrors);
    for (uint8_t *p : page) free(p);
    // A read of the store may be longer than a write: 40 blocks are written in commands of 16 and come back in one of 32 and one of 8,
    // the same as 40 reads of one block give.
    {
        std::vector<uint8_t> a(40 * 4096), b(40 * 4096), c(40 * 4096);
        for (size_t k = 0; k < a.size(); ++k) a[k] = uint8_t(k * 131 + (k >> 12) * 7);
        const unsigned before = longReads;
        assert(yogaUsbDataIO(true, 64, a.data(), 40) && yogaUsbDataIO(false, 64, b.data(), 40) && longReads == before + 1);
        for (unsigned i = 0; i < 40; ++i) assert(yogaUsbDataIO(false, 64 + i, c.data() + i * 4096, 1));
        assert(a == b && a == c && longReads == before + 1);
    }
    printf("PASS: %llu pages kept over 11 power losses, %u refused commands repeated\n", (unsigned long long)latest.size(), cleared);
}
