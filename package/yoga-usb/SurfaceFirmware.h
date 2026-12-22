// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stddef.h>
#include <stdint.h>

// The wireless firmware on partition 4 of the system disk (surface-fw=<first sector>; made by tools/fetch-wireless-fw.py, written by
// tools/make-surface-usb-disk.py). Returns 0 and memory that stays allocated, or: -1 no such argument, -2 the disk is not ready in time,
// -3 not the image, -4 no such file, -5 a read failed or the sum differs, -6 no memory.
int surface_firmware_get(const char *name, uint8_t **data, size_t *size);

// The image's list, apart from the disk so that a host test reads the same bytes. `block` is its first 4096 bytes.
struct SurfaceFirmwareEntry { uint32_t block, bytes, sum; };
int surface_firmware_find(const uint8_t *block, const char *name, SurfaceFirmwareEntry *entry);
uint32_t surface_firmware_sum(uint32_t sum, const uint8_t *data, size_t size);
constexpr uint32_t kSurfaceFirmwareBlocks = 16384;                          // 64 MiB at most
