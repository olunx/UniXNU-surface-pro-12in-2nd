/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The internal storage through its host controller as the firmware left it: running, linked and at speed. Nothing is reset or set up; if it is
 * not running, that is the result. ufs_command refuses every SCSI command that is not on its short list of reading ones, before anything reaches
 * the controller.
 *
 * Writing (branch optim, 2026-12-24, the owner: the internal disk is to hold both systems, and the writing part may be written ahead but stays
 * shut): there is one way, ufs_write, and it is shut until ufs_allow has named a run of blocks. It writes plain blocks of unit 0 inside that run
 * and nothing else: no other unit (the firmware's are units of the same drive), no erase, no format, no settings, no command of the caller's
 * choosing. The run comes from surface_inner.c, which takes it from partitions of this port's own types and from nowhere else.
 * Hardware independent; SurfaceUfs.cpp has the registers and the memory, tests/surface-ufs.c a simulated drive. Layouts: UFSHCI 3.0 and UFS 3.1,
 * as in Linux include/ufs/ufshci.h. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define UFS_DATA_AT 0x3000u                                 /* in the shared memory: list, command, then the data */
struct ufs {
    void *ctx;
    int (*rd)(void *ctx, uint32_t offset, uint32_t *value);
    int (*wr)(void *ctx, uint32_t offset, uint32_t value);
    void (*wait_us)(void *ctx, uint32_t us);
    void (*publish)(void *ctx);
    uint8_t *memory;                                        /* 4 KiB aligned, plain memory without caching (device memory would refuse unaligned access), or coherent */
    uint64_t address;
    uint32_t bytes;
    uint32_t capabilities, version, status, taken, last_ocs, last_response;
    uint32_t write_first, write_end;                        /* blocks of unit 0 that may be written, [first, end); both 0: none */
    uint32_t written, refused;                              /* write commands sent, and turned away here */
    /* 2026-12-31, reads in memory the processor caches (ufs_read_far), as the USB system disk has them since build 4ee52ed: memory of the
     * caller's, 4 KiB aligned and in one piece, that nothing but the drive writes; after every read the caller drops its cache lines
     * (arrived). All zero: there is none, and ufs_read_far answers UFS_NO_ROOM. */
    uint8_t *far;
    uint64_t far_address;
    uint32_t far_bytes;
    void (*arrived)(void *ctx, const uint8_t *data, uint32_t bytes);
    uint32_t far_reads;
};
enum { UFS_OK = 0, UFS_FAULT = -1, UFS_NOT_RUNNING = -2, UFS_BUSY = -3, UFS_TIMEOUT = -4, UFS_FAILED = -5, UFS_FORBIDDEN = -6, UFS_NO_ROOM = -7, UFS_CHECK = -8 };

int ufs_take(struct ufs *u);                                /* its command list replaced by ours, and one empty exchange with the drive */
void ufs_leave(struct ufs *u);                              /* the list stopped again */
/* The answer is at memory + UFS_DATA_AT. */
int ufs_command(struct ufs *u, uint8_t unit, const uint8_t *command, uint8_t length, uint32_t bytes);
int ufs_capacity(struct ufs *u, uint8_t unit, uint32_t *blocks, uint32_t *block_bytes);
int ufs_read(struct ufs *u, uint8_t unit, uint32_t block, uint16_t count, uint32_t block_bytes);
/* The same read with the answer at u->far, one command of up to far_bytes (256 KiB at the most, one entry of the data's table). arrived is
 * called for what was asked whether or not the command went through. */
int ufs_read_far(struct ufs *u, uint8_t unit, uint32_t block, uint16_t count, uint32_t block_bytes);
/* The only blocks ufs_write will write from now on; first >= end shuts it again. */
void ufs_allow(struct ufs *u, uint32_t first, uint32_t end);
/* count blocks from memory + UFS_DATA_AT to unit 0. UFS_FORBIDDEN, with nothing sent, for another unit or a block outside the allowed run. */
int ufs_write(struct ufs *u, uint8_t unit, uint32_t block, uint16_t count, uint32_t block_bytes);
/* What was written is on the drive's flash when this returns UFS_OK. Shut like ufs_write. */
int ufs_flush(struct ufs *u);

#ifdef __cplusplus
}
#endif
