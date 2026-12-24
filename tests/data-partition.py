#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The Data partition from both sides, on a sparse disk image: made and judged by tools/make-surface-usb-disk.py, used by the kernel's
Data channel under RamBlock's persistent store. Usage: tests/data-partition.py <RamBlock checkout>"""
import hashlib
import os
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
ram = Path(sys.argv[1]).resolve()
disk = runpy.run_path(str(root / 'tools/make-surface-usb-disk.py'))
state = disk['data_state']
text = (root / 'package/yoga-usb/YogaUsbTransport.cpp').read_text()
start = text.index('// The Data partition of the system disk')
channel = text[start:text.index('// --- for the copy onto the internal disk', start)]


def pack(path, logical, extents):
    path.write_bytes(b'DBRDISK1' + struct.pack('<IIQQ', 1, 4096, logical, len(extents)) +
                     b''.join(struct.pack('<QQ', at, len(data)) for at, data in extents) + b''.join(data for _, data in extents))


def refused(call, *args):
    try:
        call(*args)
    except disk['Refused']:
        return
    raise AssertionError('accepted')


with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    pack(work / 'seed.dbr', 64 << 30, [(0, os.urandom(4096 * 300)), (4096 * 1000, bytes(4096) + os.urandom(4096 * 50)),
                                       ((64 << 30) - 4096, os.urandom(4096))])
    pack(work / 'other.dbr', 64 << 30, [(0, os.urandom(4096))])
    seed, other = (disk['seed_identity'](work / name) for name in ('seed.dbr', 'other.dbr'))
    image = work / 'disk.img'
    image.touch()
    os.truncate(image, 500 * 1000 ** 3)
    fd = os.open(image, os.O_RDWR)
    starts = disk['write_gpt'](fd, 1 << 15)
    header = bytearray(4096)
    struct.pack_into('<8sIIQ', header, 0, b'SHNGROOT', 1, 3, starts[2][1] * 512)
    header[-32:] = hashlib.sha256(header[:-32]).digest()
    os.pwrite(fd, header, starts[2][0] * 512)
    disk['write_log'](fd, starts[3][0] * 512)
    parts = disk['inspect_disk'](fd)[0]
    assert state(fd, parts, seed) == 'none' and 'surface-data' not in disk['storage_arguments'](parts, 1, 'x')
    before = disk['read_at'](fd, 0, 2048 * 512)

    first, count = disk['plan_data'](fd, parts, seed[0])
    assert first >= parts[4][0] + parts[4][1] and count == 256 << 21 and not first % 2048
    disk['add_data_partition'](fd, first, count)
    disk['mark_data_new'](fd, first)
    after = disk['read_at'](fd, 0, 2048 * 512)
    changed = {i for i in range(len(before)) if before[i] != after[i]}
    entry = range(1024 + 4 * 128, 1024 + 5 * 128)
    assert changed <= set(entry) | set(range(512 + 16, 512 + 20)) | set(range(512 + 88, 512 + 92)), 'only entry 5 and the two checksums'
    parts = disk['inspect_disk'](fd)[0]
    assert parts[5] == (first, count) and {k: parts[k] for k in starts} == starts and state(fd, parts, seed) == 'new'
    refused(disk['add_data_partition'], fd, first, count)
    if subprocess.run(['which', 'partx'], capture_output=True).returncode == 0:
        shown = subprocess.run(['partx', '--show', '--noheadings', '-o', 'NR,START,SECTORS,NAME', str(image)], capture_output=True, text=True).stdout
        assert f'{first} {count} surface-data' in ' '.join(shown.split()), shown
    line = disk['storage_arguments'](parts, 1, 'x')
    argument = line.split('surface-data=')[1]

    (work / 'data-channel.h').write_text(channel)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-g', '-O1', '-fsanitize=address,undefined', '-Wall', '-Wno-unused-function',
                    '-Wno-unused-variable', '-I', str(work), '-I', str(ram), str(root / 'tests/data-partition.cpp'), '-o', str(work / 'test')], check=True)
    os.close(fd)
    guard = [(0, first * 512), ((first + count) * 512, 1 << 20)]
    sums = [subprocess.check_output(f'dd if={image} bs=1M skip={at >> 20} count={min(size, 3 << 30) >> 20} status=none | sha256sum', shell=True)
            for at, size in guard]
    subprocess.run([str(work / 'test'), str(image), argument, str(starts[2][0]), str(starts[2][0] + starts[2][1]), str(starts[3][0]),
                    str(work / 'seed.dbr'), seed[1].hex()], check=True, cwd=work)
    assert hashlib.sha256((work / 'identity.bin').read_bytes()).digest() == seed[1], 'tool and kernel agree on the seed'
    assert sums == [subprocess.check_output(f'dd if={image} bs=1M skip={at >> 20} count={min(size, 3 << 30) >> 20} status=none | sha256sum',
                                            shell=True) for at, size in guard], 'nothing outside the partition was written'
    fd = os.open(image, os.O_RDWR)
    assert state(fd, parts, seed) == 'ours' and state(fd, parts, other) == 'other'
    disk['mark_data_new'](fd, first)
    assert state(fd, parts, seed) == 'new'
    os.pwrite(fd, bytes(4096), first * 512)
    assert state(fd, parts, seed) == 'unknown'
    os.close(fd)
    os.truncate(image, 60 * 1000 ** 3)
    fd = os.open(image, os.O_RDWR)
    refused(disk['plan_data'], fd, starts, seed[0])
    os.close(fd)
print('PASS: Data partition made, used, recognised and refused as intended')
