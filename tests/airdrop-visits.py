#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""AirDrop's visits to its own channels while the network is on another one: scripts/build-surface-wifi.py's change to the Wi-Fi component.

    airdrop-visits.py COMPONENT        (UniXNU/Ath12kWifi at the revision tools/build-local.sh names; its source alone, not prepared)

The change goes in at every place, once; the changed file is the one the build compiles; and by the component's own arithmetic, with
the arrival boot 46 measured (37 to 39 ms on average, 61 at the most), a visit that was over as it began is now long enough for
AirDrop's two needs: 14 ms left to send, and most of a sender's 64 ms slot to listen."""
from pathlib import Path
import re
import sys

device, module = Path(__file__).resolve().parents[1], Path(sys.argv[1]).resolve()
script = (device / 'scripts/build-surface-wifi.py').read_text()
names = {}
exec(script[script.index('def airdrop_visits('):script.index("control = module / 'out/nw_cfg80211_control.c'")], names)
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
print(f'PASS: AirDrop\'s visits: the time to arrive is added (now {mean} ms), a visit every half second while no device is known, {share:.0%} of the network\'s time')
