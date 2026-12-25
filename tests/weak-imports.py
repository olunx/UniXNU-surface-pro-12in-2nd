#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Every name the CPU driver declares weak_import has a definition in this build.

    weak-imports.py UNIXNU_CHECKOUT ARMCPU_CHECKOUT      (the framework at its pinned revision; drivers/ArmCpu with this port's patches)

The kernel is linked statically, and that link cannot leave a weak import undefined: it stops there, after everything has compiled.
ArmCpu 13a27d4 added six such names for hooks that the reference board's own kernel patch and package define. This port gives each a
slot in the placeholder file (scripts/build-yoga-stage1-stubs.py) or defines it in a kernel patch; a later revision of the driver that
adds another shows up here, in a second, instead of at the end of the build.
"""
from pathlib import Path
import re
import sys
import tomllib

root, armcpu, device = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(__file__).resolve().parents[1]
source = re.sub(r'//[^\n]*', '', (armcpu / 'ArmCpu.cpp').read_text())
wanted = []
for declaration in re.findall(r'^extern\b[^;{]*?__attribute__\s*\(\(\s*weak_import\s*\)\)\s*;', source, re.M | re.S):
    head = declaration.split('__attribute__')[0]
    pointer = re.search(r'\(\s*\*\s*(\w+)\s*\)', head)            # a variable that holds a function
    name = pointer[1] if pointer else re.findall(r'(\w+)\s*(?:\(|$)', head.strip())[0]
    wanted.append(name)
if not wanted:
    raise SystemExit('FAIL: no weak_import declaration found in ArmCpu.cpp (the driver has several)')

stubs = (device / 'scripts/build-yoga-stage1-stubs.py').read_text().split('STUB_SOURCE = """')[1].split('"""')[0]
stubs = re.sub(r'/\*.*?\*/', '', stubs, flags=re.S)
slots = set(re.findall(r'^\w[\w \t\*]*?\(?\*?(\w+)\)?\(', stubs, re.M)) | set(re.findall(r'^\w[\w \t\*]*?\b(\w+)[ \t]*=', stubs, re.M))

board = tomllib.loads((device / 'board.toml').read_text())
profile = root / 'profiles/os/macos-27.3-26C5035r'
places = {'arch': root / 'profiles/arch/arm64e', 'os': profile, 'device': device}
added = []
for reference in board['kernel']['patch_series']:
    place, _, name = reference.partition(':')
    series = places[place] / name
    for entry in filter(lambda line: line and line[0] != '#', map(str.strip, series.read_text().splitlines())):
        place, _, name = entry.partition(':')
        patch = (places[place] / name if name else series.parent / entry).resolve()
        added += [line[1:] for line in patch.read_text(errors='replace').splitlines() if line.startswith('+') and not line.startswith('+++')]

missing, where = [], {}
for name in wanted:
    if name in slots:
        where[name] = 'placeholder'
        continue
    # A definition at file level in a line a kernel patch adds: not a declaration, a use or a test of the name.
    kernel = [line for line in added if re.match(rf'^[A-Za-z_][^;]*\b{name}\b\s*(\)\s*\([^;]*\)\s*)?(=|\(|;)', line) and 'extern' not in line and
              'weak_import' not in line and not line.rstrip().endswith(');')]
    if kernel:
        where[name] = 'kernel patch'
    else:
        missing.append(name)
if missing:
    raise SystemExit('FAIL: ArmCpu declares weak_import and nothing in this build defines: ' + ', '.join(missing))
print(f'PASS: the CPU driver\'s {len(wanted)} weak imports are defined: ' + ', '.join(f'{name} ({where[name]})' for name in wanted))
