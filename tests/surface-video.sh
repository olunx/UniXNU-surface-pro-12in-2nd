#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-video.cpp: the video unit's bring-up (package/video) against a model of the chip and of the unit's firmware.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
crypto=$(pkg-config --cflags --libs libcrypto 2>/dev/null || echo -lcrypto)
${CXX:-c++} -std=c++17 -g -O1 -fsanitize=undefined,address -Wall -Wextra -Wno-deprecated-declarations -I "$root/package/video" "$root/tests/surface-video.cpp" $crypto -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
