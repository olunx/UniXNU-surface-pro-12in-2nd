#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The logs of many boots, from both sides, on a sparse disk image: regions made, kept, dropped and exported by
tools/make-surface-usb-disk.py; chosen by package/yoga-usb/SurfaceLogArchive.h as the kernel does. Usage: tests/boot-logs.py"""
import hashlib
import json
import os
from pathlib import Path
import runpy
import struct
import subprocess
import tempfile
import zipfile
import zlib

root = Path(__file__).resolve().parents[1]
disk = runpy.run_path(str(root / 'tools/make-surface-usb-disk.py'))
# A raw disk on macOS answers anything but whole sectors with 'Invalid argument'.
plain_read, plain_write = os.pread, os.pwrite
def strict_read(fd, size, at): assert not (size % 512 or at % 512), ('read', size, at); return plain_read(fd, size, at)
def strict_write(fd, data, at): assert not (len(data) % 512 or at % 512), ('write', len(data), at); return plain_write(fd, data, at)
os.pread, os.pwrite = strict_read, strict_write
BLOCK, REGION, BOOTS = 4096, disk['LOG_BLOCKS'] * 4096, disk['LOG_BOOTS']
CHOOSER = r'''
#include "SurfaceLogArchive.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); const uint64_t first = strtoull(argv[2], 0, 10); uint64_t at = 0; SurfaceLogArchive a; char h[28];
    const bool ok = a.choose(first, atoi(argv[3]), 1027 * 8,
        [&](uint64_t s) { at = s * 512; fseeko(f, at, SEEK_SET); return fread(h, 1, 28, f) == 28 && !memcmp(h, "YOGALOG1", 8); },
        [&](uint64_t *n) { const unsigned slots[] = {1, 514}; for (unsigned b : slots) { struct { char m[8]; uint64_t s; } x; fseeko(f, at + b * 4096ull, SEEK_SET);
            if (fread(&x, 16, 1, f) != 1) return false;
            if (!memcmp(x.m, "YOGASNP1", 8) && x.s > *n) *n = x.s; } return true; });
    printf("%d %u %u %llu\n", ok, a.count, a.chosen, (unsigned long long)a.sequence);
}
'''

with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    (work / 'choose.cpp').write_text(CHOOSER)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wno-unused-parameter', '-I', str(root / 'package/yoga-usb'), str(work / 'choose.cpp'),
                    '-o', str(work / 'choose')], check=True)
    image = work / 'disk.img'
    image.touch()
    os.truncate(image, 500 * 1000 ** 3)
    fd = os.open(image, os.O_RDWR)
    parts = disk['write_gpt'](fd, 1 << 15)
    base = parts[4][0] * 512
    assert BOOTS * REGION < parts[4][1] * 512

    def choose(count=BOOTS):
        out = subprocess.check_output([str(work / 'choose'), str(image), str(parts[4][0]), str(count)], text=True).split()
        return [int(x) for x in out]

    def boot(entry, saves=3, panic=0):
        """What YogaBootLog.cpp leaves: each save goes to the slot its number names."""
        ok, count, region, sequence = choose()
        assert ok and count == BOOTS
        for number in range(sequence, sequence + saves):
            text = f'[5us] Surface boot: entry={entry} log={region + 1}\n[{number * 1000000}us] line\n'.encode()
            head = struct.pack('<8sQQIIII', b'YOGASNP1', number, len(text), len(text), zlib.crc32(text), panic, 0)
            at = base + region * REGION + (1 + ((number - 1) & 1) * 513) * BLOCK
            plain_write(fd, text, at + BLOCK)
            plain_write(fd, head, at)
        return region

    assert choose()[0] == 0                                   # nothing prepared: the kernel falls back to the single region
    prepare, boots = disk['prepare_logs'], disk['read_boots']
    identity, kept = prepare(fd, parts, False)
    assert kept == 0 and choose() == [1, BOOTS, 0, 1] and not boots(fd, parts)
    assert [boot('gputest'), boot('all', 4), boot('cover', 1, 1)] == [0, 1, 2]
    assert prepare(fd, parts, False) == (identity, 3)         # another bundle on the disk: the logs stay
    assert boot('touch') == 3
    lines = disk['pack_boots'](boots(fd, parts), work / 'logs.zip')
    with zipfile.ZipFile(work / 'logs.zip') as archive:
        assert archive.namelist() == ['01-gputest.txt', '02-all.txt', '03-cover-panic.txt', '04-touch.txt', 'boots.txt']
        assert b'[3000000us] line' in archive.read('01-gputest.txt') and b'[7000000us]' in archive.read('02-all.txt')
    assert 'panic' in lines[2]
    for n in range(BOOTS + 5):
        assert boot(f'n{n}') == (4 + n) % BOOTS               # full: the oldest is reused
    found = boots(fd, parts)
    assert len(found) == BOOTS and [number for number, _ in found] == sorted(number for number, _ in found)
    lines = disk['pack_boots'](found, work / 'logs.zip')
    with zipfile.ZipFile(work / 'logs.zip') as archive:
        assert archive.namelist()[-2] == f'{BOOTS:02d}-n{BOOTS + 4}.txt'
    torn = base + choose()[2] * REGION                        # a region whose text does not match its sum is passed on as it is
    for block in (2, 515):
        plain_write(fd, b'?', torn + block * BLOCK)
    disk['pack_boots'](boots(fd, parts), work / 'logs.zip')
    with zipfile.ZipFile(work / 'logs.zip') as archive:
        assert archive.namelist()[0] == '01-damaged.bin'
    fresh, kept = prepare(fd, parts, True)
    assert fresh != identity and kept == 0 and choose() == [1, BOOTS, 0, 1] and not boots(fd, parts)
    plain_write(fd, bytes(8), base + 7 * REGION)                # a damaged header ends the row there for the kernel; the tool makes it anew
    assert choose()[1] == 7 and prepare(fd, parts, False)[0] != fresh and choose()[1] == BOOTS
    data = b'SURFFW01' + os.urandom(3 * 4096 - 8)              # the wireless firmware lies behind the logs and touches none of them
    (work / 'wireless-fw.img').write_bytes(data)
    boot('keep')
    kept = boots(fd, parts)
    assert disk['write_firmware'](fd, parts, work, {'sha256': {'wireless-fw.img': hashlib.sha256(data).hexdigest()}})
    where = base + disk['FW_OFFSET']
    assert disk['FW_OFFSET'] == 1 << 30
    assert where >= base + BOOTS * REGION and where + disk['FW_LIMIT'] <= (parts[4][0] + parts[4][1]) * 512
    assert plain_read(fd, len(data), where) == data and boots(fd, parts) == kept and disk['write_firmware'](fd, parts, work, {'sha256': {}}) is False
    try:
        disk['write_firmware'](fd, parts, work, {'sha256': {'wireless-fw.img': '0' * 64}})
        raise AssertionError('accepted')
    except disk['Refused']:
        pass
    for n in range(40):                                       # the note about the builds: newest last, the oldest fall out, no log touched
        disk['write_note'](fd, parts, {'build': {'revision': f'{n:040d}', 'room': {'text': n}}, 'boot_args_variants': {'all': ''}})
        disk['write_note'](fd, parts, {'build': {'revision': f'{n:040d}', 'room': {'text': n}}, 'boot_args_variants': {'all': ''}})
    note = disk['read_note'](fd, parts).splitlines()
    assert json.loads(note[-1]) == {'build': {'revision': f'{39:040d}', 'room': {'text': 39}}, 'entries': ['xnu', 'all']} and 5 < len(note) < 40 and len(set(note)) == len(note)
    assert boots(fd, parts) == kept and disk['NOTE_OFFSET'] >= BOOTS * REGION
    os.close(fd)
print(f'PASS: logs of {BOOTS} boots: kept over a loader update, wrapped, exported, damaged, dropped')
