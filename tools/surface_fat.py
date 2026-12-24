#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""A FAT32 volume image with 4096-byte sectors, made from files. Standard library only.

    write_volume(target path, {'EFI/BOOT/BOOTAA64.EFI': bytes or Path, ...}, label) -> bytes of the image

The Surface's internal disk has 4096-byte blocks. A FAT volume made on a USB disk counts in 512-byte sectors and is no volume there, and the
installer copies blocks and knows no file system; so make-surface-usb-disk.py --for-internal makes the volume here, whole, as the internal
disk needs it. After Microsoft's "FAT32 File System Specification" (2000), long names included. The volume is only ever written anew.
"""
import math
import struct
from pathlib import Path

SECTOR = 4096
RESERVED = 32
MIB = 1 << 20
LEAST_CLUSTERS = 65525 + 16                                 # fewer would be FAT16 to whoever reads it
END = 0x0fffffff
DATE = (2026 - 1980) << 9 | 1 << 5 | 1                      # a fixed day: the same files give the same image


def _short(name, taken):
    """The 11-byte alias, and whether the name is that already."""
    stem, dot, extension = name.rpartition('.') if '.' in name else (name, '', '')
    keep = lambda text: ''.join(c for c in text.upper() if c.isalnum() or c in '_-')
    simple = keep(stem) == stem and keep(extension) == extension and 0 < len(stem) <= 8 and len(extension) <= 3
    if simple:
        alias = f'{stem:<8}{extension:<3}'
    else:
        for number in range(1, 1000):
            tail = f'~{number}'
            alias = f'{keep(stem)[:8 - len(tail)] + tail:<8}{keep(extension)[:3]:<3}'
            if alias not in taken:
                break
    if alias in taken:
        raise ValueError(f'two entries named {name}')
    taken.add(alias)
    return alias.encode('ascii'), simple


def _entry(alias, attributes, cluster, size):
    return struct.pack('<11sBBBHHHHHHHI', alias, attributes, 0, 0, 0, DATE, DATE, cluster >> 16, 0, DATE, cluster & 0xffff, size)


def _long(name, alias):
    total = 0
    for byte in alias:
        total = ((total & 1) << 7 | total >> 1) + byte & 0xff
    units = list(struct.unpack(f'<{len(name)}H', name.encode('utf-16-le')))
    units += [0] if len(units) % 13 else []
    units += [0xffff] * (-len(units) % 13)
    pieces = [units[at:at + 13] for at in range(0, len(units), 13)]
    out = b''
    for number in range(len(pieces), 0, -1):
        p = pieces[number - 1]
        out += struct.pack('<B5HBBB6HH2H', number | (0x40 if number == len(pieces) else 0), *p[:5], 0x0f, 0, total, *p[5:11], 0, *p[11:])
    return out


def write_volume(target, files, label='SURFMAC', spare=16 * MIB):
    tree = {}
    for name, source in files.items():
        parts = [part for part in name.split('/') if part]
        if not parts or any(len(part) > 255 or not part.isascii() or set(part) & set('\\:*?"<>|') for part in parts):
            raise ValueError(f'not a name for this volume: {name}')
        at = tree
        for part in parts[:-1]:
            at = at.setdefault(part, {})
        at[parts[-1]] = source

    length = lambda source: len(source) if isinstance(source, bytes) else Path(source).stat().st_size
    clusters_for = lambda size: max(1, math.ceil(size / SECTOR))
    chains = []                                             # (first cluster, clusters, content) in order
    next_free = [2]

    def reserve(count):
        first = next_free[0]
        next_free[0] += count
        return first

    def folder_size(items, root):
        entries = 1 if root else 2                          # the label, or . and ..
        taken = set()
        for name in items:
            _, simple = _short(name, taken)
            entries += 1 + (0 if simple else math.ceil(len(name) / 13))
        return clusters_for((entries + 1) * 32)

    def place(items, parent, root=False):
        first = reserve(folder_size(items, root))
        slot = len(chains)
        chains.append(None)
        out = struct.pack('<11sB20x', f'{label:<11}'[:11].encode('ascii'), 0x08) if root else \
            _entry(b'.          ', 0x10, first, 0) + _entry(b'..         ', 0x10, 0 if parent == 2 else parent, 0)
        taken = set()
        for name, source in items.items():
            alias, simple = _short(name, taken)
            if isinstance(source, dict):
                line = _entry(alias, 0x10, place(source, first), 0)
            else:
                size = length(source)
                if size >= 1 << 32:
                    raise ValueError(f'{name} is too large for FAT32')
                start = reserve(clusters_for(size)) if size else 0
                if size:
                    chains.append((start, clusters_for(size), source))
                line = _entry(alias, 0x20, start, size)
            out += (b'' if simple else _long(name, alias)) + line
        count = folder_size(items, root)
        chains[slot] = (first, count, out + bytes(count * SECTOR - len(out)))
        return first

    if place(tree, 0, True) != 2:
        raise AssertionError('the root folder is not the first cluster')
    clusters = max(LEAST_CLUSTERS, next_free[0] + math.ceil(spare / SECTOR))
    fat = math.ceil((clusters + 2) * 4 / SECTOR)
    total = math.ceil((RESERVED + 2 * fat + clusters) * SECTOR / MIB) * MIB // SECTOR
    fat = math.ceil((total - RESERVED + 2) * 4 / SECTOR)    # for the rounded size; a sector too many does no harm
    clusters = total - RESERVED - 2 * fat
    if clusters < 65525:
        raise AssertionError('too few clusters')

    boot = bytearray(SECTOR)
    struct.pack_into('<3s8sHBHBHHBHHHII', boot, 0, b'\xeb\x58\x90', b'SURFMAC ', SECTOR, 1, RESERVED, 2, 0, 0, 0xf8, 0, 32, 8, 0, total)
    struct.pack_into('<IHHIHH12xBBBI11s8s', boot, 36, fat, 0, 0, 2, 1, 6, 0x80, 0, 0x29, 0x53554d41, f'{label:<11}'[:11].encode('ascii'), b'FAT32   ')
    boot[510:512] = b'\x55\xaa'
    info = bytearray(SECTOR)
    struct.pack_into('<I', info, 0, 0x41615252)
    struct.pack_into('<III', info, 484, 0x61417272, clusters - (next_free[0] - 2), next_free[0])
    struct.pack_into('<I', info, 508, 0xaa550000)
    table = bytearray(fat * SECTOR)
    struct.pack_into('<II', table, 0, 0x0ffffff8, END)
    for first, count, _ in chains:
        links = list(range(first + 1, first + count)) + [END]
        struct.pack_into(f'<{count}I', table, first * 4, *links)
    with open(target, 'wb') as out:
        for at, block in ((0, boot), (1, info), (6, boot), (7, info), (RESERVED, table), (RESERVED + fat, table)):
            out.seek(at * SECTOR)
            out.write(block)
        for first, _, source in chains:
            out.seek((RESERVED + 2 * fat + first - 2) * SECTOR)
            if isinstance(source, bytes):
                out.write(source)
            else:
                with open(source, 'rb') as stream:
                    while block := stream.read(8 * MIB):
                        out.write(block)
        out.truncate(total * SECTOR)
    return total * SECTOR
