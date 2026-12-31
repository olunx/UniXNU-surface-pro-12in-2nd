#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""AirDrop's interface is UniXNU-sheng's WifiAwdl.cpp, compiled unchanged into this port's kernel: does everything it needs exist here?

    airdrop-wiring.py <UniXNU-sheng checkout>       (the pinned revision the build uses)

The kernel is linked statically, at the very end of a build of an hour; a name that file needs and nobody defines stops it there.
This looks, in a second: every function of the reference board's package it calls is defined in a file this port builds (upstream's
ShengEthernet.cpp, or this port's SurfaceWifiStack.cpp), every function of the Wi-Fi component it calls is among the names the
component's build keeps visible (scripts/build-surface-wifi.py), it defines no class (so it needs no place in the late-class list),
the build compiles and links it, the Wi-Fi stack starts it after the network side, and the menu has awdl=1 in the start under test and in the everyday entry."""
from pathlib import Path
import re
import sys
import tomllib

sheng = Path(sys.argv[1]).resolve() / 'package'
root = Path(__file__).resolve().parents[1]
source = re.sub(r'//[^\n]*', '', (sheng / 'WifiAwdl.cpp').read_text())
core = re.sub(r'//[^\n]*', '', (sheng / 'WifiAwdlCore.h').read_text())
assert 'OSDefineMetaClass' not in source and 'OSDeclareDefaultStructors' not in source, 'WifiAwdl.cpp defines a class now: it needs the late-class treatment'

stack = (root / 'package/yoga-usb/SurfaceWifiStack.cpp').read_text()
ours = {'ShengEthernet.cpp': re.sub(r'//[^\n]*', '', (sheng / 'ShengEthernet.cpp').read_text()), 'SurfaceWifiStack.cpp': re.sub(r'//[^\n]*', '', stack)}
package_names = sorted(set(re.findall(r'\b((?:sheng|native)_\w+)\s*\(', source)) - set(re.findall(r'^(?:static\s+)?[\w \*]+?\b(sheng_awdl_\w+)\s*\([^;{]*\)\s*\{', core + source, re.M)))
defined_here = set(re.findall(r'extern "C"\s+[\w \*]+?\b(sheng_wifi_awdl_\w+)\s*\([^;{]*\)\s*\{', source))
missing = []
for name in package_names:
    if name in defined_here or name.startswith('sheng_awdl_'):
        continue
    if not any(re.search(rf'\b{name}\s*\([^;{{]*\)\s*(?:__attribute__\(\([^)]*\)\)\s*)?\{{', text) for text in ours.values()):
        missing.append(name)
assert not missing, f'WifiAwdl.cpp calls what no file of this build defines: {missing}'

kept = set(re.findall(r"'_(nw_\w+)'", (root / 'scripts/build-surface-wifi.py').read_text()))
component = sorted(set(re.findall(r'\b(nw_(?:wifi|awdl)_\w+)\s*\(', source + core)))
hidden = [name for name in component if name not in kept]
assert not hidden, f'the Wi-Fi component\'s build does not keep these visible: {hidden}'
assert len(component) >= 8 and 'sheng_ethernet_awdl_attach' in package_names

build = (root / 'scripts/build-yoga-display.py').read_text()
assert "compile_cpp(wifi_ref / 'WifiAwdl.cpp', eth_out / 'WifiAwdl.o'" in build and "eth_out / 'WifiAwdl.o', eth_out / 'SurfaceWifiStack.o'" in build
start = stack.index('sheng_wifi_net_start(now.mac);')
assert 0 < stack.index('sheng_wifi_awdl_start(now.mac);', start) - start < 80, 'the Wi-Fi stack does not start AirDrop right after the network side'
assert not re.search(r'^extern "C" void sheng_wifi_awdl_radio_power\(int\) \{\}', stack, re.M), 'the empty stand-in is still there: two definitions'

# No device address in the log: each of the file's log lines that prints one begins with words this port's filter tells without it.
with_address = re.findall(r'awdlLog\(\d+,\s*"([^"]*%02x:%02x[^"]*)"', source)
assert len(with_address) == 2 and all(any(line.startswith(w) and f'has(line, "{w}")' in stack for w in ('wifi-awdl: node ', 'wifi-awdl: started awdl0'))
                                     for line in with_address), with_address
args = tomllib.loads((root / 'board.toml').read_text())['payload']['kernel_args']
menu = tomllib.loads((root / 'boot-menu.toml').read_text())
# Since 2026-12-29 the everyday entry has AirDrop too (it leaves awdl=1 in). The entry for native Metal, which took it out for want of room, is gone.
assert 'awdl=1' in args and [('awdl' in v['remove']) for v in menu['variant']] == [False] and not any(a.startswith('awdl') for v in menu['variant'] for a in v.get('add', []))
# 2026-12-31: the peer-to-peer service is kept waiting for the card where the reference refuses a connection before the card is there
# (the copy the build makes; the reference's own file is not changed): the place is there once, the copy calls this port's function
# before it, and that function waits for that one program alone, 45 s at the most, and says how it went.
refusal = '        if (!(isAwdl ? gAwdlKernelRequest : gWifiKernelRequest)) return kIOReturnNotReady;\n'
assert (sheng / 'ShengEthernet.cpp').read_text().count(refusal) == 1 and ("wifi_eth_refusal = '" + refusal.replace('\n', '\\n') + "'") in build
assert "surface_wifi_wait_for_card();\\n' + wifi_eth_refusal" in build and 'extern "C" void surface_wifi_wait_for_card(void);' in build
wait = stack[stack.index('extern "C" void surface_wifi_wait_for_card(void)\n{'):]
wait = wait[:wait.index('\n}\n')]
assert 'if (strcmp(who, "wifip2pd")) return;' in wait and 'waited < 45000u' in wait and 'surfaceSwitch("p2pwait", 1)' in wait and 'surface_wifi_p2p = surface_wifi_up ? 1 : -1;' in wait
assert 'surface_wifi_up = 1;' in stack and 'int surface_wifi_p2p;' in (root / 'package/yoga-usb/surface_optim_ctl.c').read_text()
patch = (root / 'patches/xnu/surface-own-identity.patch').read_text()
assert '"sharingd,rapportd,wifip2pd"' in patch and 'PE_parse_boot_argn("awdl"' in patch
print(f'PASS: AirDrop wiring: {len(package_names)} package functions and {len(component)} component functions found, no class, built and started, awdl=1 under test and every day')
