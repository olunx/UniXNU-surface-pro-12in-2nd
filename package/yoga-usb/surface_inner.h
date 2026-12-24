/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Where on the internal disk this port may write, and the copy of a system onto it (branch optim, 2026-12-24).
 *
 * The owner's decision: the internal disk keeps Windows and gets macOS beside it. He frees the space in Windows himself and makes the
 * partitions there, giving them this port's own type identifiers; this port never writes the partition table, and never a block that
 * is not inside a partition of one of these two types:
 *
 *     loader  2e664a42-ac93-490c-a5e1-489ed22f3903   a FAT volume with the loader, kernel and boot menu (inner_loader)
 *     store   c7b3a71e-1d7d-4ee0-b6dc-84ebfc3e1563   one block that says what lies where, then the system images, the logs and the Data
 *
 * inner_find reads the partition table and gives the two places, or refuses: a table that does not check out (signature, both
 * checksums, the second copy at the end of the disk saying the same), a type of ours twice, a partition of ours that reaches outside
 * the table's usable blocks or into another partition. Windows' own partitions are recognised by nothing here: whatever is not ours
 * is not written.
 *
 * The store's first block (inner_store) names three regions and how far each one is: empty, being written, complete. inner_install
 * lays them out, copies each from a source and reads every piece back; a region is marked complete only after all of it compared
 * equal and reached the flash. The Data may be in use while it is copied: what changes meanwhile is copied again, and only the last
 * few blocks with the source held still, so the copy is the source at one instant, as after a power cut. Every write of this file goes through one function that checks it against its partition's place, and the
 * driver below checks the same run once more (surface_ufs.h, ufs_allow).
 *
 * Blocks are 4096 bytes, the internal disk's. Hardware independent: tests/surface-inner.c runs it on a disk in memory. */
#ifndef SURFACE_INNER_H
#define SURFACE_INNER_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define INNER_BLOCK 4096u
#define INNER_PIECE 64u                                     /* blocks in one read or write: 256 KiB, what surface_ufs.c carries */
#define INNER_REGIONS 3u
enum { INNER_SYSTEM = 0, INNER_LOGS = 1, INNER_DATA = 2 };
enum { INNER_EMPTY = 0, INNER_WRITING = 1, INNER_COMPLETE = 2 };
enum {
    INNER_OK = 0,
    INNER_IO = -1,              /* the disk did not do what was asked */
    INNER_NO_TABLE = -2,        /* no partition table of the kind expected */
    INNER_BAD_TABLE = -3,       /* a checksum or a number in it is wrong */
    INNER_TABLES_DIFFER = -4,   /* the copy at the end of the disk says something else */
    INNER_NONE = -5,            /* no store partition: there is nowhere to write */
    INNER_TWICE = -6,           /* a type of ours is there more than once */
    INNER_OUTSIDE = -7,         /* a partition of ours reaches into another one */
    INNER_SMALL = -8,           /* the store cannot hold what is asked */
    INNER_NO_STORE = -9,        /* the store's first block is not ours, or damaged */
    INNER_VERIFY = -10,         /* what was read back is not what was written */
    INNER_SOURCE = -11,         /* the source did not give its blocks */
    INNER_BUSY = -13,           /* the source changes faster than it can be copied */
    INNER_RANGE = -12,          /* a write outside the store was asked of this file: a fault of its caller, nothing was written */
};

struct inner_io {
    void *ctx;
    /* count <= INNER_PIECE. 0 when done. */
    int (*read)(void *ctx, uint64_t block, uint32_t count, uint8_t *out);
    int (*write)(void *ctx, uint64_t block, uint32_t count, const uint8_t *in);
    int (*flush)(void *ctx);
};
struct inner_place {
    uint64_t store_first, store_blocks;                     /* absolute blocks */
    uint64_t loader_first, loader_blocks;                   /* 0, 0: there is none */
    uint32_t partitions;                                    /* in use in the table, ours included */
};
/* scratch: 5 blocks. disk_blocks: the disk's size as its capacity command gives it. */
int inner_find(const struct inner_io *io, uint64_t disk_blocks, uint8_t *scratch, struct inner_place *out);

