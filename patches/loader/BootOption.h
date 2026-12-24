/** @file
  Reading a firmware boot option (UEFI specification, EFI_LOAD_OPTION): does it start this file?

  Plain C on bytes, no EFI services, so that the Surface repository's tests/boot-option.c can run it on a host.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef SURFACE_BOOT_OPTION_H
#define SURFACE_BOOT_OPTION_H

#define SURFACE_OPTION_ACTIVE  1u

typedef unsigned char SURFACE_BYTE;

static inline unsigned
SurfaceLower (unsigned c)
{
  return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

/* 1 when the option is active and its first device path ends in the file `name` (ASCII, compared without case), through one or several
   file path nodes. 0 otherwise, and for anything malformed. */
static inline int
SurfaceOptionStarts (const SURFACE_BYTE *option, unsigned long size, const char *name)
{
  unsigned long at = 6, end, length, k, matched = 0;

  if (size < 8 || !(option[0] & SURFACE_OPTION_ACTIVE)) {
    return 0;
  }

  length = option[4] | (unsigned long)option[5] << 8;
  while (at + 2 <= size && (option[at] || option[at + 1])) {
    at += 2;
  }

  at += 2;                                                  /* the description's end */
  if (at > size || length > size - at) {
    return 0;
  }

  end = at + length;
  while (end - at >= 4) {
    const unsigned long node = option[at + 2] | (unsigned long)option[at + 3] << 8;

    if (node < 4 || node > end - at || option[at] == 0x7f) {
      break;
    }

    if (option[at] == 4 && option[at + 1] == 4) {           /* a piece of the file's path, UTF-16 */
      for (k = 4; k + 2 <= node; k += 2) {
        const unsigned c = option[at + k] | (unsigned)option[at + k + 1] << 8;

        if (!c) {
          break;
        }

        if (c == '\\' && matched && name[matched - 1] == '\\') {
          continue;                                         /* the separator given at the end of one piece and the start of the next */
        }

        if (c > 127 || !name[matched] || SurfaceLower (c) != SurfaceLower ((unsigned char)name[matched])) {
          return 0;
        }

        matched++;
      }
    }

    at += node;
  }

  return matched && !name[matched];
}

#endif
