#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Apply every kernel patch of this board, in the build's order, to a scratch clone of the kernel source.

    kernel-patches.py UNIXNU_CHECKOUT XNU_CHECKOUT      (both at the revisions of feeds.toml and the system profile)
"""
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib

root, xnu, device = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(__file__).resolve().parents[1]
board = tomllib.loads((device / 'board.toml').read_text())
profile = root / 'profiles/os/macos-27.3-26C5035r'
places = {'arch': root / 'profiles/arch/arm64e', 'os': profile, 'device': device}
revision = tomllib.loads((profile / 'profile.toml').read_text())['os']['xnu_revision']
selected = []
for reference in board['kernel']['patch_series']:
    place, _, name = reference.partition(':')
    series = places[place] / name
    for entry in filter(lambda line: line and line[0] != '#', map(str.strip, series.read_text().splitlines())):
        place, _, name = entry.partition(':')
        selected.append((places[place] / name if name else series.parent / entry).resolve())
with tempfile.TemporaryDirectory() as work:
    subprocess.run(['git', 'clone', '-q', '--shared', '--no-checkout', str(xnu), work], check=True)
    subprocess.run(['git', '-C', work, 'checkout', '-q', '--detach', revision], check=True)
    for path in selected:
        if subprocess.run(['git', '-C', work, 'apply', str(path)]).returncode:
            raise SystemExit(f'FAIL: {path.name}')
    # A name the placeholder file gives the kernel (scripts/build-yoga-stage1-stubs.py) must not also be defined by the patched kernel: the link
    # then stops on a duplicate symbol, after everything has compiled (the owner's build of 2026-12-22, arm64_platform_sleep_hook).
    import re
    stubs = (device / 'scripts/build-yoga-stage1-stubs.py').read_text().split('STUB_SOURCE = """')[1].split('"""')[0]
    stubs = re.sub(r'/\*.*?\*/', '', stubs, flags=re.S)
    names = re.findall(r'^\w[\w \t\*]*?\(?\*?(\w+)\)?\(', stubs, re.M)
    names += [name for name in re.findall(r'^\w[\w \t\*]*?\b(\w+)[ \t]*=', stubs, re.M) if name not in names]   # plain variables
    for name in names:
        found = subprocess.run(['git', '-C', work, 'grep', '-n', '-E', rf'^[A-Za-z_].*\b{name}\b', '--', '*.c', '*.cpp'], stdout=subprocess.PIPE, text=True).stdout
        twice = [line for line in found.splitlines() if 'extern' not in line.split(':', 2)[2]]
        if twice:
            raise SystemExit(f'FAIL: {name} is defined by the placeholder file and by the kernel: {twice[0]}')
        # Nor by this port's own kernel code (package/), which is linked into the same kernel.
        ours = subprocess.run(['grep', '-rnE', rf'^[A-Za-z_].*\b{name}\b[ \t]*(=|\()', str(device / 'package'), '--include=*.c', '--include=*.cpp'],
                              stdout=subprocess.PIPE, text=True).stdout
        ours = [line for line in ours.splitlines() if 'extern' not in line.split(':', 2)[2]]
        if ours:
            raise SystemExit(f'FAIL: {name} is defined by the placeholder file and by this port: {ours[0]}')
print(f'PASS: {len(selected)} kernel patches apply in order; the placeholder file defines {", ".join(names) or "nothing"} alone')
