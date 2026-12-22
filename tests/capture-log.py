#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/capture-surface-log.py against a stand-in serial line (a pseudo-terminal): every byte arrives in the file, a second connection gets a file of its own."""
import os
from pathlib import Path
import pty
import subprocess
import sys
import tempfile
import threading
import time

tool = Path(__file__).resolve().parents[1] / 'tools/capture-surface-log.py'
with tempfile.TemporaryDirectory() as temp:
    names = []
    for run in range(2):
        master, slave = pty.openpty()
        data = bytes(range(256)) * 300 + f'run {run}\n'.encode()

        def feed():
            time.sleep(0.5)
            for at in range(0, len(data), 1000):
                os.write(master, data[at:at + 1000])
                time.sleep(0.002)

        threading.Thread(target=feed, daemon=True).start()
        subprocess.run([sys.executable, str(tool), '--to', temp, '--port', os.ttyname(slave), '--once', '1.5'], check=True, stdout=subprocess.DEVNULL, timeout=60)
        name = (Path(temp) / 'latest.txt').read_text().strip()
        assert (Path(temp) / name).read_bytes() == data, (name, len((Path(temp) / name).read_bytes()), len(data))
        names.append(name)
        os.close(master), os.close(slave)
    assert names[0] != names[1] and len(list(Path(temp).glob('surface-live-*.log'))) == 2
print('PASS: capture tool: all bytes unchanged, one file a connection')
