#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""How much further the kernel can grow before the prelink step refuses it: free bytes around its own segments in the finished collection.
Prints one JSON line. text: the largest free run in __PRELINK_TEXT beside what its __TEXT (header, constants, strings) uses; code: between its last code
and the collection's data; data: the largest free run in the collection's __DATA beside its own. Usage: kernel-room.py KERNELCACHE"""
import json
from pathlib import Path
import struct
import sys

SEGMENT, ENTRY = 0x19, 0x80000035


def commands(data, at):
    magic, _, _, _, count, _ = struct.unpack_from('<6I', data, at)
    if magic != 0xfeedfacf:
        raise SystemExit('not a 64-bit Mach-O')
    at += 32
    for _ in range(count):
        command, size = struct.unpack_from('<II', data, at)
        yield command, at, size
        at += size


def segments(data, at):
    found = {}
    for command, offset, _ in commands(data, at):
        if command == SEGMENT:
            name, va, size = struct.unpack_from('<16sQQ', data, offset + 8)
            found[name.rstrip(b'\0').decode()] = (va, va + size)
    return found


def room(data):
    entries = {}
    for command, at, _ in commands(data, 0):
        if command == ENTRY:
            _, offset, name = struct.unpack_from('<QQI', data, at + 8)
            entries[data[at + name:data.index(b'\0', at + name)].decode()] = segments(data, offset)
    roots, kernel = segments(data, 0), entries['com.apple.kernel']
    taken = sorted(span for entry in entries.values() for name, span in entry.items() if span[1] > span[0] and name != '__LINKEDIT')

    def largest(begin, end):
        best, cursor = 0, begin
        for low, high in taken:
            if high <= cursor or low >= end:
                continue
            best, cursor = max(best, low - cursor), max(cursor, high)
        return max(best, end - cursor)

    last = max(kernel[name][1] for name in ('__TEXT_EXEC', '__KLD', '__LAST') if name in kernel and kernel[name][1] > kernel[name][0])
    size = {name: high - low for name, (low, high) in kernel.items() if name in ('__TEXT', '__TEXT_EXEC', '__DATA', '__DATA_CONST')}
    return {'text': largest(*roots['__PRELINK_TEXT']), 'code': roots['__DATA'][0] - last, 'data': largest(*roots['__DATA']), 'kernel': size}


if __name__ == '__main__':
    print(json.dumps(room(Path(sys.argv[1]).read_bytes())))
