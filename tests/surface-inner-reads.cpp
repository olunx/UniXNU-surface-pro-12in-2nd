// SPDX-License-Identifier: BSD-2-Clause-Patent
// The internal disk's reads in memory the processor caches: YogaUsbTransport.cpp's innerReadsSet and innerReadsStart as they are (the
// shell script cuts them out), over surface_ufs.c as it is, against a drive and a memory that behave as the machine's do: what the drive
// brings goes into the memory itself, and the processor goes on seeing what its cache holds until the lines are dropped.
// Run by tests/surface-inner-reads.sh.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
extern "C" {
#include "surface_ufs.h"
}
#include "SurfaceReadProof.h"

// ---- the drive ---------------------------------------------------------------------------------------------------------------------------------
static const uint64_t kBus = 0x8c0000000ull, kFarBus = 0x9d0010000ull;
static const uint32_t kShared = UFS_DATA_AT + 0x40000, kFar = 131072, kBlocks = 4096;
static uint32_t regs[0x100 / 4], farCommands, nearCommands, longest, failFar, tornFar;
static uint8_t *shared, *farReal, *farSeen;                 // the reads' memory itself, and the processor's picture of it
static uint8_t content(uint32_t block, uint32_t at) { return static_cast<uint8_t>(block * 131u + at * 7u + (at >> 8)); }
static uint32_t le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }
static void serve()
{
    uint8_t *d = shared, *c = shared + (le(d + 16) - static_cast<uint32_t>(kBus)), *r = c + 4 * (d[26] | d[27] << 8), *p = c + 4 * (d[30] | d[31] << 8);
    d[8] = 0;
    if (c[0] == 0) { r[0] = 0x20; regs[0x58 / 4] = 0; return; }
    const uint8_t *cdb = c + 16;
    const uint32_t want = static_cast<uint32_t>(c[12]) << 24 | c[13] << 16 | c[14] << 8 | c[15];
    const uint32_t block = static_cast<uint32_t>(cdb[2]) << 24 | cdb[3] << 16 | cdb[4] << 8 | cdb[5];
    const uint64_t to = le(p) | static_cast<uint64_t>(le(p + 4)) << 32;
    r[0] = 0x21;
    assert(cdb[0] == 0x28 && want && !(want % 4096) && block + want / 4096 <= kBlocks);
    const bool far = to >= kFarBus;
    if (far) assert(to == kFarBus && want <= kFar); else assert(to == kBus + UFS_DATA_AT && want <= 0x40000);
    (far ? farCommands : nearCommands)++;
    if (want > longest) longest = want;
    if (far && failFar) { r[7] = 2; regs[0x58 / 4] = 0; return; }
    uint8_t *out = far ? farReal : shared + UFS_DATA_AT;
    for (uint32_t i = 0; i < want; ++i) out[i] = content(block + i / 4096, i % 4096);
    if (far && tornFar) out[want - 1] ^= 1;                 // a controller that does not bring the last byte right into such memory
    regs[0x58 / 4] = 0;
}
static int rd(void *, uint32_t o, uint32_t *v) { *v = regs[o / 4]; return 0; }
static int wr(void *, uint32_t o, uint32_t v) { regs[o / 4] = v; if (o == 0x58) serve(); return 0; }

// ---- what the cut-out code stands on --------------------------------------------------------------------------------------------------------
static unsigned dropped, askedLevel = 2;
static bool forgetful;                                      // a build that does not drop the lines
static void readLines(const uint8_t *data, uint32_t bytes, bool kept)
{
    assert(data >= farSeen && data + bytes <= farSeen + kFar);
    const uint32_t at = static_cast<uint32_t>(data - farSeen);
    if (kept) memcpy(farReal + at, farSeen + at, bytes);    // written to the memory, then out of the cache
    else if (!forgetful) { memcpy(farSeen + at, farReal + at, bytes); ++dropped; }
}
static unsigned surfaceSwitch(const char *name, unsigned otherwise) { return strcmp(name, "read") ? otherwise : askedLevel; }
static uint64_t xhci_now_us() { static uint64_t t; return t += 10; }
static void *IOMalloc(size_t n) { return malloc(n); }
static void IOFree(void *p, size_t) { free(p); }
typedef uint64_t IOByteCount;
typedef uint32_t IOOptionBits;
enum { kIODirectionInOut = 3, kIOMemoryPhysicallyContiguous = 0x10, kIOMemoryMapperNone = 0x800, kIOReturnSuccess = 0 };
static int kernel_task;
static bool noMemory;
struct IOBufferMemoryDescriptor {
    static IOBufferMemoryDescriptor *inTaskWithOptions(int, IOOptionBits, uint32_t bytes, uint32_t) { assert(bytes == kFar); static IOBufferMemoryDescriptor one; return noMemory ? nullptr : &one; }
    int prepare() { return kIOReturnSuccess; }
    uint64_t getPhysicalSegment(uint64_t, IOByteCount *run, IOOptionBits) { *run = kFar; return kFarBus; }
    void *getBytesNoCopy() { return farSeen; }
};
#define YOGA_USB_READ_BYTES 65536u
#define YOGA_USB_LONG_BYTES 131072u
static const uint32_t kSectorsPerBlock = 8;
static struct SystemDisk {
    ufs *inner;
    uint8_t *buffer;
    const uint8_t *in;
    uint32_t most;
    bool far;
    int read(uint32_t lba, uint32_t n) { return far ? ufs_read_far(inner, 0, lba / 8, static_cast<uint16_t>(n / 8), 4096) : ufs_read(inner, 0, lba / 8, static_cast<uint16_t>(n / 8), 4096); }
} disk;
static IOBufferMemoryDescriptor *readMemory;
static uint8_t *readAt;
static uint64_t readBus, readCopyOld, readCopyNew, firstSector = 64 * 8, endSector = 4000 * 8;
static unsigned readLevel;
#include "inner-reads.h"

