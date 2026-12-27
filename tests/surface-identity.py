#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The machine's own identity: tools/make-identity.py and the kernel's side of it (patches/xnu/surface-own-identity.patch).

    surface-identity.py [UNIXNU_CHECKOUT]

The maker: three well-formed values, for the owner alone, never changed once made, no value in what it prints. The kernel's two
plain functions are taken out of the patch and run here: which switch lists name "id", and the NVRAM image, which must be byte for
byte the one a V3 packer makes (the layout of IONVRAMV3Handler.cpp, as mccding/Snapdragon8Elite-Hackintosh's tooling/adt/nvv3.py
builds it). With a UniXNU checkout: its device tree generator takes the three properties as they are handed over.
"""
import os
import runpy
import stat
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib
from pathlib import Path

root = Path(__file__).resolve().parents[1]
tool = root / 'tools/make-identity.py'
identity = runpy.run_path(str(tool))


def bank(board, rom, size=0x10000, system=0x4000):
    out = bytearray(b'\xff' * size)
    struct.pack_into('<IIIBBBBII', out, 0, 0x4E565633, size, 1, 0, 0, 1, 0, system, size - system)
    at = 24
    for name, value in ((b'MLB\0', board), (b'ROM\0', rom)):
        struct.pack_into('<HBBIII16sI', out, at, 0x55AA, 0x7F, 0, 0, len(name), len(value),
                         uuid.UUID('4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14').bytes, zlib.crc32(value) & 0xffffffff)
        out[at + 36:at + 36 + len(name) + len(value)] = name + value
        at += 36 + len(name) + len(value)
    return bytes(out)


with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    path = work / 'private/identity.env'
    run = lambda *a: subprocess.run([sys.executable, str(tool), *a], capture_output=True, text=True)
    made = run(str(path))
    assert made.returncode == 0 and 'made' in made.stdout, made
    assert stat.S_IMODE(path.stat().st_mode) == 0o600
    values = identity['read'](path)
    assert len(values['SERIAL']) == 10 and len(values['MLB']) == 17 and len(values['ROM']) == 12
    rom = bytes.fromhex(values['ROM'])
    assert rom[0] & 2 and not rom[0] & 1
    for value in values.values():
        assert value not in made.stdout + made.stderr
    text = path.read_text()
    kept = run(str(path))
    assert kept.returncode == 0 and 'kept' in kept.stdout and path.read_text() == text          # never changed once made
    assert run('--check', str(path)).returncode == 0 and not any(v in kept.stdout for v in values.values())
    other = identity['make']()
    assert other != values and identity['make']()['SERIAL'] != other['SERIAL']                  # random
    # A file that is not well-formed is refused and left alone; so is a missing one with --check.
    for wrong in (text.replace('MLB=', 'MLB=I'), text.replace('SERIAL=', 'SERIEL='), text + 'ROM=020000000000\n',
                  ''.join(l for l in text.splitlines(True) if not l.startswith('ROM')), text.replace('ROM=' + values['ROM'], 'ROM=010203040506')):
        bad = work / 'bad.env'
        bad.write_text(wrong)
        refused = run(str(bad))
        assert refused.returncode and bad.read_text() == wrong and not any(v in refused.stderr + refused.stdout for v in values.values()), refused
    assert run('--check', str(work / 'none.env')).returncode
    own = identity['properties'](values)
    assert sorted(own) == ['surface-mlb-serial-number', 'surface-rom', 'surface-serial-number'] and all(len(k) <= 31 for k in own)
    assert [len(bytes.fromhex(own[k])) for k in sorted(own)] == [18, 6, 32]
    assert bytes.fromhex(own['surface-serial-number']).rstrip(b'\0') == values['SERIAL'].encode()
    if len(sys.argv) > 1:
        sys.path.insert(0, str(Path(sys.argv[1]) / 'scripts'))
        from unixnu import devicetree
        typed = dict(devicetree.typed_properties({'bytes': own}))
        assert typed['surface-mlb-serial-number'] == values['MLB'].encode() + b'\0' and typed['surface-rom'] == rom
        blob = devicetree.node('device-tree', list(typed.items()))
        assert values['SERIAL'].encode() in blob and b'surface-serial-number' in blob and b'\0serial-number' not in blob

    # The kernel's side: the two plain functions of the patch, as they are.
    patch = (root / 'patches/xnu/surface-own-identity.patch').read_text()
    assert 'surface-own-identity.patch' in (root / 'patches/xnu/series').read_text().split()
    added = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith('+') and not line.startswith('+++'))
    functions = added[added.index('static bool\nsurfaceIdentityNamed'):added.index('static void\nsurfaceOwnIdentity')]
    whole = added[added.index('static void\nsurfaceOwnIdentity'):]
    # Nothing is done without the switch, the values are read under this port's names only, and no value reaches the log.
    assert whole.index('if (!wanted) {\n\t\treturn;') < whole.index('getProperty("surface-serial-number")') < whole.index('setProperty(')
    assert '+\tsurfaceOwnIdentity(this);\n \tcreateNVRAM();' in patch and '%s' not in whole
    (work / 'k.cpp').write_text('#include <cstdint>\n#include <cstdio>\n#include <cstring>\n#include <zlib.h>\n'
                                + functions + r'''
int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "named")) { printf("%d\n", surfaceIdentityNamed(argv[2]) ? 1 : 0); return 0; }
    static uint8_t out[0x10000];
    const uint32_t size = uint32_t(strtoul(argv[1], nullptr, 0));
    const uint32_t count = surfaceIdentityBank(out, size, (const uint8_t *)argv[2], uint32_t(strlen(argv[2])), (const uint8_t *)"\x02\x11\x22\x33\x44\x55", argc > 3 ? 0 : 6);
    fprintf(stderr, "%u\n", count);
    fwrite(out, 1, size, stdout);
    return 0;
}
''')
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra', '-Werror', '-include', 'cstdlib', str(work / 'k.cpp'), '-lz', '-o', str(work / 'k')], check=True)
    named = lambda text: subprocess.check_output([str(work / 'k'), 'named', text], text=True).strip() == '1'
    assert all(named(t) for t in ('id', 'id:1', 'wifi:4,5g:3,audio:9,camera,5gx,loc,id', 'id,wifi:4', 'wifi:4,id:1,loc'))
    assert not any(named(t) for t in ('', 'wifi:4,5g:3,audio:9', 'id:0', 'id:2', 'idx', 'xid', 'wifi:4,hid', 'id:10', 'i,d', 'ID'))
    done = subprocess.run([str(work / 'k'), '0x10000', 'ABCDEFGHJKMNPQRST'], capture_output=True)
    assert done.stderr.strip() == b'2' and done.stdout == bank(b'ABCDEFGHJKMNPQRST', b'\x02\x11\x22\x33\x44\x55')
    assert done.stdout[:4] == b'3VVN' and done.stdout[24:26] == b'\xaa\x55' and set(done.stdout[24 + 36 + 4 + 17 + 36 + 4 + 6:]) == {0xff}
    # Too small a room: nothing is called an image. Without the second value: one, and the caller then takes none.
    assert subprocess.run([str(work / 'k'), '0x2000', 'ABCDEFGHJKMNPQRST'], capture_output=True).stderr.strip() == b'0'
    assert subprocess.run([str(work / 'k'), '0x10000', 'ABCDEFGHJKMNPQRST', 'none'], capture_output=True).stderr.strip() == b'1'
print('PASS: own identity: made once for the owner alone and never changed or printed; the kernel names the switch exactly and its NVRAM image is the V3 packer\'s, byte for byte')
