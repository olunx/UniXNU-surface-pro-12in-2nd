#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""AirDrop's visits to its own channels while the network is on another one: scripts/build-surface-wifi.py's change to the Wi-Fi component.

    airdrop-visits.py COMPONENT        (UniXNU/Ath12kWifi at the revision tools/build-local.sh names; its source alone, not prepared)

The change goes in at every place, once; the changed file is the one the build compiles; and by the component's own arithmetic, with
the arrival boot 46 measured (37 to 39 ms on average, 61 at the most), a visit that was over as it began is now long enough for
AirDrop's two needs: 14 ms left to send, and most of a sender's 64 ms slot to listen.
And the rule for a device near by (surface_awdl_near), compiled and run over made-up minutes: AirDrop's channel comes up beside the network's when one is
heard, stays ten seconds after it was heard last, a minute at the most, and rests then."""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

device, module = Path(__file__).resolve().parents[1], Path(sys.argv[1]).resolve()
script = (device / 'scripts/build-surface-wifi.py').read_text()
names = {}
exec(script[script.index('AIRDROP_NEAR = '):script.index("control = module / 'out/nw_cfg80211_control.c'")], names)
source = (module / 'src/nw_awdl_bridge.c').read_text()
changed = names['airdrop_visits'](source)
assert changed != source and changed.count('g_awdl_arrive_ms') == 4
assert "if name == 'src/nw_awdl_bridge.c':\n        src = airdrop" in script and "airdrop.write_text(airdrop_visits(" in script
try:
    names['airdrop_visits'](changed)
except SystemExit:
    pass
else:
    raise AssertionError('a file changed already was taken for the component\'s own')
number = {name: int(value) for name, value in re.findall(r'#define (NW_AWDL_\w+)\s+(\d+)u', source)}
# A visit is cut at the time asked for, counted from the asking: the component's own words.
assert 'uint64_t req_end = rt->hw_roc_req_ms + (uint64_t)rt->hw_roc_req_dwell_ms;' in source
left = lambda asked, arrival: max(0, asked - arrival)
send = number['NW_AWDL_TX_MIN_REMAIN_MS']
assert send == 14 and number['NW_AWDL_STA_QUIET_ROC_GAP_MS'] == 960
for arrival in (37, 39):
    assert left(number['NW_AWDL_MIN_ROC_DWELL'], arrival) < send                                    # as it was: nothing can be sent, nothing heard
mean = 40
for arrival in (37, 39, 61, 38, 37, 39):
    assert left(number['NW_AWDL_IDLE_DISCOVERY_DWELL'] + mean, arrival) >= send + 20                 # now, the slowest one of that boot too
    mean = (mean * 3 + min(arrival, 80) + 3) // 4
assert 37 <= mean <= 48
# What the network gives up for it, nothing being sent over AirDrop and no device known: about a sixth of its time, and far less when it is busy (untouched).
share = (number['NW_AWDL_IDLE_DISCOVERY_DWELL'] + mean) / (number['NW_AWDL_IDLE_DISCOVERY_DWELL'] + mean + 480)
assert 0.12 < share < 0.19 and 'peer_count == 0u ? 480u : NW_AWDL_STA_QUIET_ROC_GAP_MS' in changed
assert changed[changed.index('if (coex->bulk_throughput)'):changed.index('if (coex->sta_active && !discovery_boost)')] == source[source.index('if (coex->bulk_throughput)'):source.index('if (coex->sta_active && !discovery_boost)')]
assert 'g_awdl_dp_mode = 4u;' in changed and changed.count('surface_awdl_near(') == 2 and changed.count('if (near_told != 0)') == 1
# The lock is let go before anything is logged, and the rule is asked with it held, as every use of the neighbours is.
body = changed[changed.index('  if (dp_mode == 4u && coex.connected) {\n    lx_shared_spin_lock'):changed.index('  bool hwdp_coex_ok = ')]
assert body.index('spin_lock') < body.index('surface_awdl_near(') < body.index('spin_unlock') < body.index('lx_log')
# The build gives every global name of the component a prefix but the ones it keeps: what this port's own files use must be among those
# (the first build with the switch stopped at the kernel's link, 2026-12-28).
kept = set(re.findall(r"'_(\w+)'", script[script.index('keep = {'):script.index('objs = [o for _, o, _ in jobs]')]))
used = {'surface_awdl_near_way'} | set(re.findall(r'^extern "C" [^;(]*?\b(nw_\w+)\(', (device / 'package/yoga-usb/SurfaceWifiStack.cpp').read_text(), re.M))
assert used <= kept, used - kept
compiler = shutil.which('clang') or shutil.which('cc')
rule = '''#include <stdbool.h>
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
''' + names['AIRDROP_NEAR'] + '''
int main(void) {
  uint64_t hold = 0;
  unsigned begun = 0, ended = 0;
  /* Nobody near: nothing, for five minutes. */
  for (uint64_t t = 1000; t < 300000; t += 8) { assert(surface_awdl_near(t, false, true, &hold) == 0); assert(hold == 0); }
  /* One frame, the device known for five seconds after it (the component's own time): up at once, down ten seconds after those. */
  for (uint64_t t = 300000; t < 330000; t += 8) {
    const int told = surface_awdl_near(t, t < 305000, true, &hold);
    if (told > 0) { begun++; assert(t == 300000); }
    if (told < 0) { ended++; assert(t > 314900 && t < 315100); }
  }
  assert(begun == 1 && ended == 1);
  /* Somebody's telephone, there all the time for ten minutes: never longer than 70 s at a stretch, and at rest for at least 40 s after each. */
  uint64_t from = 0, longest = 0, least = ~0ull, last = 0;
  for (uint64_t t = 400000; t < 1000000; t += 8) {
    const int told = surface_awdl_near(t, true, true, &hold);
    if (told > 0) { from = t; if (last && t - last < least) least = t - last; }
    if (told < 0) { last = t; if (t - from > longest) longest = t - from; }
  }
  assert(longest > 60000 && longest < 71000 && least >= 40000 && least < 50000);
  /* AirDrop off: never. The switch at 0: never. At 2: always while AirDrop is on, with nobody near. */
  hold = 0;
  for (uint64_t t = 2000000; t < 2100000; t += 8) { (void)surface_awdl_near(t, true, false, &hold); assert(hold == 0); }
  surface_awdl_near_way = 0;
  for (uint64_t t = 2100000; t < 2200000; t += 8) { (void)surface_awdl_near(t, true, true, &hold); assert(hold == 0); }
  surface_awdl_near_way = 2;
  for (uint64_t t = 2200000; t < 2500000; t += 8) { (void)surface_awdl_near(t, false, true, &hold); assert(t < hold); }
  assert(surface_awdl_own_channel(5745) && surface_awdl_own_channel(2437) && surface_awdl_own_channel(5220) && !surface_awdl_own_channel(5260) && !surface_awdl_own_channel(0));
  return 0;
}
'''
with tempfile.TemporaryDirectory() as folder:
    file = Path(folder) / 'near.c'
    file.write_text(rule)
    subprocess.run([compiler, '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(file), '-o', str(file.with_suffix(''))], check=True)
    subprocess.run([str(file.with_suffix(''))], check=True)
    # The whole changed file, when the component is prepared (tools/prepare.sh): compiled as its own test does.
    if (module / 'out/cfg80211').is_dir():
        changed_file = Path(folder) / 'nw_awdl_bridge.c'
        changed_file.write_text(changed)
        subprocess.run([compiler, '-c', '-std=gnu11', '-O1', '-Wall', '-Wno-incompatible-pointer-types', '-Wno-pointer-sign', '-Wno-macro-redefined', '-Wno-unused', '-Werror=implicit-function-declaration',
                        '-Werror=return-type', '-DCONFIG_CFG80211=1', '-DCONFIG_MAC80211=1', '-include', 'lx_pci.h', *(f'-I{module / d}' for d in ('shim/include', 'include', 'src', 'out/pinned', 'out', 'out/cfg80211')),
                        str(changed_file), '-o', str(Path(folder) / 'nw_awdl_bridge.o')], check=True)
    # The radio driver's side (Linux's mac.c with the component's own interface in it): every change goes in once, and the file still compiles.
    driver = module / 'out/ath12k-src/mac.c'
    if driver.is_file():
        copy = Path(folder) / 'out/ath12k-src/mac.c'
        copy.parent.mkdir(parents=True)
        shutil.copyfile(driver, copy)
        apply = script[script.index('def change(name'):script.index('# Data frames in a command instead')] + script[script.index("change('ath12k-src/mac.c',"):script.index('# Round 90: an open')]
        for _ in range(2):                                      # twice: a tree prepared before has them already
            exec(apply, {'module': Path(folder)})
        text = copy.read_text()
        stop = text[text.rindex('static void ath12k_mac_stop('):text.rindex('void ath12k_mac_op_stop(')]
        assert stop.count('ath12k_awdl_dp_teardown_locked(ar);') == 1 and stop.index('ath12k_awdl_dp_teardown_locked(ar);') < stop.index('pdevs_active')
        assert text.count('ath12k_awdl_dp_beside_station(ar);') == 1 and text.count('sarg.bcn_intval = beside ? 100 : 1000;') == 1
        source = module / 'out/ath12k-src'
        subprocess.run([compiler, '-fsyntax-only', '-std=gnu11', '-w', '-Werror=implicit-function-declaration', '-DCONFIG_ATH12K_DEBUG', '-include', 'lx_pci.h',
                        *(f'-I{module / d}' for d in ('shim/include', 'include', 'out/pinned')), f'-I{source}', f'-I{source / "wifi7"}', str(copy)], check=True)
print(f'PASS: AirDrop\'s visits: the time to arrive is added (now {mean} ms), a visit every half second while no device is known, {share:.0%} of the network\'s time; a device near by has its channel beside the network\'s, at most a minute at a time')
