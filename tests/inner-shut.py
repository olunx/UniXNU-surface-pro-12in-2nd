#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Writing to the internal disk stays shut until the owner opens it (AGENTS.md, 2026-12-24).

surface_ufs.c writes only through ufs_write and flushes only through ufs_flush, and only inside a run that ufs_allow was given. The
installer and the start from the internal disk are written (the owner, 2026-12-24: begin with them), and all of it stands behind one gate, SURFACE_INNER_WRITES
in SurfaceInner.h. This test holds the promise: the gate is 0 and nothing in the build sets it, the one call of ufs_allow is compiled
only with the gate at 1, its places come from surface_inner.c, no boot entry starts from the internal disk or registers a loader on it, and the
driver has one checked way to write. The day the owner says the internal disk's free space may be written, the gate and this test are changed on
purpose, in one commit of their own.

    python3 tests/inner-shut.py
"""
import re
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parent.parent
package = root / 'package' / 'yoga-usb'
MAY_WRITE = {'SurfaceInner.cpp', 'YogaUsbTransport.cpp'}    # through the driver, which refuses what the gate has not opened


def plain(path):
    return re.sub(r'//.*|/\*.*?\*/', '', path.read_text(errors='replace'), flags=re.S) if path.suffix != '.cpp' else \
        re.sub(r'/\*.*?\*/', '', re.sub(r'//[^\n]*', '', path.read_text(errors='replace')), flags=re.S)


opens, writes = [], set()
for path in sorted(package.rglob('*')):
    if path.suffix not in ('.c', '.cpp', '.h') or path.name in ('surface_ufs.c', 'surface_ufs.h'):
        continue
    text = plain(path)
    opens += [path.name] * len(re.findall(r'\bufs_allow\b', text)) + [path.name] * len(re.findall(r'\bwrite_(?:first|end)\s*=[^=]', text))
    if re.search(r'\bufs_(?:write|flush)\s*\(', text):
        writes.add(path.name)
assert opens == ['SurfaceInner.cpp'], f'ufs_allow is named in: {opens}'
assert writes == MAY_WRITE, f'the internal disk is written from: {writes}'

header = (package / 'SurfaceInner.h').read_text()
assert re.findall(r'^\s*#\s*define\s+SURFACE_INNER_WRITES\s+(\S+)', header, re.M) == ['0'], 'the gate is not shut'
tracked = subprocess.check_output(['git', '-C', str(root), 'ls-files', '-co', '--exclude-standard'], text=True).splitlines()
for name in tracked:
    path = root / name
    if name.startswith('tests/') or not path.is_file() or path.suffix not in ('.py', '.sh', '.yml', '.toml', '.c', '.cpp', '.h', '.patch'):
        continue
    text = path.read_text(errors='replace')
    assert not re.search(r'-D\s*SURFACE_INNER_WRITES|define\s+SURFACE_INNER_WRITES\s+[^0\s]', text), f'{name} opens the gate'

# As the compiler sees it with the gate as it is.
gate = (package / 'SurfaceInner.cpp').read_text()
body = gate[gate.index('bool surface_inner_gate('):gate.index('inner_io surface_inner_io(')]
opened, shut = body[body.index('#if SURFACE_INNER_WRITES'):].split('#else')
assert 'ufs_allow(' in opened and 'ufs_allow' not in shut and 'return false;' in shut and 'ufs_allow' not in body[:body.index('#if SURFACE_INNER_WRITES')]
assert 'place->' in body and 'PE_parse' not in gate, 'the places come from the partition table alone'
install = (package / 'SurfaceInstall.cpp').read_text()
assert 'const bool writes = what == kInstall || what == kUpdate || what == kAnew;' in install and 'if (writes && !SURFACE_INNER_WRITES)' in install

driver = re.sub(r'/\*.*?\*/', '', (package / 'surface_ufs.c').read_text(), flags=re.S)
# One place decides that data goes to the drive, and one function reaches it with that.
# (2026-12-31: send has one argument more, for reads into memory of the caller's; the calls are four, one of them sends data to the drive, and
# the reads' memory is never what is written: send refuses the two together.)
calls = re.findall(r'send\(u, [^;]*?, (\d), \d+, (\d)\)', driver)
assert sorted(calls) == [('0', '0'), ('0', '0'), ('0', '1'), ('1', '0')] and driver.count('0x2a') == 1, f'more than one way to write in surface_ufs.c: {calls}'
assert 'if (far && (to_drive || !u->far || !bytes || u->far_address & 4095u)) return UFS_NO_ROOM;' in driver
far = driver[driver.index('int ufs_read_far('):]
assert '{0x28,' in far and 'send(u, unit, command, 10, bytes, 0, 2000000, 1)' in far and 'ufs_allow' not in far and '0x2a' not in far
body = driver[driver.index('int ufs_write('):driver.index('int ufs_flush(')]
assert 'unit ||' in body and 'block < u->write_first' in body and '(uint64_t)block + count > u->write_end' in body, 'ufs_write lost a check'
assert body.index('UFS_FORBIDDEN') < body.index('send('), 'ufs_write sends before it checks'

for name in ('board.toml', 'boot-menu.toml'):
    text = (root / name).read_text()
    active = '\n'.join(line for line in text.splitlines() if not line.lstrip().startswith('#'))
    assert 'surface-inner' not in active and 'inner' not in active, f'{name} names something of the internal disk'
print('PASS: internal disk writing is shut: the gate is 0, the one ufs_allow is behind it, one checked write path, nothing in the boot menu')