struct inner_region { uint64_t first, blocks, used; uint32_t state; };       /* first: blocks from the store's start; used: blocks that hold something */
struct inner_store { uint64_t store_blocks; struct inner_region region[INNER_REGIONS]; };
/* Regions one after another from 1 MiB on, each rounded up to 1 MiB. need: blocks for each. */
int inner_layout(uint64_t store_blocks, const uint64_t need[INNER_REGIONS], struct inner_store *out);
void inner_pack(const struct inner_store *store, uint8_t block[INNER_BLOCK]);
/* INNER_NO_STORE unless the block is a store's first block made for a partition of exactly this size, with regions that lie in it. */
int inner_unpack(const uint8_t block[INNER_BLOCK], uint64_t store_blocks, struct inner_store *out);
/* The store's first block as it is on the disk. scratch: 1 block. */
int inner_open(const struct inner_io *io, const struct inner_place *place, uint8_t *scratch, struct inner_store *out);

struct inner_source {
    void *ctx;
    uint64_t blocks;                                        /* how much there is to copy */
    /* block: from the source's own start. count <= INNER_PIECE. 0 when done. */
    int (*read)(void *ctx, uint64_t block, uint32_t count, uint8_t *out);
    /* The rest may be null. next: the first run at or after *block that is to be copied, *count <= INNER_PIECE; 0 when there is none left. */
    int (*next)(void *ctx, uint64_t *block, uint32_t *count);
    /* For a source in use. changed takes one run out of what was written since it was last asked, 0 when there is none; left: how many blocks
     * such runs still hold. hold(1): nothing changes from now on until hold(0), and read goes on working; 0 when it is held. */
    int (*changed)(void *ctx, uint64_t *block, uint32_t *count);
    uint64_t (*left)(void *ctx);
    int (*hold)(void *ctx, int on);
};
#define INNER_STILL 2048u                                   /* 8 MiB: few enough to copy while the source is held */
/* How the store is divided: the system's need and 8 GiB more for a later, larger one (what is left over if there is less), the logs' need, and
 * the rest for the Data, which must hold its need. INNER_SMALL if it does not fit; short_of, if not null, then has the blocks missing. */
int inner_rooms(uint64_t store_blocks, const uint64_t need[INNER_REGIONS], uint64_t room[INNER_REGIONS], uint64_t *short_of);
/* Makes the store anew for these three sources and copies them. scratch: 2 * INNER_PIECE + 1 blocks. progress may be null; it is
 * called after every piece with the region and the blocks of it done. A source with no blocks leaves its region empty.
 * On any failure the region at hand stays marked "being written" and the function returns at once. */
int inner_install(const struct inner_io *io, const struct inner_place *place, const struct inner_source source[INNER_REGIONS], const uint64_t room[INNER_REGIONS],
                  uint8_t *scratch, void (*progress)(void *ctx, unsigned region, uint64_t done), void *progress_ctx);

/* The loader's FAT volume, an image, into the loader's partition: its first block last, so that a copy that did not finish is no volume. crc: the
 * image's checksum, compared over what was read back. scratch as above. */
int inner_loader(const struct inner_io *io, const struct inner_place *place, const struct inner_source *image, uint32_t crc, uint8_t *scratch);

/* "The next start goes to Windows": one block in the logs' region, INNER_ONCE_AT bytes behind its start (on the USB system disk: of partition 4),
 * where nothing else lies (logs below 257 MiB, the build's note at 1020 MiB). The loader reads it and never writes it: a number says which
 * request it is, and the loader keeps the last one it followed in a firmware variable of its own (patches/loader/Once.c). */
#define INNER_ONCE_AT (1016ull << 20)
void inner_once_pack(uint64_t number, uint32_t windows, uint8_t block[INNER_BLOCK]);

/* The loader's FAT volume as tools/make-surface-usb-disk.py --for-internal leaves it on the USB system disk, INNER_IMAGE_AT bytes behind the start of its
 * partition 4: one block that says how many blocks follow and their checksum, then those. INNER_NO_STORE if the block says nothing of the kind. */
#define INNER_IMAGE_AT (2ull << 30)
int inner_image(const uint8_t block[INNER_BLOCK], uint32_t *blocks, uint32_t *crc);

uint32_t inner_crc32(const uint8_t *bytes, uint32_t length, uint32_t seed);

#ifdef __cplusplus
}
#endif
#endif
