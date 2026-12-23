#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""tools/build-log-export.py: the script it writes runs as shell with the system's log, sysctl, uptime and date stood in for by made-up
ones. What reaches the file: this port's drivers' lines and no others, oldest first as the log gives them, addresses and names masked,
the switches of the boot arguments and nothing else of them; a number of hours that is not one is refused; a log without the lines
says so and points to the old way."""
import gzip, os, stat, subprocess, sys, tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
LOG = """Timestamp               Ty Process[PID:TID]
2026-12-23 20:01:00.100 Df kernel[0:1a2] Surface 5G: connected, the interface is up
2026-12-23 20:01:01.000 Df kernel[0:1a2] (AppleSomething) unrelated line from another driver, peer 12:34:56:78:9a:bc
2026-12-23 20:01:02.000 Df kernel[0:1a3] Yoga FB: macOS chose size 2 of 5: it draws at 2928x1952 for the panel's 2196x1464
2026-12-23 20:01:03.000 Df kernel[0:1a3] wifi-net: scan request: scan type 1, ssid length 7, ssid=HomeNet, 3 networks held
2026-12-23 20:01:04.000 Df kernel[0:1a4] Surface Wi-Fi stack: station at aa:bb:cc:dd:ee:ff router 192.168.1.1 networkName=CafeGuest
2026-12-23 20:01:05.000 Df kernel[0:1a4] Surface sleep: woken by cover after 12 s; phase 0, reason 1, looks 540, cores that would not go off 0 (0), light 1
2026-12-23 20:01:06.000 Df kernel[0:1a4] Sandbox: Surface was mentioned here without being a driver's line
2026-12-23 20:01:07.000 Df kernel[0:1a5] Surface audio: sound: start 1: playing after 31 ms, from sample time 113280
"""


def run(script, hours=None, log=LOG):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        (work / 'home/Desktop').mkdir(parents=True)
        (work / 'log.txt').write_text(log)
        tools = {'log': '[ "$1" = show ] && [ "$2" = --last ] || exit 9; echo "$3" > "%s"; cat "%s"' % (work / 'asked', work / 'log.txt'),
                 'sysctl': 'echo "-v keepsyms=1 surface-on=wifi:4,bt:2,5g:3,audio:8 secret-arg=7 platform-sleep=1 surface-sbin=1"',
                 'uptime': 'echo "20:05  up 12 mins, 2 users, load averages: 1.20 1.10 0.90"', 'date': 'echo 20261223-200500'}
        for name, body in tools.items():
            (work / name).write_text('#!/bin/sh\n' + body + '\n')
            (work / name).chmod(stat.S_IRWXU)
        for name in ('grep', 'sed', 'cut', 'tr', 'gzip'):
            (work / name).symlink_to(subprocess.run(['sh', '-c', 'command -v ' + name], capture_output=True, text=True, check=True).stdout.strip())
        here = script.replace('/usr/sbin/', str(work) + '/').replace('/usr/bin/', str(work) + '/').replace('/bin/date', str(work / 'date'))
        (work / 'surface-log').write_text(here)
        done = subprocess.run(['sh', str(work / 'surface-log')] + ([hours] if hours is not None else []), capture_output=True, text=True,
                              env={'PATH': os.environ['PATH'], 'HOME': str(work / 'home')})
        files = sorted((work / 'home/Desktop').iterdir())
        text = gzip.decompress(files[0].read_bytes()).decode() if files else ''
        asked = (work / 'asked').read_text().strip() if (work / 'asked').exists() else ''
        return done, [f.name for f in files], text, asked


with tempfile.TemporaryDirectory() as work:
    subprocess.run([sys.executable, str(root / 'tools/build-log-export.py'), work], check=True, capture_output=True)
    path = Path(work) / 'bin/surface-log'
    script = path.read_text()
    assert stat.S_IMODE(path.stat().st_mode) == 0o755
assert subprocess.run(['sh', '-n', '-c', script]).returncode == 0
for word in ('codesign', 'plutil', 'sudo', 'curl', 'nvram', 'rm '):
    assert word not in script, word

done, files, text, asked = run(script)
assert done.returncode == 0 and files == ['surface-log-20261223-200500.txt.gz'] and asked == '2h', (done.stdout, done.stderr, files, asked)
lines = text.splitlines()
assert lines[0].startswith('surface-log: last 2 h') and lines[1] == 'up: 12 mins', lines[:2]
assert lines[2].rstrip() == 'switches: surface-on=wifi:4,bt:2,5g:3,audio:8 platform-sleep=1 surface-sbin=1' and 'secret-arg' not in text and 'keepsyms' not in text
body = lines[3:]
assert len(body) == 6 and 'Surface 5G: connected' in body[0] and 'Yoga FB: macOS chose size 2' in body[1] and 'Surface audio: sound: start 1' in body[5], body
assert 'ssid <name>' in body[2] and 'station at <mac> router <ip> networkName=<name>' in body[3]
for secret in ('HomeNet', 'CafeGuest', 'aa:bb', '12:34', '192.168', 'unrelated', 'Sandbox'):
    assert secret not in text, secret
assert '6 lines written to' in done.stdout and 'Give that file to Claude' in done.stdout
done, files, text, asked = run(script, '12')
assert asked == '12h' and lines[3:] == text.splitlines()[3:]
for bad in ('0', '25', 'two', '3h', '-1'):
    done, files, text, asked = run(script, bad)
    assert done.returncode == 1 and not files and 'usage:' in done.stdout and not asked, (bad, done.stdout)
done, files, text, asked = run(script, log='Timestamp Ty Process\n2026-12-23 20:01:01.000 Df kernel[0:1] nothing of ours\n')
assert done.returncode == 0 and len(files) == 1 and 'Only 0 lines' in done.stdout and 'the old way' in done.stdout
print('PASS: log export on the Surface: this port\'s lines alone, masked, with the switches; the hours checked; an empty log points to the old way')
