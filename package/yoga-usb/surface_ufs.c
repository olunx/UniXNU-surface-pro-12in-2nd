/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "surface_ufs.h"

enum { CAP = 0x00, VER = 0x08, HCS = 0x30, HCE = 0x34, BASE = 0x50, BASE_HIGH = 0x54, DOORBELL = 0x58, RUN = 0x60 };
#define COMMAND_AT 0x1000u                                  /* request at +0, answer at +0x200, the data's address at +0x400 */

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int until(struct ufs *u, uint32_t at, uint32_t mask, uint32_t want, uint32_t us)
{
    for (uint32_t t = 0;; t += 20) {
        uint32_t v;
        if (u->rd(u->ctx, at, &v)) return UFS_FAULT;
        if ((v & mask) == want) return UFS_OK;
        if (t >= us) return UFS_TIMEOUT;
        u->wait_us(u->ctx, 20);
    }
}

/* One request in slot 0. direction 0 none, 2 from the drive, 1 to the drive (send() alone decides that, for ufs_write). data: where the
 * drive's bytes go or come from, as the controller addresses it. */
static int exchange(struct ufs *u, uint32_t direction, uint32_t bytes, uint32_t us, uint64_t data)
{
    uint8_t *d = u->memory, *c = u->memory + COMMAND_AT;
    const uint64_t command = u->address + COMMAND_AT;
    for (unsigned i = 0; i < 32; ++i) d[i] = 0;
    for (unsigned i = 0x200; i < 0x410; ++i) c[i] = 0;
    put32(d, 1u << 28 | direction << 25);
    d[8] = 0x0f;
    put32(d + 16, (uint32_t)command);
    put32(d + 20, (uint32_t)(command >> 32));
    put16(d + 24, 0x200 / 4);                               /* longest answer and where, in words */
    put16(d + 26, 0x200 / 4);
    put16(d + 28, bytes ? 1 : 0);
    put16(d + 30, 0x400 / 4);
    if (bytes) {
        put32(c + 0x400, (uint32_t)data);
        put32(c + 0x404, (uint32_t)(data >> 32));
        put32(c + 0x40c, bytes - 1);
    }
    u->publish(u->ctx);
    int r = until(u, DOORBELL, 1, 0, 0);
    if (r) return r == UFS_TIMEOUT ? UFS_BUSY : r;
    if (u->wr(u->ctx, DOORBELL, 1)) return UFS_FAULT;
    r = until(u, DOORBELL, 1, 0, us);
    if (r) return r;
    u->publish(u->ctx);
    u->last_ocs = d[8] & 0xfu;
    u->last_response = (uint32_t)c[0x200] << 24 | (uint32_t)c[0x206] << 16 | (uint32_t)c[0x207] << 8 | (c[0x202] & 0xffu);
    return u->last_ocs ? UFS_FAILED : UFS_OK;
}

int ufs_take(struct ufs *u)
{
    uint32_t enabled, busy;
    u->taken = 0;
    u->write_first = u->write_end = 0;                      /* shut until ufs_allow */
    if (u->bytes < UFS_DATA_AT + 4096 || u->address & 4095) return UFS_NO_ROOM;
    if (u->rd(u->ctx, CAP, &u->capabilities) || u->rd(u->ctx, VER, &u->version) || u->rd(u->ctx, HCS, &u->status) || u->rd(u->ctx, HCE, &enabled) ||
        u->rd(u->ctx, DOORBELL, &busy)) return UFS_FAULT;
    /* Enabled, a drive on the link, the list ready; 64-bit addresses; the plain doorbell there (bits 30 and 29 together say it is gone). */
    if (!(enabled & 1u) || (u->status & 3u) != 3u || !(u->capabilities >> 24 & 1u) || (u->capabilities >> 29 & 3u) == 3u) return UFS_NOT_RUNNING;
    if (busy) return UFS_BUSY;
    if (u->wr(u->ctx, RUN, 0)) return UFS_FAULT;
    u->wait_us(u->ctx, 1000);
    for (uint32_t i = 0; i < u->bytes; i += 4) *(volatile uint32_t *)(void *)(u->memory + i) = 0;
    u->publish(u->ctx);
    if (u->wr(u->ctx, BASE, (uint32_t)u->address) || u->wr(u->ctx, BASE_HIGH, (uint32_t)(u->address >> 32)) || u->wr(u->ctx, RUN, 1)) return UFS_FAULT;
    u->taken = 1;
    for (unsigned i = 0; i < 32; ++i) u->memory[COMMAND_AT + i] = 0;        /* the empty request is all zeros */
    const int r = exchange(u, 0, 0, 2000000, u->address + UFS_DATA_AT);
    if (r) return r;
    return u->memory[COMMAND_AT + 0x200] == 0x20 ? UFS_OK : UFS_FAILED;
}

void ufs_leave(struct ufs *u)
{
    if (u->taken) (void)u->wr(u->ctx, RUN, 0);
    u->taken = 0;
    u->write_first = u->write_end = 0;
}

/* to_drive: the data at UFS_DATA_AT goes to the drive. Not reachable from outside this file but through ufs_write. far: the drive's
 * bytes come into u->far (ufs_read_far alone; never with to_drive: what is written is always the shared memory's). */
