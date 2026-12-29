#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/make-surface-usb-disk.py --move on two sparse images: the disk with the older system is made anew and gets what is saved on the other,
which stays as it was byte for byte; and what has to be refused before anything is written. No disk of this machine is touched."""
import binascii
import hashlib
import importlib.util
import os
from pathlib import Path
import random
import struct
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('maker', root / 'tools/make-surface-usb-disk.py')
maker = importlib.util.module_from_spec(spec)
spec.loader.exec_module(maker)
LOGICAL, PAGES = 64 << 30, (64 << 30) // 4096
random.seed(1)


def header(digests):
    data = bytearray(4096)
    struct.pack_into('<8sIIQ', data, 0, b'SHNGROOT', 1, 3, 16 << 20)
    for n, (name, digest) in enumerate(digests):
        struct.pack_into('<32sQQII32s40x', data, 24 + 128 * n, name.encode(), 0, 0, 512, 1, bytes.fromhex(digest))
    data[-32:] = hashlib.sha256(data[:-32]).digest()
    return bytes(data)


NOW = [(name, digest) for name, _, digest in maker.WINDOWS]
OLD = [(name, hashlib.sha256(name.encode()).hexdigest()) for name, _ in NOW]


def make(path, size, system, seed=None, pages=()):
    path.touch()
    os.truncate(path, size)
    fd = os.open(path, os.O_RDWR)
    starts = maker.write_gpt(fd, (16 << 20) // 512)
    os.pwrite(fd, header(system), starts[2][0] * 512)
    maker.prepare_logs(fd, starts, True)
    os.pwrite(fd, b'sensors!' * 512, starts[4][0] * 512 + maker.SENSORS_OFFSET)
    if seed:
        place = maker.plan_data(fd, starts, LOGICAL)
        maker.add_data_partition(fd, *place)
        base, blocks, bits = place[0] * 512, (PAGES + 32767) // 32768, bytearray((PAGES + 32767) // 32768 * 4096)
        for page in pages:
            bits[page >> 3] |= 1 << (page & 7)
            os.pwrite(fd, hashlib.sha256(b'%d' % page).digest() * 128, base + (1 + blocks + page) * 4096)
        os.pwrite(fd, bits, base + 4096)
        head = bytearray(4096)
        struct.pack_into('<8sIIQ32sI', head, 0, b'SHNGDATA', 1, 64, PAGES, seed, 7)
        struct.pack_into('<I', head, 60, binascii.crc32(head[:60]) & 0xffffffff)
        os.pwrite(fd, head, base)
    os.close(fd)


def holes(path):
    """The digest of an image's written parts and their places (the images are hundreds of gigabytes of nothing)."""
    digest, at, end = hashlib.sha256(), 0, path.stat().st_size
    with open(path, 'rb') as file:
        while at < end:
            try:
                at = os.lseek(file.fileno(), at, os.SEEK_DATA)
            except OSError:
                break
            stop = os.lseek(file.fileno(), at, os.SEEK_HOLE)
            while at < stop:
                block = os.pread(file.fileno(), min(1 << 20, stop - at), at)
                if any(block):
                    digest.update(struct.pack('<Q', at) + block)
                at += len(block)
    return digest.hexdigest()