// The system reading on, as YogaUsbTransport.cpp does after the start: whole commands of disk.most blocks, each compared with the drive.
static bool readsRight(uint32_t from, uint32_t blocks)
{
    for (uint32_t b = from; b < from + blocks; b += disk.most) {
        if (disk.read(b * 8, disk.most * 8)) return false;
        for (uint32_t i = 0; i < disk.most * 4096u; i += 61) if (disk.in[i] != content(b + i / 4096, i % 4096)) return false;
    }
    return true;
}
static ufs *start()
{
    static ufs u;
    memset(regs, 0, sizeof regs);
    regs[0] = 1u << 24 | 31; regs[8 / 4] = 0x300; regs[0x30 / 4] = 0x10f; regs[0x34 / 4] = 1;
    memset(&u, 0, sizeof u);
    u.rd = rd; u.wr = wr; u.wait_us = [](void *, uint32_t) {}; u.publish = [](void *) {};
    u.memory = shared; u.address = kBus; u.bytes = kShared;
    assert(!ufs_take(&u));
    disk = {&u, shared + UFS_DATA_AT, shared + UFS_DATA_AT, 16, false};
    readMemory = nullptr; readAt = nullptr; readLevel = 0;
    farCommands = nearCommands = longest = failFar = tornFar = dropped = 0;
    forgetful = noMemory = false;
    memset(farSeen, 0xee, kFar); memset(farReal, 0xdd, kFar);
    return &u;
}

int main()
{
    shared = static_cast<uint8_t *>(aligned_alloc(4096, kShared));
    farReal = static_cast<uint8_t *>(aligned_alloc(4096, kFar));
    farSeen = static_cast<uint8_t *>(aligned_alloc(4096, kFar));
    // As it should go: both ways alike at eight places, then 128 KiB a command into the cached memory, its lines dropped after each.
    ufs *u = start();
    innerReadsStart(u);
    assert(readLevel == 2 && disk.far && disk.in == farSeen && disk.most == 32 && u->far == farSeen && u->far_address == kFarBus && u->far_bytes == kFar);
    const uint32_t far = farCommands, near = nearCommands;
    assert(far == 8 && near == 16 && longest == 131072);
    assert(readsRight(100, 3200) && farCommands == far + 100 && nearCommands == near && dropped == farCommands);
    // surface-read=1: the cached memory, 64 KiB a command; 0: nothing changes and the drive is asked nothing.
    u = start(); askedLevel = 1; innerReadsStart(u);
    assert(readLevel == 1 && disk.far && disk.most == 16 && readsRight(100, 320) && longest == 65536);
    u = start(); askedLevel = 0; innerReadsStart(u);
    assert(readLevel == 0 && !disk.far && disk.in == shared + UFS_DATA_AT && !farCommands && !nearCommands && readsRight(100, 320) && !farCommands);
    askedLevel = 2;
    // A build that does not drop the cache lines would hand out what the cache held: the comparison sees it at the first place and the
    // old way stays.
    u = start(); forgetful = true; innerReadsStart(u);
    assert(readLevel == 0 && !disk.far && disk.most == 16 && disk.in == shared + UFS_DATA_AT && readsRight(100, 320));
    // A controller that brings one byte wrong into such memory: the same.
    u = start(); tornFar = 1; innerReadsStart(u);
    assert(readLevel == 0 && !disk.far && readsRight(100, 320));
    // The new command is refused by the drive: the old way stays, and the drive is asked the old way from then on.
    u = start(); failFar = 1; innerReadsStart(u);
    assert(readLevel == 0 && !disk.far && farCommands == 1 && readsRight(100, 320) && farCommands == 1);
    // No memory in one piece: as before.
    u = start(); noMemory = true; innerReadsStart(u);
    assert(readLevel == 0 && !disk.far && !u->far && !farCommands && readsRight(100, 320));
    puts("surface-inner-reads: 128 KiB a command into cached memory after eight places read both ways and alike; lines not dropped, a byte brought wrong, a refused command, no memory: the old way stays and reads right: PASS");
    return 0;
}
