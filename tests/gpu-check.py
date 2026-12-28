#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The check of the GPU's drawing. tools/build-gpu-check.py with a made-up compiler: the program is in the output twice, signed for
4 KiB pages, only when it compiled and came out right on the building Mac; otherwise the output is empty, with a warning, and the build
goes on. The job (tools/build-wifi-log.py): nothing without metal:1, and with it each round's lines with the round's name, the switches of
that round given to the program, and a program that dies named with its signal. Every shader the program asks for is in its source."""
import importlib.util, os, re, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]


def build(compiles=True, right=True):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'xcrun').write_text('#!/bin/sh\n[ %d = 1 ] || { echo "error: made up"; exit 1; }\nfor a in "$@"; do [ "$prev" = -o ] && out=$a; prev=$a; done\n'
                                    'printf \'#!/bin/sh\\necho "$1: checked"\\nexit %d\\n\' > "$out"\n' % (compiles, 0 if right else 1))
        (work / 'codesign').write_text('#!/bin/sh\necho "$*" >> "%s"\n' % (work / 'signed'))
        for name in ('xcrun', 'codesign'):
            (work / name).chmod(0o755)
        done = subprocess.run([sys.executable, str(root / 'tools/build-gpu-check.py'), str(work / 'out')], capture_output=True, text=True,
                              env=dict(os.environ, PATH=str(work) + os.pathsep + os.environ['PATH']))
        assert done.returncode == 0, done.stderr
        files = sorted(p.relative_to(work / 'out').as_posix() for p in (work / 'out').rglob('*') if p.is_file())
        return files, done.stdout, (work / 'signed').read_text() if (work / 'signed').exists() else ''


files, words, signed = build()
assert files == ['bin/surface-gpu-check', 'gpu-check/bin/WindowServer'] and '-q: checked' in words and signed.count('--pagesize 4096') == 2, (files, words, signed)
for case in ({'compiles': False}, {'right': False}):
    files, words, signed = build(**case)
    assert files == [] and 'WARNING' in words and not signed, (case, files, words)

spec = importlib.util.spec_from_file_location('wifi_log', root / 'tools/build-wifi-log.py')
job = importlib.util.module_from_spec(spec)
spec.loader.exec_module(job)


def run(bootargs, there=True):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        for name in ('bin', 'gpu-check/bin'):
            (work / name).mkdir(parents=True)
        program = '#!/bin/sh\necho "$1 fast=$NATIVE_METAL_DISABLE_FAST_SYNC apart=$NM_V2_COHERENT_CLIENT_IOSURFACE"\n[ -z "$NM_AIR_FORCE_SAFE_DELAY" ] || kill -9 $$\n'
        for name in ('bin/surface-gpu-check', 'gpu-check/bin/WindowServer') if there else ():
            (work / name).write_text(program)
            (work / name).chmod(0o755)
        (work / 'sysctl').write_text(f'#!/bin/sh\necho "{bootargs}"\n')
        (work / 'sysctl').chmod(0o755)
        script = job.CHECKS.replace('/private/var/ngpu/', f'{work}/').replace('/usr/sbin/sysctl', f'{work}/sysctl').replace('/bin/sleep', 'true').replace('/dev/console', f'{work}/console')
        script = script.replace(f'> {work}/console', f'>> {work}/console')
        done = subprocess.run(['sh', '-c', script], capture_output=True, text=True)
        assert done.returncode == 0, done.stderr
        return (work / 'console').read_text().splitlines() if (work / 'console').exists() else []


assert run('surface-on=day') == [] and run('surface-on=day,metal:1', there=False) == ['Surface GPU check: the program is not in this bundle']
said = run('surface-on=day,metal:1')
assert said[0] == 'Surface GPU check usual:  fast= apart=' and said[1].startswith('Surface GPU check server: -q'), said
assert 'Surface GPU check apart: -q fast= apart=0' in said and 'Surface GPU check flush: -q fast=1 apart=' in said and 'Surface GPU check compiler: ended by signal 9' in said, said
assert 'CHECKS' in (root / 'tools/build-wifi-log.py').read_text().split('SCRIPT = (')[1]

source = (root / 'package/gpu-check/main.m').read_text()
asked = set(re.findall(r'@"((?:v|f|k)_\w+)"', source))
given = set(re.findall(r'(?:vertex|fragment|kernel) \w+ (\w+)\(', source))
assert asked == given, asked ^ given
checks = re.findall(r'\{"([\w-]+)", (\w+)\}', source)
assert len(checks) >= 30 and len({name for name, _ in checks}) == len(checks) and all(f'static void {function}(const char *' in source for _, function in checks)
local = (root / 'tools/build-local.sh').read_text()
assert local.index('tools/build-gpu-check.py') < local.index('--extra "$RUNNER_TEMP/gpu-check"')
print(f'GPU check: {len(checks)} checks; built and left out as it should be, and the job\'s rounds ({", ".join(r[0] for r in job.CHECK_ROUNDS)}) passed')
