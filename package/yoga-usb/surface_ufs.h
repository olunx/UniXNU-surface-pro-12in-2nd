/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Reading, and only reading, from the internal storage through its host controller as the firmware left it: running, linked and at speed. Nothing is
 * reset or set up; if it is not running, that is the result. There is no way to write here: ufs_command refuses every SCSI command that is not on its
 * short list of reading ones, before anything reaches the controller. Hardware independent; SurfaceUfs.cpp has the registers and the memory,
 * tests/surface-ufs.c a simulated drive. Layouts: UFSHCI 3.0 and UFS 3.1, as in Linux include/ufs/ufshci.h. */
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
};
enum { UFS_OK = 0, UFS_FAULT = -1, UFS_NOT_RUNNING = -2, UFS_BUSY = -3, UFS_TIMEOUT = -4, UFS_FAILED = -5, UFS_FORBIDDEN = -6, UFS_NO_ROOM = -7, UFS_CHECK = -8 };

int ufs_take(struct ufs *u);                                /* its command list replaced by ours, and one empty exchange with the drive */
void ufs_leave(struct ufs *u);                              /* the list stopped again */
/* The answer is at memory + UFS_DATA_AT. */
int ufs_command(struct ufs *u, uint8_t unit, const uint8_t *command, uint8_t length, uint32_t bytes);
int ufs_capacity(struct ufs *u, uint8_t unit, uint32_t *blocks, uint32_t *block_bytes);
int ufs_read(struct ufs *u, uint8_t unit, uint32_t block, uint16_t count, uint32_t block_bytes);

#ifdef __cplusplus
}
#endif
