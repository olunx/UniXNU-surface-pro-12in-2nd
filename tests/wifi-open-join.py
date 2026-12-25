#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""An open network after one with a password: scripts/build-surface-wifi.py's change to the Wi-Fi component, with the component's own test of
that step (its cfg80211 made up, everything between real).

    wifi-open-join.py PREPARED_COMPONENT        (UniXNU/Ath12kWifi after its tools/prepare.sh)

The request the joining program sends then (no cipher, the last network's version) is refused by the component as it is, taken as open after the
change; the component's own test passes with the change, so what it refuses stays refused; and a version with a group cipher or a
key method but no cipher stays refused too."""
import shutil, subprocess, sys, tempfile
from pathlib import Path

device, module = Path(__file__).resolve().parents[1], Path(sys.argv[1]).resolve()
script = (device / 'scripts/build-surface-wifi.py').read_text()
names = {}
exec(script[script.index('def open_join('):script.index("control = module / 'out/nw_cfg80211_control.c'")], names)
source = (module / 'src/nw_cfg80211_control.c').read_text()
own = (module / 'tests/cfg80211_control_test.c').read_text()
place = '  assert(exchange() == NW_CONTROL_OK && assocs == 4 && last_wpa_versions == 0 && last_pairwise == 0 && !bss_refs);\n'
assert own.count(place) == 1 and own.count('#include "../src/nw_cfg80211_control.c"') == 1


def extra(group, akm, expect):
    return ('  { unsigned before = assocs; begin(NW_CONTROL_ASSOCIATE); bss_attributes(); nw_control_put(&request, NW_CONTROL_ATTR_PREVIOUS_BSSID, ap, ETH_ALEN);\n'
            '  nw_control_put_u32(&request, NW_CONTROL_ATTR_PAIRWISE_CIPHER, 0); nw_control_put_u32(&request, NW_CONTROL_ATTR_GROUP_CIPHER, %s);\n'
            '  nw_control_put_u32(&request, NW_CONTROL_ATTR_AKM, %s); nw_control_put_u32(&request, NW_CONTROL_ATTR_WPA_VERSIONS, NL80211_WPA_VERSION_2);\n'
            '  nw_control_put_u32(&request, NW_CONTROL_ATTR_MFP, 0); int got = exchange();\n'
            '  printf("with version 2, group %%x, method %%x and no cipher: %%s\\n", %s, %s, got == NW_CONTROL_OK && assocs == before + 1 && !last_wpa_versions && !last_pairwise ? "open" : "refused");\n'
            '  if (got == NW_CONTROL_OK) assocs = before; }\n') % (group, akm, group, akm)


def run(control, added):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'control.c').write_text(control)
        (work / 'test.c').write_text(own.replace('"../src/nw_cfg80211_control.c"', '"control.c"').replace(place, place + added))
        sources = [work / 'test.c'] + [module / name for name in ('src/nw_net.c', 'src/nw_netdev.c', 'src/nw_cfg80211_os.c', 'src/nw_crc32.c', 'src/nw_control.c',
                   'src/nw_control_wire.c', 'shim/src/lx_rt.c', 'deps/linux/lib/rbtree.c', 'out/cfg80211/util.c')]
        command = [shutil.which('clang'), '-std=gnu11', '-O1', '-g', '-w', '-Wno-incompatible-function-pointer-types', '-DCONFIG_CFG80211=1', '-DCONFIG_MAC80211=1', '-fno-strict-aliasing', '-fwrapv', '-ffunction-sections',
                   '-fdata-sections', '-Wl,--gc-sections' if sys.platform != 'darwin' else '-Wl,-dead_strip', '-include', 'lx_pci.h']
        for folder in ('shim/include', 'include', 'src', 'out/pinned', 'out', 'out/cfg80211'):
            command += ['-I', str(module / folder)]
        built = subprocess.run([*command, *map(str, sources), '-o', str(work / 'test')], capture_output=True, text=True)
        assert built.returncode == 0, built.stderr[-3000:]
        return subprocess.run([str(work / 'test')], capture_output=True, text=True, timeout=30)


three = extra('0', '0', 1) + extra('WLAN_CIPHER_SUITE_CCMP', '0', 0) + extra('0', 'WLAN_AKM_SUITE_PSK', 0)
before, after = run(source, three), run(names['open_join'](source), three)
answers = lambda r: [l.rsplit(' ', 1)[1] for l in r.stdout.splitlines() if l.startswith('with version')]
assert answers(before) == ['refused'] * 3, before.stdout + before.stderr
assert answers(after) == ['open', 'refused', 'refused'] and after.returncode == 0, after.stdout + after.stderr
print('PASS: an open network after one with a password: refused before the change, joined after it; the component\'s own test of the step passes')
