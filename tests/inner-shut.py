#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Writing to the internal disk stays shut until the owner opens it (AGENTS.md, 2026-12-24).

surface_ufs.c writes only through ufs_write, and only inside a run that ufs_allow was given. This test holds the promise that goes with
it: nothing in the tree calls ufs_allow, the driver file has no second way to send data to the drive, and no boot entry names a
switch for it. The day the owner says the internal disk's free space may be written, this test is changed on purpose, in the same
commit that adds the installer.

    python3 tests/inner-shut.py
"""
import re
from pathlib import Path

root = Path(__file__).resolve().parent.parent
package = root / 'package' / 'yoga-usb'
callers = []
for path in sorted(package.glob('*')):
    if path.suffix not in ('.c', '.cpp', '.h') or path.name in ('surface_ufs.c', 'surface_ufs.h'):
        continue
    text = re.sub(r'//.*|/\*.*?\*/', '', path.read_text(errors='replace'), flags=re.S)
    if re.search(r'\bufs_allow\s*\(', text) or re.search(r'\bufs_write\s*\(', text) or re.search(r'\bufs_flush\s*\(', text):
        callers.append(path.name)
assert not callers, f'the internal disk can be written from: {callers}'

driver = re.sub(r'/\*.*?\*/', '', (package / 'surface_ufs.c').read_text(), flags=re.S)
# One place decides that data goes to the drive, and one function reaches it with that.
assert len(re.findall(r'send\(u, [^;]*, 1, \d+\)', driver)) == 1 and driver.count('0x2a') == 1, 'more than one way to write in surface_ufs.c'
body = driver[driver.index('int ufs_write('):driver.index('int ufs_flush(')]
assert 'unit ||' in body and 'block < u->write_first' in body and '(uint64_t)block + count > u->write_end' in body, 'ufs_write lost a check'
assert body.index('UFS_FORBIDDEN') < body.index('send('), 'ufs_write sends before it checks'

for name in ('board.toml', 'boot-menu.toml'):
    text = (root / name).read_text()
    active = '\n'.join(line for line in text.splitlines() if not line.lstrip().startswith('#'))
    assert 'surface-inner' not in active and 'inner:' not in active, f'{name} names a switch for the internal disk'
print('PASS: internal disk writing is shut: no caller of ufs_allow, ufs_write or ufs_flush, one checked write path, no boot switch')
