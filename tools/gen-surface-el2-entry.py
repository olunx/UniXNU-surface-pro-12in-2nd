#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Assemble patches/armcpu/surface-el2-entry.S and print its instruction words as the C array that
patches/armcpu/surface-el2-secondary.patch carries, or check that the patch carries exactly those words.

    tools/gen-surface-el2-entry.py            # print the array
    tools/gen-surface-el2-entry.py --check    # exit 1 unless the patch holds the same words

Needs clang with an AArch64 target and llvm-objcopy; it is not part of the build (the patch holds the words).
"""
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'patches/armcpu/surface-el2-entry.S'
PATCH = ROOT / 'patches/armcpu/surface-el2-secondary.patch'


def words():
    with tempfile.TemporaryDirectory() as scratch:
        obj, raw = Path(scratch) / 'entry.o', Path(scratch) / 'entry.bin'
        subprocess.run(['clang', '--target=aarch64-none-elf', '-c', str(SOURCE), '-o', str(obj)], check=True)
        subprocess.run(['llvm-objcopy', '-O', 'binary', '--only-section=.text', str(obj), str(raw)], check=True)
        data = raw.read_bytes()
    if not data or len(data) % 4:
        raise SystemExit('the assembled entry is empty or not a whole number of instructions')
    return list(struct.unpack(f'<{len(data) // 4}I', data))


def array(values):
    rows = [', '.join(f'0x{value:08x}' for value in values[i:i + 8]) for i in range(0, len(values), 8)]
    return ',\n'.join('  ' + row for row in rows)


if __name__ == '__main__':
    built = words()
    if sys.argv[1:] == ['--check']:
        body = PATCH.read_text()
        block = re.search(r'kSurfaceEl2Entry\[\][^=]*=\s*\{(.*?)\};', body, re.S)
        held = [int(word, 16) for word in re.findall(r'0x[0-9a-f]{8}', block.group(1))] if block else []
        if held != built:
            raise SystemExit(f'{PATCH.name} holds {len(held)} words, the source assembles to {len(built)} different ones')
        print(f'PASS: {PATCH.name} holds the {len(built)} words of {SOURCE.name}')
    else:
        print(array(built))