with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    seed, disks, asked, commands = (LOGICAL, os.urandom(32)), {}, [], []
    pages = sorted({0, 1, 2047, 2048, 2049, 32767, 32768, PAGES - 1} | {random.randrange(PAGES) for _ in range(300)} | set(range(900000, 905000)))
    bundle = work / 'bundle'
    bundle.mkdir()
    (work / 'x.ipsw').touch()

    class Said(Exception):
        pass

    def answer(prompt):
        asked.append(prompt)
        return prompt.split('"')[1]
    maker.input = answer
    maker.sys = type('S', (), {'platform': 'linux', 'argv': sys.argv, 'exit': staticmethod(lambda n: (_ for _ in ()).throw(Said(n)))})
    maker.os.geteuid = lambda: 0
    lines = []
    maker.say = lines.append
    maker.disk_info = lambda name: {'MediaName': name, 'TotalSize': disks[name].stat().st_size, 'BusProtocol': 'USB'}
    maker.check_disk = lambda name: (name.replace('/dev/', ''), maker.disk_info(name.replace('/dev/', '')))
    maker.open_disk = lambda name, write: os.open(disks[name], os.O_RDWR if write else os.O_RDONLY)

    def run(*command, check=True, capture=False):
        commands.append(command)
        return type('R', (), {'stdout': maker.plistlib.dumps({'WholeDisks': list(disks)})})
    maker.run = run
    maker.prepare_images = lambda *_: []
    maker.root_layout = lambda _: ([], header(NOW), 16 << 20)
    maker.write_root = lambda fd, base, placed, head, total: maker.write_at(fd, base, head)
    maker.open_bundle = lambda *_: bundle
    maker.check_bundle = lambda _: ({'sha256': {}, 'boot_logs': True}, [], '', '')
    maker.seed_identity = lambda _: seed
    maker.format_esp = lambda name: None
    maker.mount_esp = lambda name: work
    installed = []
    maker.install_esp = lambda *a: installed.append(a[4])

    def move(*extra):
        lines.clear(), asked.clear(), commands.clear(), installed.clear()
        sys.argv = ['x', '--move', '--ipsw', str(work / 'x.ipsw'), '--bundle', str(bundle), *extra]
        maker.sys.platform = 'darwin'
        real, maker.media_sectors = maker.media_sectors, lambda fd: os.fstat(fd).st_size // 512
        try:
            maker.main()
            return True
        except Said:
            return False
        finally:
            maker.media_sectors, maker.sys.platform = real, 'linux'

    disks['disk7'] = work / 't7.img'
    disks['disk5'] = work / 'd500.img'
    make(disks['disk7'], 1000 * 1000 ** 3, NOW, seed[1], pages)
    make(disks['disk5'], 500 * 1000 ** 3, OLD, os.urandom(32), range(4000, 9000))
    was = holes(disks['disk7'])
    assert move() and asked == ['Type "ERASE disk5" to continue: '], lines
    assert holes(disks['disk7']) == was and not any('disk7' in ' '.join(c) and 'eject' not in c and 'unmountDisk' not in c for c in commands)
    fd = os.open(disks['disk5'], os.O_RDONLY)
    starts = maker.inspect_disk(fd)[0]
    maker.check_system(maker.read_at(fd, starts[2][0] * 512, 4096))
    assert maker.data_state(fd, starts, seed) == 'ours' and f'surface-data={starts[5][0]},{starts[5][1]}' in installed[0]
    base, blocks = starts[5][0] * 512, (PAGES + 32767) // 32768
    bits = os.pread(fd, blocks * 4096, base + 4096)
    assert [n for n in range(len(bits) * 8) if bits[n >> 3] and bits[n >> 3] >> (n & 7) & 1] == pages
    assert all(os.pread(fd, 4096, base + (1 + blocks + page) * 4096) == hashlib.sha256(b'%d' % page).digest() * 128 for page in pages)
    assert os.pread(fd, 8, starts[4][0] * 512 + maker.SENSORS_OFFSET) == b'sensors!'
    os.close(fd)

    # Refused, and nothing written: two disks with the present system; none with an older one; a disk that is too small; Data of another account.
    now = {name: holes(path) for name, path in disks.items()}

    def refused(words, *extra):
        assert not move(*extra) and any(words in line for line in lines) and not asked and all(holes(p) == now[n] for n, p in disks.items()), lines
    refused('exactly one attached disk with this version')
    keep = disks.pop('disk5')
    refused('exactly one attached disk of this port with an older system')
    disks['disk5'] = work / 'small.img'
    make(disks['disk5'], 60 * 1000 ** 3, OLD)
    now['disk5'] = holes(disks['disk5'])
    refused('this layout needs')
    disks['disk5'] = keep
    now['disk5'] = holes(keep)
    seed = (LOGICAL, os.urandom(32))
    refused('does not belong to the first-install volume', '--disk', 'disk5')
    seed = (LOGICAL, os.pread(os.open(disks['disk7'], os.O_RDONLY), 32, maker.read_gpt(os.open(disks['disk7'], os.O_RDONLY))[5][0] * 512 + 24))
    # A wrong answer to the question changes nothing; a first try that stopped half way is taken up again by naming the disk.
    maker.input = lambda prompt: 'yes'
    assert not move('--disk', 'disk5') and {n: holes(p) for n, p in disks.items()} == now
    maker.input = answer
    fd = os.open(disks['disk5'], os.O_RDWR)
    os.pwrite(fd, bytes(4096), maker.read_gpt(fd)[2][0] * 512)
    os.close(fd)
    assert move('--disk', 'disk5') and asked == ['Type "ERASE disk5" to continue: '] and holes(disks['disk7']) == was
print('PASS: an older disk made anew with what is saved on the present one, which is only read; five cases refused')
