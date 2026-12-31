#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Bluetooth for macOS: the chip must serve before the serial device stops waiting for it.

macOS's service asks for power once, about 11 s into the start (BlueTool reads kern.qbt_power_on), and the component's serial
device (package/qbt/qbt_tty.c, unchanged) waits 30 s for the answer. From build 9366261 to e594385 the chip served 31 s after a
start that came 12 s in, 2 to 3 s too late, and macOS had no Bluetooth (the owner: AirDrop asks to switch Bluetooth on, again and
again). Held here: the request waits in this port's own code while the chip starts (no 30 s there), the chip starts 3 s into the
thread and not 10, and the serial device's own waits are as the component has them."""
import re
from pathlib import Path

root = Path(__file__).resolve().parents[1]
text = (root / 'package/yoga-usb/SurfaceInput.cpp').read_text()
ops = text[text.index('static const qbt_transport_ops ops = {'):]
ops = ops[:ops.index('}};')]
wait = 'for (unsigned waited = 0; gBluetoothState >= 0 && gBluetoothState < 2 && waited < 90000u; waited += 50u) IOSleep(50);'
assert wait in ops and ops.index(wait) < ops.index('if (gBluetoothState < 0) return 6;') < ops.index('__atomic_store_n(&gServe.power')
# 2 is set as the chip serves, after the serial device has its answer; nothing else sets a positive value while it starts.
serve = text[text.index('int bluetoothServe()'):text.index('int bluetoothStart()')]
assert serve.index('qbt_transport_power_result(true, 0, "WCN7850", 115200);') < serve.index('gBluetoothState = 2;')
assert re.findall(r'gBluetoothState = ([^;]+);', text) == ['2', 'failed ? failed : 1']
thread = text[text.index('void bluetoothThread('):text.index('void begin(')]
assert 'IOSleep(serve ? 3000 : 20000);' in thread and 'IOSleep(2200)' not in text[text.index('int bluetoothStart()'):text.index('void bluetoothThread(')]
tty = (root / 'package/qbt/qbt_tty.c').read_text()
assert tty.count('struct timespec timeout={30,0};') == 3 and 'error=bt_ops.power(bt_ops.context,true);' in tty
print('PASS: Bluetooth for macOS: a request while the chip starts waits for it, and the chip starts 3 s into its thread')
