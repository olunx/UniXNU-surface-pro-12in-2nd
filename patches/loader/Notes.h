/** @file
  What this port leaves on its own partitions for the loader, read as bytes: the store's first block (package/yoga-usb/surface_inner.h, inner_pack)
  and the note "the next start goes to Windows" (inner_once_pack). And the firmware's boot order with one option added or taken out.

  Plain C, no EFI services, so that the Surface repository's tests/boot-option.c can run it on a host.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef SURFACE_NOTES_H
#define SURFACE_NOTES_H

#include "BootOption.h"

#define SURFACE_BLOCK    4096u
#define SURFACE_ONCE_AT  (1016ull << 20)                    /* of the note, behind the start of the logs (INNER_ONCE_AT) */

typedef unsigned long long SURFACE_NUMBER;

static inline SURFACE_NUMBER
SurfaceGet (const SURFACE_BYTE *at, unsigned bytes)
{
  SURFACE_NUMBER v = 0;

  while (bytes) {
    v = v << 8 | at[--bytes];
  }

  return v;
}

static inline int
SurfaceIs (const SURFACE_BYTE *at, const char *mark)
{
  while (*mark) {
    if (*at++ != (SURFACE_BYTE)*mark++) {
      return 0;
    }
  }

  return 1;
}

static inline unsigned
SurfaceCrc (const SURFACE_BYTE *at, unsigned bytes)
{
  unsigned crc = 0xffffffffu, k;

  while (bytes--) {
    crc ^= *at++;
    for (k = 0; k < 8; k++) {
      crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0);
    }
  }

  return ~crc;
}

/* Where the logs begin, in bytes from the partition's start, by the partition's first block; ~0 when it is none of this port's. bytes: the
   partition's size. On the USB system disk the logs have a partition to themselves, on the internal one they are a region of the store. */
static inline SURFACE_NUMBER
SurfaceLogsAt (const SURFACE_BYTE block[SURFACE_BLOCK], SURFACE_NUMBER bytes)
{
  SURFACE_NUMBER first, blocks;

  if (SurfaceIs (block, "YOGALOG1")) {
    return bytes >= SURFACE_ONCE_AT + SURFACE_BLOCK ? 0 : ~0ull;
  }

  if (!SurfaceIs (block, "SURFMAC1") || SurfaceGet (block + SURFACE_BLOCK - 4, 4) != SurfaceCrc (block, SURFACE_BLOCK - 4)) {
    return ~0ull;
  }

  first  = SurfaceGet (block + 64, 8);                      /* region 1 of 3, 32 bytes each from byte 32 on */
  blocks = SurfaceGet (block + 72, 8);
  if (SurfaceGet (block + 88, 4) != 2 || blocks < SURFACE_ONCE_AT / SURFACE_BLOCK + 1 || first > bytes / SURFACE_BLOCK || blocks > bytes / SURFACE_BLOCK - first) {
    return ~0ull;
  }

  return first * SURFACE_BLOCK;
}

/* The note's number when it asks for Windows, 0 for anything else. */
static inline SURFACE_NUMBER
SurfaceOnceNumber (const SURFACE_BYTE note[SURFACE_BLOCK])
{
  if (!SurfaceIs (note, "SURFONCE") || SurfaceGet (note + 8, 4) != 1 || SurfaceGet (note + 28, 4) != SurfaceCrc (note, 28) || SurfaceGet (note + 12, 4) != 1) {
    return 0;
  }

  return SurfaceGet (note + 16, 8);
}

/* Is the option's description this text? */
static inline int
SurfaceOptionNamed (const SURFACE_BYTE *option, unsigned long size, const char *name)
{
  unsigned long at = 6;

  while (at + 2 <= size) {
    if (option[at + 1] || option[at] != (SURFACE_BYTE)*name) {
      return 0;
    }

    if (!*name++) {
      return 1;
    }

    at += 2;
  }

  return 0;
}

/* The boot order with `number` at its front (first) or without it; every other option keeps its place among the others. `out` holds count + 1. */
static inline unsigned
SurfaceOrder (const unsigned short *order, unsigned count, unsigned short number, int first, unsigned short *out)
{
  unsigned n, used = 0;

  if (first) {
    out[used++] = number;
  }

  for (n = 0; n < count; n++) {
    if (order[n] != number) {
      out[used++] = order[n];
    }
  }

  return used;
}

#endif
