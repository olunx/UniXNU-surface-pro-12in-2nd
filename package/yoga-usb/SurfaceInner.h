// SPDX-License-Identifier: BSD-2-Clause-Patent
// The internal disk as a system disk (branch optim, 2026-12-24): what the start from it (YogaUsbTransport.cpp), the copy onto it
// (SurfaceInstall.cpp) and the look at it (SurfaceUfs.cpp) share. Places come from surface_inner.c and from nowhere else.
#pragma once
#include "surface_inner.h"
#include "surface_ufs.h"

// The gate. 0: in the kernel that is built, nothing calls ufs_allow, and without it surface_ufs.c refuses every write and every flush. It
// becomes 1 in one commit of its own, on the day the owner has a recovery stick that starts and says that the internal disk's free space may be written
// (AGENTS.md). tests/inner-shut.py holds it at 0 and holds ufs_allow behind it.
#ifndef SURFACE_INNER_WRITES
#define SURFACE_INNER_WRITES 0
#endif
enum surface_gate {
    SURFACE_GATE_LOADER,        // the loader's partition, for the copy
    SURFACE_GATE_STORE,         // the store's partition, for the copy
    SURFACE_GATE_RUNNING,       // the logs' and the Data's regions of a store: a start from the internal disk. Never its system.
};
// Opens writing for that run of blocks; false, with nothing opened, when the gate is shut or the place is not there.
bool surface_inner_gate(ufs *u, const inner_place *place, const inner_store *store, surface_gate what);
inner_io surface_inner_io(ufs *u);

// SurfaceUfs.cpp: the controller as the firmware left it, taken over; null if it is not running or in use here already. blocks: of 4096 bytes.
ufs *surface_ufs_open(uint32_t *blocks);
void surface_ufs_close(ufs *u);

// YogaUsbTransport.cpp: the USB system disk as a source. Blocks of 4096 bytes from the disk's start.
struct SurfaceCopySizes { uint64_t root, rootBlocks, logs, data, dataBlocks; };
bool surfaceCopySizes(SurfaceCopySizes *out);               // false in a start from the internal disk
bool surfaceCopyRead(uint64_t block, uint32_t count, uint8_t *out);
bool surfaceCopyHold(bool on);
bool surfaceDataWatch(uint8_t *bits);
void surfaceDataMark(uint64_t block);
uint64_t surfaceDataTouchedCount();
bool surfaceDataTake(uint64_t *block, uint32_t *count, uint32_t most);
bool surfaceOnceWrite(const uint8_t *block);
// Where the logs of the disk this system runs from begin; inner: that is the internal disk.
bool surfaceLogsPlace(uint64_t *first, bool *inner);
// The place on the USB system disk this system runs from where the internal disk's logs are taken along (INNER_TAKEN_AT): from its start, never past
// its end, and in a start from the internal disk not at all.
bool surfaceTakenWrite(uint64_t block, uint32_t count, const uint8_t *in);
bool surfaceTakenSync();

// SurfaceUsbDisk.cpp: a stick or disk in the other USB-C port, for this port's own use beside the system's. hold: null when there is none in that
// place; the disk may be pulled out at any time, move then says false. count * block size: at most USB_STORAGE_BYTES.
constexpr unsigned kSurfaceSticks = 4;
void *surface_stick_hold(unsigned place, uint64_t *blocks, uint32_t *blockSize);
bool surface_stick_move(void *stick, uint64_t block, uint32_t count, uint8_t *bytes, bool reading);
bool surface_stick_sync(void *stick);
void surface_stick_drop(void *stick);
