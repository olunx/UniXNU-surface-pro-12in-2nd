#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The firmware image as tools/fetch-wireless-fw.py packs it, read by the kernel's package/yoga-usb/surface_firmware_list.cpp, whole and damaged."""
import importlib.util
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('fw', root / 'tools/fetch-wireless-fw.py')
fw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fw)
MAIN = r'''
#include "SurfaceFirmware.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb"); std::vector<uint8_t> d(1 << 24); d.resize(fread(d.data(), 1, d.size(), f));
    for (int n = 2; n < argc; ++n) { SurfaceFirmwareEntry e{}; int r = surface_firmware_find(d.data(), argv[n], &e);
        if (!r) r = size_t(e.block) * 4096 + e.bytes <= d.size() && surface_firmware_sum(0, d.data() + e.block * 4096ul, e.bytes) == e.sum ? 0 : -5;
        printf("%d:%u ", r, e.bytes); } }
'''
with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    (work / 'main.cpp').write_text(MAIN)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-g', '-fsanitize=address,undefined', '-I', str(root / 'package/yoga-usb'), str(work / 'main.cpp'),
                    str(root / 'package/yoga-usb/surface_firmware_list.cpp'), '-o', str(work / 'main')], check=True)
    files = [('amss.bin', os.urandom(70001)), ('m3.bin', os.urandom(4096)), ('x' * 47, b'1')]
    image = bytearray(fw.pack(files))

    def ask(*names):
        (work / 'image').write_bytes(image)
        return subprocess.check_output([str(work / 'main'), str(work / 'image'), *names], text=True).split()

    assert ask('amss.bin', 'm3.bin', 'x' * 47) == ['0:70001', '0:4096', '0:1']
    assert ask('amss', 'amss.bin2', 'x' * 48, '') == ['-4:0'] * 4
    image[2 * 4096] ^= 1
    assert ask('amss.bin', 'm3.bin') == ['-5:70001', '0:4096']
    image[30] ^= 1
    assert ask('m3.bin') == ['-3:0']
    image[0] = 0
    assert ask('m3.bin') == ['-3:0']

# Round 82: the Wi-Fi card's board data from the owner's export of the Windows drivers.
import contextlib
import io
with tempfile.TemporaryDirectory() as temp:
    drivers = Path(temp)

    def package(name, inf, files, encoding='latin-1'):
        (drivers / name).mkdir()
        (drivers / name / 'driver.INF').write_bytes(inf.encode(encoding))
        for file, data in files.items():
            (drivers / name / file).write_bytes(data)

    def look():
        said = io.StringIO()
        with contextlib.redirect_stdout(said):
            data = fw.surface_board_data(drivers)
        return data, said.getvalue()

    elf = lambda letter, size=20000: b'\x7fELF' + letter * (size - 4)
    assert look() == (None, '') and fw.surface_board_data(None) is None and fw.surface_board_data(drivers / 'none') is None
    package('other.inf_arm64_1', 'DriverVer = 01/01/2030,1.0\n%x% = d, PCI\\VEN_17CB&DEV_1103\n', {'bdwlan.elf': elf(b'A')})          # another card
    package('variants.inf_arm64_2', 'DriverVer = 01/01/2030,1.0\nPCI\\ven_17cb&dev_1107&SUBSYS_00AC1414\n', {'bdwlan.e01': elf(b'D'), 'BDWLAN.b02': elf(b'D')})
    data, said = look()                                         # the card's package, without the file for board 255: nothing taken, and said
    assert data is None and 'variants.inf_arm64_2 names the card and holds BDWLAN.b02, bdwlan.e01: no bdwlan.elf' in said
    package('generic.inf_arm64_3', 'DriverVer = 06/30/2026,2.0\nPCI\\VEN_17CB&DEV_1107\n', {'bdwlan.elf': elf(b'B')})
    data, said = look()
    assert data == elf(b'B') and 'without the machine\'s subsystem named, driver of 2026-06-30' in said and 'not for passing on' in said
    package('surface.inf_arm64_4', 'DriverVer = 03/01/2025,1.0\nPCI\\VEN_17CB&DEV_1107&SUBSYS_00AC1414&REV_01\n', {'BdWlan.ELF': elf(b'C', 90000)}, 'utf-16')
    data, said = look()                                         # the package that names this machine goes first, though it is older
    assert data == elf(b'C', 90000) and '90000 bytes from surface.inf_arm64_4 (the machine\'s subsystem named, driver of 2025-03-01)' in said
    package('surface.inf_arm64_5', 'DriverVer = 09/15/2026,1.1\nPCI\\VEN_17CB&DEV_1107&SUBSYS_00AC1414\n', {'bdwlan.elf': b'MZ' + bytes(50000)})
    data, said = look()                                         # the newest for this machine is not board data: nothing taken, not the next best either
    assert data is None and 'surface.inf_arm64_5/bdwlan.elf is not board data as expected (50002 bytes)' in said
print('PASS: firmware image packed, found, and refused when damaged; this machine\'s Wi-Fi board data chosen from exported driver packages')
