#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fetch SHA-pinned Adreno firmware from upstream linux-firmware and emit a temporary C header
for the EL1 bring-up build. Proprietary firmware blobs are never committed to the device repository.

Surface Pro 12-inch 2nd Edition: only the Adreno X2 (gen80100) image is embedded. The X1-85 (gen70500)
symbols that the inherited X1E code refers to are emitted empty: this board has no X1-85, those paths
cannot run here, and the prelinked kernel text has no room for both sets (run 50642845467 was
0x19e60 bytes short in __PRELINK_TEXT with all three images).
"""
import hashlib
import os
from pathlib import Path
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

COMMIT = '15fadb6da305801f74233d07602d174e58c4a611'
SOURCES = [
    f'https://raw.githubusercontent.com/endlessm/linux-firmware/{COMMIT}/',
    'https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/',
]

# Symbols kept for the inherited X1E sources, with length 0.
EMPTY = ('kYogaGen70500GmuFw', 'kYogaGen70500SqeFw')

X1E_FIRMWARE = (
    (
        'qcom/gen70500_gmu.bin',
        'kYogaGen70500GmuFw',
        81312,
        '5dfba247d548cabcb892ffa716e8dc82a345fd54b5dbae46ba523230e7ae37dd',
        '87873f7bdfbc56f2c996ac791a45757b395173d4',
    ),
    (
        'qcom/gen70500_sqe.fw',
        'kYogaGen70500SqeFw',
        77332,
        '05ae89e6dea62268cec3f4abb5d7d6db2c95270ff105fd056f77262e39d2e527',
        '465e45269e08fc67278d393dad46d9561057b65a',
    ),
)

FIRMWARE = (
    # Surface Pro 12-inch 2nd Edition: Adreno X2 family (A8xx GEN2), the GMU image mainline loads for
    # chip ids 0x44070001 and 0x44060000.
    (
        'qcom/gen80100_gmu.bin',
        'kSurfaceGen80100GmuFw',
        117596,
        'dae725872a751eccb73aa563dc2d4aeee3ddcc53805a900783787c329cab4d20',
        '7f8947a8d618d17bd5748cafd40b2f1ba923afe4',
    ),
)


def download(rel_path):
    token = os.environ.get('GITHUB_TOKEN') or os.environ.get('GH_TOKEN')
    last_err = None
    for base in SOURCES:
        url = base + rel_path
        headers = {'User-Agent': 'unixnu-yoga-gpu-fw'}
        if token and urllib.parse.urlsplit(url).hostname == 'raw.githubusercontent.com':
            headers['Authorization'] = f'Bearer {token}'
        for attempt in range(3):
            try:
                req = urllib.request.Request(url, headers=headers)
                with urllib.request.urlopen(req, timeout=45) as resp:
                    return resp.read()
            except (OSError, urllib.error.URLError) as err:
                last_err = err
                if attempt < 2:
                    time.sleep(attempt + 1)
    raise RuntimeError(f'Failed to download {rel_path}: {last_err}')


def verify(rel_path, data, expected_len, expected_sha256, expected_blob):
    if len(data) != expected_len:
        raise ValueError(f'{rel_path}: size {len(data)} != expected {expected_len}')
    got_sha256 = hashlib.sha256(data).hexdigest()
    if got_sha256 != expected_sha256:
        raise ValueError(f'{rel_path}: sha256 {got_sha256} != expected {expected_sha256}')
    got_blob = hashlib.sha1(f'blob {len(data)}\0'.encode('ascii') + data).hexdigest()
    if got_blob != expected_blob:
        raise ValueError(f'{rel_path}: git blob {got_blob} != expected {expected_blob}')


def format_array(symbol, data):
    lines = [f'static const uint8_t {symbol}[{len(data)}] = {{']
    for i in range(0, len(data), 16):
        chunk = ', '.join(f'0x{b:02x}' for b in data[i:i + 16])
        lines.append(f'    {chunk},')
    lines.append('};')
    lines.append(f'static constexpr uint32_t {symbol}Len = {len(data)}u;')
    return '\n'.join(lines)


def main():
    if len(sys.argv) != 2:
        raise SystemExit('usage: fetch-yoga-gpu-fw.py <output-header>')
    out_path = Path(sys.argv[1])
    out_path.parent.mkdir(parents=True, exist_ok=True)
    parts = [
        '// Generated from SHA-pinned upstream linux-firmware; do not commit.',
        '#pragma once',
        '#include <stdint.h>',
        '',
    ]
    for symbol in EMPTY:
        parts.append(f'static const uint8_t {symbol}[1] = {{0}};')
        parts.append(f'static constexpr uint32_t {symbol}Len = 0u;')
        parts.append('')
    for rel_path, symbol, expected_len, expected_sha256, expected_blob in FIRMWARE:
        data = download(rel_path)
        verify(rel_path, data, expected_len, expected_sha256, expected_blob)
        parts.append(format_array(symbol, data))
        parts.append('')
        print(f'Verified {rel_path}: {len(data)} bytes sha256={expected_sha256}')
    out_path.write_text('\n'.join(parts), encoding='utf-8')
    print(f'Wrote {out_path} ({out_path.stat().st_size} bytes)')


if __name__ == '__main__':
    main()
