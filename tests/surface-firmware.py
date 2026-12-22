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
print('PASS: firmware image packed, found, and refused when damaged')
