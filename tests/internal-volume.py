#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The loader volume for the internal disk: tools/surface_fat.py's image judged by dosfstools and mtools (long names, folders over several
clusters, empty and large files), the menu that goes into it, and how make-surface-usb-disk.py lays it down on partition 4 where the kernel
(surface_inner.c, inner_image) finds it. Needs fsck.vfat and mtools; without them only the parts that need none are run."""
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import tempfile
import tomllib

root = Path(__file__).resolve().parents[1]
write_volume = runpy.run_path(str(root / 'tools/surface_fat.py'))['write_volume']
disk = runpy.run_path(str(root / 'tools/make-surface-usb-disk.py'))
tools = all(shutil.which(name) for name in ('fsck.vfat', 'mcopy', 'mdir'))

CONFIG = '''version = 1
[boot]
timeout = 8
default = "xnu"
[[entry]]
id = "xnu"
title = "1  Every day"
type = "xnu"
path = "Payloads/kernel.macho"
args = "-v smp=1"
[[entry]]
id = "plain"
title = "4  Way back"
type = "xnu"
path = "Payloads/kernel.macho"
args = "-v smp=1 surface-entry=plain"
[[entry]]
id = "reset"
title = "Restart"
type = "action"
action = "reset"
'''
LINE = ['args = "-v smp=1"', 'args = "-v smp=1 surface-entry=plain"']

with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    big = work / 'big'
    big.write_bytes(os.urandom(5 * 4096 * 1000 + 77))
    files = {'EFI/BOOT/BOOTAA64.EFI': os.urandom(9000), 'EFI/UniXNU/unixnu.toml': b'x = 1\n', 'EFI/UniXNU/Payloads/kernel.macho.trustcache': os.urandom(4096),
             'EFI/UniXNU/Payloads/kernel.macho': big, 'EFI/UniXNU/Payloads/empty': b'', 'EFI/UniXNU/Payloads/kernel.macho.vroot': b'v', 'thirteenchars': b'13',
             **{f'EFI/many/a rather long file name number {n:03d}.data': str(n).encode() for n in range(200)}}
    image = work / 'v.img'
    size = write_volume(image, files)
    assert size == image.stat().st_size and size % (1 << 20) == 0 and size >= 65525 * 4096
    again = work / 'w.img'
    write_volume(again, files)
    assert image.read_bytes() == again.read_bytes()
    if tools:
        shown = subprocess.run(['fsck.vfat', '-n', '-v', str(image)], capture_output=True, text=True)
        assert shown.returncode == 0 and '4096 bytes per logical sector' in shown.stdout and '32 bits' in shown.stdout.replace('FATs, 32 bit entries', '32 bits'), shown.stdout + shown.stderr
        out = work / 'out'
        out.mkdir()
        subprocess.run(['mcopy', '-s', '-i', str(image), '::/EFI', '::/thirteenchars', str(out)], check=True)
        for name, source in files.items():
            assert (out / name).read_bytes() == (source if isinstance(source, bytes) else source.read_bytes()), name
        assert sum(1 for p in out.rglob('*') if p.is_file()) == len(files)
    for wrong in ({'a/../b?': b''}, {'\u4e2d': b''}):
        try:
            write_volume(again, wrong)
        except ValueError:
            continue
        raise AssertionError(wrong)

    menu = tomllib.loads(disk['internal_menu'](CONFIG, LINE))
    assert menu['boot'] == {'timeout': 8, 'quiet': 1000, 'default': 'xnu'}
    assert [e['id'] for e in menu['entry']] == ['xnu', 'plain', 'internalremove', 'reset'] and all(e['args'].endswith(' surface-inner=1') for e in menu['entry'][:2])

    # A bundle with an everyday entry (the menu since 2026-12-27): that one starts from the internal disk without a key, not the entry under test.
    daily = CONFIG.replace('id = "plain"', 'id = "day"').replace('surface-entry=plain', 'surface-entry=day')
    menu = tomllib.loads(disk['internal_menu'](daily, [line.replace('surface-entry=plain', 'surface-entry=day') for line in LINE]))
    assert menu['boot'] == {'timeout': 8, 'quiet': 1000, 'default': 'day'} and [e['id'] for e in menu['entry']] == ['xnu', 'day', 'internalremove', 'reset']
    assert menu['entry'][1]['args'] == '-v smp=1 surface-entry=day surface-inner=1'
    # The real menu of this repository, as the packing makes it, is not built here; its lines' lengths are tests/boot-args.py's matter, and an
    # entry of 1023 characters less the USB disk's own arguments has room for the sixteen of " surface-inner=1".
    try:
        disk['internal_menu'](daily, ['args = "' + 'a' * 1008 + '"'])
    except SystemExit:
        pass
    except Exception as refused:
        assert 'too long' in str(refused), refused
    else:
        raise AssertionError('1008 characters and the switch are 1024')

    bundle = work / 'bundle'
    for name in ('esp/EFI/BOOT/BOOTAA64.EFI', 'esp/EFI/UniXNU/Payloads/kernel.macho', 'esp/EFI/UniXNU/unixnu.toml'):
        (bundle / name).parent.mkdir(parents=True, exist_ok=True)
        (bundle / name).write_bytes(name.encode() * 1000)
    names = {str(p.relative_to(bundle)): '' for p in bundle.rglob('*') if p.is_file()}
    volume = work / 'internal.img'
    disk['internal_volume'](bundle, names, CONFIG, LINE, {'build': {'revision': 'abc'}}, volume)
    if tools:
        text = subprocess.check_output(['mtype', '-i', str(volume), '::/EFI/UniXNU/unixnu.toml'], text=True)
        assert text == disk['internal_menu'](CONFIG, LINE)
        assert b'abc' in subprocess.check_output(['mtype', '-i', str(volume), '::/EFI/UniXNU/internal.id'])

    target = work / 'disk.img'
    target.touch()
    os.truncate(target, 8 << 30)
    fd = os.open(target, os.O_RDWR)
    parts = {4: (4096, disk['JOURNAL_SECTORS'])}
    size = disk['write_internal'](fd, parts, volume)
    at = 4096 * 512 + (2 << 30)
    (work / 'head').write_bytes(os.pread(fd, 4096, at))
    assert os.pread(fd, size, at + 4096) == volume.read_bytes() and not any(os.pread(fd, 1 << 20, at - (1 << 20)))
    (work / 'm.c').write_text('#include "surface_inner.h"\n#include <stdio.h>\nint main(int c, char **v) { unsigned char b[4096]; uint32_t n, s; FILE *f = fopen(v[1], "rb"); '
                              'if (c < 2 || fread(b, 1, 4096, f) != 4096 || inner_image(b, &n, &s)) return 1; printf("%u %u", n, s); return 0; }\n')
    subprocess.run([os.environ.get('CC', 'cc'), '-I', str(root / 'package/yoga-usb'), str(work / 'm.c'), str(root / 'package/yoga-usb/surface_inner.c'), '-o', str(work / 'm')], check=True)
    blocks, crc = map(int, subprocess.check_output([str(work / 'm'), str(work / 'head')], text=True).split())
    import binascii
    assert blocks * 4096 == size and crc == binascii.crc32(volume.read_bytes())
    small = {4: (4096, ((2 << 30) + size) // 512)}
    try:
        disk['write_internal'](fd, small, volume)
    except disk['Refused']:
        pass
    else:
        raise AssertionError('written past the partition')
    os.close(fd)
print('PASS: the internal disk\'s loader volume: ' + ('FAT32 with 4096-byte sectors, checked and read back by other tools' if tools else 'made (no dosfstools and mtools here to judge it)') + ', its menu, and laid down where the kernel finds it')
