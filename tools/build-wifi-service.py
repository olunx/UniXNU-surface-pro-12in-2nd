#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the Wi-Fi password service for the add-on archive: wpa_supplicant 2.12 (w1.fi, BSD) with the native backend of the pinned UniXNU/Ath12kWifi
checkout, signed ad hoc, its empty configuration and its launchd job. After UniXNU-sheng's scripts/build-wifi-userspace.py (BSD-2-Clause-Patent).
Networks and passwords come from macOS through the kernel's control socket; no name and no password is in any of these files.

    build-wifi-service.py COMPONENT OUTPUT_DIRECTORY
"""
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys

component, out = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
shutil.rmtree(out, ignore_errors=True)
for name in ('bin', 'etc/wifi', 'Library/LaunchDaemons'):
    (out / name).mkdir(parents=True)
subprocess.run(['bash', str(component / 'tools/fetch-sources.sh')], check=True)
subprocess.run([sys.executable, str(component / 'tools/build-supplicant.py'), '--target', 'macos'], check=True)
binary = out / 'bin/unixnu-wpa_supplicant'
shutil.copy2(component / 'out/wpa-macos/bin/wpa_supplicant', binary)
binary.chmod(0o755)
subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', '4096', '--identifier', 'org.unixnu.wifi.supplicant', str(binary)], check=True)
subprocess.run(['codesign', '--verify', '--strict', str(binary)], check=True)
(out / 'etc/wifi/wpa_supplicant.conf').write_text('# Networks arrive from the native Wi-Fi control channel.\nap_scan=1\n')
# The kernel writes add-on names under Library/ to the data volume's /Library (macos-gpu-bundles.patch of the system profile).
# It ends when the kernel has no Wi-Fi driver running (other menu entries, or before the radio is up) and is tried again every ten seconds.
(out / 'Library/LaunchDaemons/org.unixnu.wifi.supplicant.plist').write_bytes(plistlib.dumps({
    'Label': 'org.unixnu.wifi.supplicant',
    'ProgramArguments': ['/private/var/ngpu/bin/unixnu-wpa_supplicant', '-Dsheng', '-ien0', '-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf', '-q', '-s'],
    'RunAtLoad': True, 'KeepAlive': True, 'ThrottleInterval': 10, 'UserName': 'root', 'Umask': 0o77, 'ProcessType': 'Interactive'}))
print(f'Wi-Fi password service: {out}')
