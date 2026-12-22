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
print(f'PASS: {len(selected)} kernel patches apply in order')
