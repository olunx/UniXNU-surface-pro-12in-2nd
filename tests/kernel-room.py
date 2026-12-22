#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/kernel-room.py on a small made-up collection."""
from pathlib import Path
import runpy
import struct

room = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'tools/kernel-room.py'))['room']


def header(segments, entries=()):
    body = b''.join(struct.pack('<II16sQQQQIIII', 0x19, 72, n.encode(), va, size, 0, 0, 0, 0, 0, 0) for n, va, size in segments)
    for name, offset in entries:
        body += struct.pack('<IIQQII32s', 0x80000035, 64, 0, offset, 32, 0, name.encode())
    return struct.pack('<8I', 0xfeedfacf, 0x100000c, 0, 12, len(segments) + len(entries), len(body), 0, 0) + body


parts = [header([('__TEXT', 0x1000, 0x3000), ('__TEXT_EXEC', 0x20000, 0x4000), ('__KLD', 0x24000, 0x1000), ('__DATA', 0x40000, 0x1000)]),
         header([('__TEXT', 0x6000, 0x1000), ('__DATA', 0x44000, 0x2000), ('__LINKEDIT', 0, 0x100000)])]
blob = b''.join(p.ljust(4096, b'\0') for p in parts)
top = header([('__PRELINK_TEXT', 0x1000, 0xf000), ('__DATA', 0x30000, 0x18000)], [('com.apple.kernel', 4096), ('a.kext', 8192)])
found = room(top.ljust(4096, b'\0') + blob)
assert (found['text'], found['code'], found['data']) == (0x9000, 0xb000, 0x10000) and found['kernel']['__DATA'] == 0x1000, found
print('PASS: room beside the kernel')
