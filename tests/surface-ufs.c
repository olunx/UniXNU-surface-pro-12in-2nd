/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* cc -Ipackage/yoga-usb tests/surface-ufs.c package/yoga-usb/surface_ufs.c */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "surface_ufs.h"

#define BUS 0x8c0000000ull
static uint32_t regs[0x100 / 4], hang, ocs, sense, faultAt, count, doorbells, commands[256];
static uint8_t *memory;
#define DISK_FIRST 0x1000u                                  /* the model keeps what is written to these blocks */
#define DISK_BLOCKS 512u
static uint8_t disk[DISK_BLOCKS * 4096];
static uint32_t wrote_unit, flushes;
static uint32_t size = UFS_DATA_AT + 0x40000;
#define FAR_BUS 0x9d0010000ull                              /* memory of the caller's for reads, somewhere else */
#define FAR_BYTES 0x20000u
static uint8_t *farMemory;
static uint32_t arrivals, arrivedBytes;
static const uint8_t *arrivedAt;
static void arrived(void *x, const uint8_t *data, uint32_t n) { (void)x; ++arrivals; arrivedAt = data; arrivedBytes = n; }
static uint8_t *at(uint64_t bus, uint32_t n)
{
    if (bus >= FAR_BUS) { assert(bus + n <= FAR_BUS + FAR_BYTES); return farMemory + (bus - FAR_BUS); }
    assert(bus >= BUS && bus + n <= BUS + size);
    return memory + (bus - BUS);
}
static uint32_t le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void serve(void)
{
    uint8_t *d = at(regs[0x50 / 4] | (uint64_t)regs[0x54 / 4] << 32, 32);
    assert(regs[0x60 / 4] == 1 && le(d) >> 28 == 1 && d[8] == 0x0f && !(le(d) >> 23 & 1));       /* no inline encryption */
    const uint32_t direction = le(d) >> 25 & 3;
    uint8_t *c = at(le(d + 16) | (uint64_t)le(d + 20) << 32, 0x420), *r = c + 4 * (d[26] | d[27] << 8), *p = c + 4 * (d[30] | d[31] << 8);
    ++doorbells;
    if (hang) return;
    d[8] = (uint8_t)ocs;
    if (c[0] == 0) { r[0] = 0x20; regs[0x58 / 4] = 0; return; }
    assert(c[0] == 1);
    const uint8_t *cdb = c + 16;
    ++commands[cdb[0]];
    assert(strchr("\x03\x12\x25\x28\xa0\x2a\x35", cdb[0]) || !cdb[0]);
    const uint32_t want = (uint32_t)c[12] << 24 | c[13] << 16 | c[14] << 8 | c[15];
    r[0] = 0x21; r[2] = c[2];
    if (sense) { --sense; r[7] = 2; regs[0x58 / 4] = 0; return; }
    const uint32_t block = (uint32_t)cdb[2] << 24 | cdb[3] << 16 | cdb[4] << 8 | cdb[5], blocks = (uint32_t)(cdb[7] << 8 | cdb[8]);
    const int kept = block >= DISK_FIRST && block + blocks <= DISK_FIRST + DISK_BLOCKS;
    if (cdb[0] == 0x35) ++flushes;
    if (cdb[0] == 0x2a) {                                   /* a write: to the drive, of whole blocks, and to the first unit */
        assert(want && direction == 1 && c[1] == 0x20 && d[28] == 1 && le(p + 12) + 1 == want && want == 4096u * blocks && !cdb[1]);
        assert((le(p) | (uint64_t)le(p + 4) << 32) == BUS + UFS_DATA_AT);        /* what is written is the shared memory's, never the readers' */
        wrote_unit |= c[2];
        assert(kept);                                       /* the tests allow nothing else */
        memcpy(disk + (block - DISK_FIRST) * 4096, at(le(p) | (uint64_t)le(p + 4) << 32, want), want);
    } else if (want) {
        assert(direction == 2 && c[1] == 0x40 && d[28] == 1 && le(p + 12) + 1 == want);
        uint8_t *o = at(le(p) | (uint64_t)le(p + 4) << 32, want);
        if (cdb[0] == 0x25) { const uint8_t a[8] = {0, 0x1d, 0xff, 0xff, 0, 0, 0x10, 0}; memcpy(o, a, 8); }
        if (cdb[0] == 0x28) {
            assert(want == 4096u * blocks);
            if (kept) memcpy(o, disk + (block - DISK_FIRST) * 4096, want);
            else memset(o, cdb[5], want);
        }
    } else assert(!direction && !c[1]);
    regs[0x58 / 4] = 0;
}
static int rd(void *x, uint32_t o, uint32_t *v) { (void)x; if (faultAt && ++count == faultAt) return 1; *v = regs[o / 4]; return 0; }
static int wr(void *x, uint32_t o, uint32_t v)
{
    (void)x;
    if (faultAt && ++count == faultAt) return 1;
    assert(o == 0x50 || o == 0x54 || o == 0x58 || o == 0x60);       /* never the enable, link or interrupt registers */
    regs[o / 4] = v;
    if (o == 0x58) serve();
    return 0;
}
static void nap(void *x, uint32_t us) { (void)x; (void)us; }
static void publish(void *x) { (void)x; }
static struct ufs start(void)
{
    memset(regs, 0, sizeof regs);
    regs[0] = 1u << 24 | 31; regs[8 / 4] = 0x300; regs[0x30 / 4] = 0x10f; regs[0x34 / 4] = 1;
    hang = ocs = sense = faultAt = count = 0;
    return (struct ufs){.rd = rd, .wr = wr, .wait_us = nap, .publish = publish, .memory = memory, .address = BUS, .bytes = size};
}
int main(void)
{
    memory = aligned_alloc(4096, size);
    uint32_t blocks, bytes;
    struct ufs u = start();
    assert(!ufs_take(&u) && u.version == 0x300);
    sense = 1;
    assert(!ufs_capacity(&u, 0, &blocks, &bytes) && blocks == 0x1e0000 && bytes == 4096);
    assert(!ufs_read(&u, 0, 1, 1, bytes) && memory[UFS_DATA_AT] == 1 && !ufs_read(&u, 0, 7, 64, bytes) && memory[UFS_DATA_AT + 0x3ffff] == 7);
    assert(ufs_read(&u, 0, 7, 65, bytes) == UFS_NO_ROOM);
    const uint32_t before = doorbells;
    for (unsigned op = 0; op < 256; ++op) {                 /* of all commands there are, only these reach the drive */
        uint8_t command[16] = {(uint8_t)op};
        const int r = ufs_command(&u, 0, command, 10, 0);
        assert(r == (op == 0 || op == 3 || op == 0x12 || op == 0x25 || op == 0x28 || op == 0xa0 ? UFS_OK : UFS_FORBIDDEN));
    }
    assert(doorbells == before + 6 && !commands[0x2a] && !commands[0x42] && !commands[0x55] && !commands[4]);
    /* Writing. Shut at first: nothing reaches the drive, whatever is asked. */
    uint32_t sent = doorbells;
    memset(memory + UFS_DATA_AT, 0x5a, 0x40000);
    assert(ufs_write(&u, 0, DISK_FIRST, 1, 4096) == UFS_FORBIDDEN && ufs_flush(&u) == UFS_FORBIDDEN && doorbells == sent && u.refused == 2 && !u.written);
    /* A run of blocks is allowed: inside it writes go through and read back; its edges hold on both sides, across them, and for a count that
     * would wrap; other units (the firmware lives on them) are never written; a block size that is not the drive's is not sent. */
    ufs_allow(&u, DISK_FIRST + 8, DISK_FIRST + 200);
    assert(ufs_write(&u, 0, DISK_FIRST + 7, 1, 4096) == UFS_FORBIDDEN && ufs_write(&u, 0, DISK_FIRST + 7, 2, 4096) == UFS_FORBIDDEN);
    assert(ufs_write(&u, 0, DISK_FIRST + 200, 1, 4096) == UFS_FORBIDDEN && ufs_write(&u, 0, DISK_FIRST + 199, 2, 4096) == UFS_FORBIDDEN);
    assert(ufs_write(&u, 0, 0, 1, 4096) == UFS_FORBIDDEN && ufs_write(&u, 0, 1, 1, 4096) == UFS_FORBIDDEN && ufs_write(&u, 0, 0xffffffffu, 64, 4096) == UFS_FORBIDDEN);
    for (unsigned unit = 1; unit < 8; ++unit) assert(ufs_write(&u, (uint8_t)unit, DISK_FIRST + 8, 1, 4096) == UFS_FORBIDDEN);
    assert(ufs_write(&u, 0, DISK_FIRST + 8, 1, 512) == UFS_NO_ROOM && ufs_write(&u, 0, DISK_FIRST + 8, 0, 4096) == UFS_NO_ROOM);
    assert(doorbells == sent && !commands[0x2a] && !u.written);
    assert(!ufs_write(&u, 0, DISK_FIRST + 8, 64, 4096) && !ufs_write(&u, 0, DISK_FIRST + 199, 1, 4096) && doorbells == sent + 2 && commands[0x2a] == 2 && !wrote_unit);
    assert(ufs_write(&u, 0, DISK_FIRST + 100, 65, 4096) == UFS_NO_ROOM && commands[0x2a] == 2);                  /* more than the shared memory holds */
    memset(memory + UFS_DATA_AT, 0, 0x40000);
    assert(!ufs_read(&u, 0, DISK_FIRST + 8, 64, 4096) && memory[UFS_DATA_AT] == 0x5a && memory[UFS_DATA_AT + 0x3ffff] == 0x5a);
    assert(!ufs_read(&u, 0, DISK_FIRST + 7, 1, 4096) && memory[UFS_DATA_AT] == 0 && !ufs_read(&u, 0, DISK_FIRST + 199, 2, 4096) && memory[UFS_DATA_AT] == 0x5a &&
           memory[UFS_DATA_AT + 4096] == 0);
    assert(!ufs_flush(&u) && flushes == 1);
    for (unsigned op = 0; op < 256; ++op) {                 /* an allowed run opens nothing for a command of the caller's choosing */
        uint8_t command[16] = {(uint8_t)op, 0, 0, 0, 0x10, 0x08, 0, 0, 1};
        if (op != 0 && op != 3 && op != 0x12 && op != 0x25 && op != 0x28 && op != 0xa0) assert(ufs_command(&u, 0, command, 10, op == 0x2a ? 4096 : 0) == UFS_FORBIDDEN);
    }
    assert(commands[0x2a] == 2 && flushes == 1);
    (void)before;
    /* Reads into memory of the caller's (2026-12-31). Without such memory nothing is sent. */
    farMemory = aligned_alloc(4096, FAR_BYTES);
    sent = doorbells;
    assert(ufs_read_far(&u, 0, DISK_FIRST + 8, 1, 4096) == UFS_NO_ROOM && doorbells == sent && !arrivals);
    u.far = farMemory; u.far_address = FAR_BUS; u.far_bytes = FAR_BYTES;
    assert(ufs_read_far(&u, 0, DISK_FIRST + 8, 1, 4096) == UFS_NO_ROOM && doorbells == sent);        /* and not without someone to drop the cache lines */
    u.arrived = arrived;
    memset(farMemory, 0x33, FAR_BYTES);
    memset(memory + UFS_DATA_AT, 0x11, 0x40000);
    /* 128 KiB in one command: it is at the far memory, whole; the shared memory's data is as it was; the caller is told what to drop. */
    assert(!ufs_read_far(&u, 0, DISK_FIRST + 8, 32, 4096) && doorbells == sent + 1 && farMemory[0] == 0x5a && farMemory[FAR_BYTES - 1] == 0x5a);
    assert(arrivals == 1 && arrivedAt == farMemory && arrivedBytes == 32 * 4096 && u.far_reads == 1);
    for (uint32_t i = 0; i < 0x40000; i += 997) assert(memory[UFS_DATA_AT + i] == 0x11);
    assert(!ufs_read_far(&u, 0, DISK_FIRST + 7, 2, 4096) && farMemory[0] == 0 && farMemory[4096] == 0x5a && farMemory[8192] == 0x5a && arrivedBytes == 8192);
    /* More than the memory holds, no block at all, memory not on a page's edge: not sent. */
    sent = doorbells;
    assert(ufs_read_far(&u, 0, DISK_FIRST + 8, 33, 4096) == UFS_NO_ROOM && ufs_read_far(&u, 0, DISK_FIRST + 8, 0, 4096) == UFS_NO_ROOM && doorbells == sent);
    u.far_address = FAR_BUS + 512;
    assert(ufs_read_far(&u, 0, DISK_FIRST + 8, 1, 4096) == UFS_NO_ROOM && doorbells == sent);
    u.far_address = FAR_BUS;
    /* A read that does not go through: the caller still drops what may have come. */
    arrivals = 0; sense = 1;
    assert(ufs_read_far(&u, 0, DISK_FIRST + 8, 4, 4096) == UFS_CHECK && arrivals == 1 && u.far_reads == 2);
    /* The plain read and the write are where they were: the shared memory. */
    assert(!ufs_read(&u, 0, DISK_FIRST + 8, 1, 4096) && memory[UFS_DATA_AT] == 0x5a && arrivals == 1);
    memset(memory + UFS_DATA_AT, 0x77, 4096);
    assert(!ufs_write(&u, 0, DISK_FIRST + 150, 1, 4096) && !ufs_read_far(&u, 0, DISK_FIRST + 150, 1, 4096) && farMemory[0] == 0x77 && farMemory[4095] == 0x77);
    assert(commands[0x2a] == 3);
    ufs_allow(&u, 9, 9);                                    /* an empty run shuts it again; so does leaving, and taking the controller anew */
    assert(ufs_write(&u, 0, 9, 1, 4096) == UFS_FORBIDDEN);
    ufs_allow(&u, DISK_FIRST, DISK_FIRST + 8);
    ufs_leave(&u);
    assert(!regs[0x60 / 4] && ufs_read(&u, 0, 1, 1, 4096) == UFS_NOT_RUNNING && ufs_write(&u, 0, DISK_FIRST, 1, 4096) == UFS_FORBIDDEN);
    assert(ufs_read_far(&u, 0, 1, 1, 4096) == UFS_NOT_RUNNING);
    u = start(); regs[0x34 / 4] = 0; assert(ufs_take(&u) == UFS_NOT_RUNNING && !regs[0x50 / 4]);
    u = start(); regs[0] |= 3u << 29; assert(ufs_take(&u) == UFS_NOT_RUNNING);
    u = start(); regs[0x30 / 4] = 0; assert(ufs_take(&u) == UFS_NOT_RUNNING);
    u = start(); regs[0x58 / 4] = 4; assert(ufs_take(&u) == UFS_BUSY && !regs[0x50 / 4]);
    u = start(); hang = 1; assert(ufs_take(&u) == UFS_TIMEOUT);
    u = start(); ocs = 5; assert(ufs_take(&u) == UFS_FAILED && u.last_ocs == 5);
    u = start(); assert(!ufs_take(&u)); sense = 9; assert(ufs_capacity(&u, 0, &blocks, &bytes) == UFS_CHECK);
    for (unsigned n = 1; n < 12; ++n) { u = start(); faultAt = n; assert(ufs_take(&u) == UFS_FAULT || n > 11 || count < n); }
    u = start(); assert(!ufs_take(&u)); ufs_allow(&u, DISK_FIRST, DISK_FIRST + 8); assert(!ufs_take(&u) && ufs_write(&u, 0, DISK_FIRST, 1, 4096) == UFS_FORBIDDEN);
    u = start(); assert(!ufs_take(&u)); ufs_allow(&u, DISK_FIRST, DISK_FIRST + 8); hang = 1; assert(ufs_write(&u, 0, DISK_FIRST, 1, 4096) == UFS_TIMEOUT);
    u = start(); assert(!ufs_take(&u)); ufs_allow(&u, DISK_FIRST, DISK_FIRST + 8); sense = 1; assert(ufs_write(&u, 0, DISK_FIRST, 1, 4096) == UFS_CHECK);
    printf("PASS: internal storage read, also into memory of the caller's with its cache lines dropped after, every command of the caller's refused but the reading ones, writing shut until a run is allowed and held to it, controller off, busy, hanging and faulting\n");
    return 0;
}
