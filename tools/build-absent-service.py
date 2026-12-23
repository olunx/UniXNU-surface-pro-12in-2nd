#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The stand-in for system services that cannot run on this board, into the bundle: UniXNU's own scripts/absent-service.

The pinned framework's kernel refuses to start three programs (macos-droidvm-k27-parity.patch, deny-exec: mobileactivationd, which
wants the Secure Enclave's identity; cryptexd, which wants grafted cryptex volumes; and wifip2pd, the Wi-Fi peer-to-peer daemon).
When /private/var/ngpu/bin/unixnu-absentd exists, the kernel runs that program in their place: it takes the service's names and
closes every connection, so whoever asks the service gets "connection invalid" at once. The framework's own runtime builder puts
that program into its bundle (scripts/build-boot-runtime.py); this port's bundle is built another way and never had it.

Without it (boot 57 of 2026-12-23, build 5c743e6): 'Service could not initialize: posix_spawn(/usr/libexec/wifip2pd), error 0x1 -
Operation not permitted', ten times in two minutes, the same for cryptexd, and each start again after ten seconds; airportd's
question to the peer-to-peer daemon at its start (-[WiFiP2PAWDLStateMonitor copyActiveServiceUniqueIdentifiers], boots 46 and 48)
then waits for ever, on the queue every scan and join goes through. That is why macOS never asked the Wi-Fi driver for anything.

Output: <out>/bin/unixnu-absentd, the layout of tools/build-surface-gpu-addon-ci.py --extra (it goes to /private/var/ngpu/bin and
its code hash into the owner's trust cache with the bundle's other programs). If it cannot be built the directory stays empty,
the build goes on and those services are refused as before.
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    if len(sys.argv) != 3:
        raise SystemExit('usage: build-absent-service.py <UniXNU checkout> <output directory>')
    builder = Path(sys.argv[1]) / 'scripts/absent-service/build.py'
    out = Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as work:
        try:
            done = subprocess.run([sys.executable, str(builder), work, 'macos27'], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            print(done.stdout, end='')
            built = Path(work) / 'bin/unixnu-absentd'
            ok = done.returncode == 0 and built.is_file() and built.stat().st_size > 0
        except OSError as error:
            print(f'absent service: {error}')
            ok = False
        if not ok:
            print('WARNING: the stand-in for services that cannot run here was NOT built (the words above say why). The build goes on;\n'
                  '         Wi-Fi will not find networks without it. Tell Claude.')
            return
        (out / 'bin').mkdir(exist_ok=True)
        shutil.copyfile(built, out / 'bin/unixnu-absentd')
        (out / 'bin/unixnu-absentd').chmod(0o755)
    print(f'Stand-in for services that cannot run here: {out / "bin/unixnu-absentd"}')


if __name__ == '__main__':
    main()
