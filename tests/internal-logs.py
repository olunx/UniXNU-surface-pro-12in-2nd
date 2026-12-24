#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The logs of a system on the internal disk, all the way: found on a USB system disk as make-surface-usb-disk.py lays it out and copied there by
the kernel's code (surface_inner.c, inner_usb_find and inner_take_logs, on sparse images), then exported by the tool's --dump-log. Nothing on the
USB disk outside that place changes; a copy that was cut off, or a disk that only resembles ours, gives nothing. tests/internal-logs.py"""
import binascii
import json
import os
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile
import zipfile

root = Path(__file__).resolve().parents[1]
disk = runpy.run_path(str(root / 'tools/make-surface-usb-disk.py'))
B, REGION, MIB = 4096, disk['LOG_BLOCKS'] * 4096, 1 << 20
TAKE = r'''
#include "surface_inner.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static long writes, stop; static uint64_t low = ~0ull, high;
static int rd(void *c, uint64_t b, uint32_t n, uint8_t *o) { return pread(*(int *)c, o, n * 4096ul, (off_t)(b * 4096)) != (ssize_t)(n * 4096ul); }
static int wr(void *c, uint64_t b, uint32_t n, const uint8_t *i) { if (stop && ++writes >= stop) return 1; if (b < low) low = b; if (b + n > high) high = b + n;
    return pwrite(*(int *)c, i, n * 4096ul, (off_t)(b * 4096)) != (ssize_t)(n * 4096ul); }
static int fl(void *c) { (void)c; return 0; }
int main(int argc, char **argv) {
    int usb = open(argv[1], O_RDWR), in = open(argv[2], O_RDONLY); struct stat st; uint64_t logs = 0; static uint8_t scratch[(2 * INNER_PIECE + 1) * INNER_BLOCK];
    struct inner_io u = {&usb, rd, wr, fl}, i = {&in, rd, 0, 0}; assert(argc == 4 && usb >= 0 && in >= 0 && !fstat(usb, &st)); stop = atol(argv[3]);
    int r = inner_usb_find(&u, (uint64_t)st.st_size / 512, scratch, &logs);
    if (!r) { r = inner_take_logs(&i, 7, &u, logs + INNER_TAKEN_AT / 4096, 1798000000, scratch, 0, 0);
        assert(low >= logs + INNER_TAKEN_AT / 4096 && high <= logs + INNER_TAKEN_AT / 4096 + INNER_TAKEN_BLOCKS); }
    printf("%d %llu", r, (unsigned long long)logs); return 0; }
'''


def boot(fd, base, region, number, entry):
    text = f'[5us] Surface boot: entry={entry} log={region + 1}\n[{number * 1000000}us] line\n'.encode()
    head = struct.pack('<8sQQIIII', b'YOGASNP1', number, len(text), len(text), binascii.crc32(text), 0, 0)
    at = base + region * REGION + (1 + ((number - 1) & 1) * 513) * B
    os.pwrite(fd, text, at + B)
    os.pwrite(fd, head, at)


with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    (work / 'take.c').write_text(TAKE)
    subprocess.run([os.environ.get('CC', 'cc'), '-O1', '-Wall', '-I', str(root / 'package/yoga-usb'), str(work / 'take.c'), str(root / 'package/yoga-usb/surface_inner.c'),
                    '-o', str(work / 'take')], check=True)
    usb, inner = work / 'usb.img', work / 'inner.img'
    for path, size in ((usb, 60 * 1000 ** 3), (inner, 1100 * MIB)):
        path.touch()
        os.truncate(path, size)
    fd = os.open(usb, os.O_RDWR)
    parts = disk['write_gpt'](fd, 1 << 15)
    disk['prepare_logs'](fd, parts, True)
    base = parts[4][0] * 512
    head = os.pread(fd, B, base)
    boot(fd, base, 0, 1, 'usbone')
    os.pwrite(fd, b'NEXT', base + 1016 * MIB)               # what lies behind it, and in front
    os.pwrite(fd, b'LAST', base + 64 * REGION - 4)

    # The internal disk: the boot that came over with the installation, and two of its own.
    other = os.open(inner, os.O_RDWR)
    for region in range(64):
        os.pwrite(other, head, 7 * B + region * REGION)
    boot(other, 7 * B, 0, 1, 'usbone')
    boot(other, 7 * B, 1, 2, 'inone')
    boot(other, 7 * B, 2, 3, 'intwo')
    os.pwrite(other, b'SURFNOTE' + json.dumps({'build': 'x'}).encode() + b'\n', 7 * B + 1020 * MIB)

    def take(stop=0):
        code, logs = subprocess.check_output([str(work / 'take'), str(usb), str(inner), str(stop)], text=True).split()
        return int(code), int(logs)

    read_taken = disk['read_taken']
    assert read_taken(fd, parts) is None
    assert take(400)[0] == -1 and read_taken(fd, parts) is None             # pulled out half way
    assert take() == (0, parts[4][0] // 8)
    when, note, boots = read_taken(fd, parts)
    assert when == 1798000000 and note == b'{"build": "x"}\n' and [n for n, _ in boots] == [1, 2, 3]
    assert os.pread(fd, 4, base + 1016 * MIB) == b'NEXT' and os.pread(fd, 4, base + 64 * REGION - 4) == b'LAST' and len(disk['read_boots'](fd, parts)) == 1
    assert take(400)[0] == -1 and read_taken(fd, parts) is None and take()[0] == 0      # a later copy that is cut off leaves no old one that looks new

    # --dump-log as it runs on the Mac
    names, said = disk['main'].__globals__, []
    names.update(check_disk=lambda name: ('disk9', {}), find_disk=lambda: 'disk9', run=lambda *a, **k: None, open_disk=lambda name, write: os.open(usb, os.O_RDONLY), say=said.append)
    keep = sys.platform, sys.argv, os.geteuid
    sys.platform, os.geteuid = 'darwin', lambda: 0
    out = work / 'logs.zip'
    try:
        sys.argv = ['x', '--dump-log', str(out)]
        disk['main']()
        files = zipfile.ZipFile(out)
        assert files.namelist() == ['01-usbone.txt', 'boots.txt', 'internal/01-inone.txt', 'internal/02-intwo.txt', 'internal/boots.txt', 'internal/builds.txt'], files.namelist()
        assert b'entry=intwo' in files.read('internal/02-intwo.txt') and any('From the internal disk' in line for line in said)
        damaged = base + disk['TAKEN_OFFSET'] + 5 * B + 9
        os.pwrite(fd, b'!', damaged)
        try:
            disk['main']()
        except SystemExit:
            assert any('damaged' in line for line in said)
        else:
            raise AssertionError('damaged logs exported')
    finally:
        sys.platform, sys.argv, os.geteuid = keep
    disk['prepare_logs'](fd, parts, True)
    assert read_taken(fd, parts) is None                    # --clear-logs

    # Not one of ours: a byte of the table, of the header, partition 3 not beginning as partition 4 does, a smaller partition 4 under right checksums.
    for at in (512 + 60, 1024 + 3 * 128 + 33, parts[3][0] * 512 + 9):
        old = os.pread(fd, 1, at)
        os.pwrite(fd, bytes([old[0] ^ 1]), at)
        assert take()[0] == -16
        os.pwrite(fd, old, at)
    assert take()[0] == 0
    table, first = bytearray(os.pread(fd, 16384, 1024)), bytearray(os.pread(fd, 512, 512))
    struct.pack_into('<Q', table, 3 * 128 + 40, struct.unpack_from('<Q', table, 3 * 128 + 40)[0] - 8)
    struct.pack_into('<I', first, 88, binascii.crc32(table))
    struct.pack_into('<I', first, 16, 0)
    struct.pack_into('<I', first, 16, binascii.crc32(first[:92]))
    os.pwrite(fd, table, 1024)
    os.pwrite(fd, first, 512)
    assert take()[0] == -16
print("PASS: the internal disk's logs: copied onto a USB system disk past everything else on it, exported by the Mac's tool beside that disk's own, nothing from a copy cut off, damaged, or a disk of another kind")
