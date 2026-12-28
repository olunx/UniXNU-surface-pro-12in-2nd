#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The machine's own identity: tools/make-identity.py and the kernel's side of it (patches/xnu/surface-own-identity.patch).

    surface-identity.py [UNIXNU_CHECKOUT]

The maker: well-formed values, for the owner alone, never changed once made, no value in what it prints; a file from before the chip
number goes on with the common one until --new-chip is asked for, which keeps the old file; ROM is the address the drivers' own code
makes from the chip number (their loops are taken out of the sources and run). The kernel's two
plain functions are taken out of the patch and run here: which switch lists name "id", and the NVRAM image, which must be byte for
byte the one a V3 packer makes (the layout of IONVRAMV3Handler.cpp, as mccding/Snapdragon8Elite-Hackintosh's tooling/adt/nvv3.py
builds it). With a UniXNU checkout: its device tree generator takes the three properties as they are handed over.
"""
import os
import re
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
    assert len(values['CHIP']) == 16 and identity['chip_id'](values) == '0x' + values['CHIP'] != identity['COMMON_CHIP']
    for value in values.values():
        assert value not in made.stdout + made.stderr
    text = path.read_text()
    kept = run(str(path))
    assert kept.returncode == 0 and 'kept' in kept.stdout and path.read_text() == text          # never changed once made
    assert run('--check', str(path)).returncode == 0 and not any(v in kept.stdout for v in values.values())
    other = identity['make']()
    assert all(other[k] != values[k] for k in values) and identity['make']()['SERIAL'] != other['SERIAL']      # random
    # A file that is not well-formed is refused and left alone; so is a missing one with --check.
    for wrong in (text.replace('CHIP=' + values['CHIP'], 'CHIP=' + other['CHIP']), text.replace('CHIP=' + values['CHIP'], 'CHIP=' + '0' * 16),
                  text.replace('CHIP=', 'CHIP=0x'), text + 'CHIP=' + values['CHIP'] + '\n', text.replace('MLB=', 'MLB=I'), text.replace('SERIAL=', 'SERIEL='), text + 'ROM=020000000000\n',
                  ''.join(l for l in text.splitlines(True) if not l.startswith('ROM')), text.replace('ROM=' + values['ROM'], 'ROM=010203040506')):
        bad = work / 'bad.env'
        bad.write_text(wrong)
        refused = run(str(bad))
        assert refused.returncode and bad.read_text() == wrong and not any(v in refused.stderr + refused.stdout for v in values.values()), refused
    assert run('--check', str(work / 'none.env')).returncode
    # A file from before the chip number: kept as it is, with the number every build had; its own number only when asked for, once.
    before = work / 'before.env'
    old_text = '# made on 2026-12-27\nSERIAL=' + values['SERIAL'] + '\nMLB=' + values['MLB'] + '\nROM=0211223344fe\n'
    before.write_text(old_text)
    os.chmod(before, 0o600)
    said = run(str(before))
    assert said.returncode == 0 and '--new-chip' in said.stdout and before.read_text() == old_text
    assert identity['chip_id'](identity['read'](before)) == identity['COMMON_CHIP'] == '0x1122334455667788'
    renewed = run('--new-chip', str(before))
    now, kept_file = identity['read'](before), work / 'before.env.before-new-chip'
    assert renewed.returncode == 0 and kept_file.read_text() == old_text and not (work / 'before.env.new').exists(), renewed
    assert all(stat.S_IMODE(f.stat().st_mode) == 0o600 for f in (before, kept_file))
    assert now['SERIAL'] == values['SERIAL'] and now['MLB'] == values['MLB'] and now['ROM'] != '0211223344fe' and 'CHIP' in now
    assert not any(v in renewed.stdout + renewed.stderr for v in now.values())
    now_text = before.read_text()
    assert run('--new-chip', str(before)).returncode and before.read_text() == now_text                        # not a second time
    before.write_text(old_text)
    assert run('--new-chip', str(before)).returncode and before.read_text() == old_text                        # the kept file is never overwritten
    assert run('--new-chip', str(work / 'none.env')).returncode and not (work / 'none.env').exists()
    # ROM is en0's address: the two drivers' own loops, on the common number and on made ones.
    ethernet = (root / 'package/yoga-usb/YogaEthernet.cpp').read_text()
    wifi = (root / 'package/yoga-usb/SurfaceWifiStack.cpp').read_text()
    first = re.search(r'    uint64_t h = 0xcbf29ce484222325ull;\n.*?\| 0x02\);\n', ethernet, re.S).group()
    second = re.search(r'        for \(unsigned i = 0; i < 8; \+\+i\) h = \(h \^ \(seed >> 8 \* i & 0xff\)\).*?& 0xff\);\n', wifi, re.S).group()
    assert 'uint64_t seed = 0, h = 0xcbf29ce484222325ull;' in wifi
    (work / 'mac.cpp').write_text('#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\nint main(int, char **argv) {\n'
                                  '    const uint64_t seed = strtoull(argv[1], nullptr, 16);\n    uint8_t m[6];\n    {\n' + first
                                  + '    }\n    char text[40];\n    {\n        uint64_t h = 0xcbf29ce484222325ull;\n' + second
                                  + '    }\n    for (uint8_t b : m) printf("%02x", b);\n    printf(" %s", text);\n}\n')
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra', '-Werror', str(work / 'mac.cpp'), '-o', str(work / 'mac')], check=True)
    for chip in (identity['COMMON_CHIP'][2:], '0000000000000001', values['CHIP'], now['CHIP'], *(identity['make']()['CHIP'] for _ in range(20))):
        want = identity['address'](chip)
        assert subprocess.check_output([str(work / 'mac'), chip], text=True).split() == [want.hex(), 'address=' + want.hex()], chip
    # The packer takes the number from the file and writes only its kind into the manifest, which it prints.
    packer = (root / 'tools/pack-stage1-esp.py').read_text()
    assert "chip_id = identity['chip_id'](values)" in packer and 'unique_chip_id=chip_id,' in packer
    assert packer.count('args.unique_chip_id') == 2 and "'unique_chip_id': 'common' if" in packer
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
print('PASS: own identity: made once for the owner alone and never changed or printed; an older file keeps the common chip number until asked, and ROM is the drivers\' own address; the kernel names the switch exactly and its NVRAM image is the V3 packer\'s, byte for byte')