static int send(struct ufs *u, uint8_t unit, const uint8_t *command, uint8_t length, uint32_t bytes, int to_drive, uint32_t us, int far)
{
    if (!u->taken) return UFS_NOT_RUNNING;
    if (far && (to_drive || !u->far || !bytes || u->far_address & 4095u)) return UFS_NO_ROOM;
    if (bytes & 3u || bytes > 0x40000u || bytes > (far ? u->far_bytes : u->bytes - UFS_DATA_AT)) return UFS_NO_ROOM;
    uint8_t *c = u->memory + COMMAND_AT;
    for (unsigned i = 0; i < 32; ++i) c[i] = 0;
    c[0] = 1;
    c[1] = !bytes ? 0 : to_drive ? 0x20 : 0x40;             /* data goes to the drive, or comes from it */
    c[2] = unit;
    c[12] = (uint8_t)(bytes >> 24);
    c[13] = (uint8_t)(bytes >> 16);
    c[14] = (uint8_t)(bytes >> 8);
    c[15] = (uint8_t)bytes;
    for (unsigned i = 0; i < length; ++i) c[16 + i] = command[i];
    const int r = exchange(u, !bytes ? 0 : to_drive ? 1 : 2, bytes, us, far ? u->far_address : u->address + UFS_DATA_AT);
    if (r) return r;
    if (c[0x200] != 0x21 || c[0x206]) return UFS_FAILED;
    return c[0x207] ? UFS_CHECK : UFS_OK;
}

int ufs_command(struct ufs *u, uint8_t unit, const uint8_t *command, uint8_t length, uint32_t bytes)
{
    /* Test ready, sense, inquiry, capacity, read (10), report units. Everything else, above all what writes, erases or changes settings, ends here. */
    static const uint8_t allowed[] = {0x00, 0x03, 0x12, 0x25, 0x28, 0xa0};
    unsigned ok = 0;
    for (unsigned i = 0; i < sizeof allowed; ++i) ok |= command[0] == allowed[i];
    if (!ok || length > 16) return UFS_FORBIDDEN;
    return send(u, unit, command, length, bytes, 0, 2000000, 0);
}

void ufs_allow(struct ufs *u, uint32_t first, uint32_t end)
{
    u->write_first = first < end ? first : 0;
    u->write_end = first < end ? end : 0;
}

int ufs_write(struct ufs *u, uint8_t unit, uint32_t block, uint16_t count, uint32_t block_bytes)
{
    const uint8_t command[10] = {0x2a, 0, (uint8_t)(block >> 24), (uint8_t)(block >> 16), (uint8_t)(block >> 8), (uint8_t)block, 0, (uint8_t)(count >> 8), (uint8_t)count, 0};
    if (!count || block_bytes != 4096) return UFS_NO_ROOM;
    if (unit || u->write_first >= u->write_end || block < u->write_first || (uint64_t)block + count > u->write_end) {
        ++u->refused;
        return UFS_FORBIDDEN;
    }
    ++u->written;
    return send(u, 0, command, 10, count * block_bytes, 1, 5000000, 0);
}

int ufs_flush(struct ufs *u)
{
    static const uint8_t command[10] = {0x35};              /* synchronize cache, the whole unit */
    if (u->write_first >= u->write_end) {
        ++u->refused;
        return UFS_FORBIDDEN;
    }
    return send(u, 0, command, 10, 0, 0, 30000000, 0);
}

int ufs_capacity(struct ufs *u, uint8_t unit, uint32_t *blocks, uint32_t *block_bytes)
{
    static const uint8_t command[10] = {0x25};
    int r = UFS_CHECK;
    for (unsigned i = 0; i < 3 && r == UFS_CHECK; ++i) r = ufs_command(u, unit, command, 10, 8);       /* the first may only report a past reset */
    if (r) return r;
    *blocks = be32(u->memory + UFS_DATA_AT) + 1;
    *block_bytes = be32(u->memory + UFS_DATA_AT + 4);
    return *block_bytes == 4096 && *blocks ? UFS_OK : UFS_FAILED;
}

int ufs_read(struct ufs *u, uint8_t unit, uint32_t block, uint16_t count, uint32_t block_bytes)
{
    const uint8_t command[10] = {0x28, 0, (uint8_t)(block >> 24), (uint8_t)(block >> 16), (uint8_t)(block >> 8), (uint8_t)block, 0, (uint8_t)(count >> 8), (uint8_t)count, 0};
    if (!count) return UFS_NO_ROOM;
    return ufs_command(u, unit, command, 10, count * block_bytes);
}

int ufs_read_far(struct ufs *u, uint8_t unit, uint32_t block, uint16_t count, uint32_t block_bytes)
{
    const uint8_t command[10] = {0x28, 0, (uint8_t)(block >> 24), (uint8_t)(block >> 16), (uint8_t)(block >> 8), (uint8_t)block, 0, (uint8_t)(count >> 8), (uint8_t)count, 0};
    const uint32_t bytes = (uint32_t)count * block_bytes;
    if (!count || !u->far || !u->arrived || bytes > u->far_bytes) return UFS_NO_ROOM;
    const int r = send(u, unit, command, 10, bytes, 0, 2000000, 1);
    /* Whatever came, and however much of it: the processor's own picture of that memory goes before anyone looks. */
    u->arrived(u->ctx, u->far, bytes);
    if (!r) ++u->far_reads;
    return r;
}
