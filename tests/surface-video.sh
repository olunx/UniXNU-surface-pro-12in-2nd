#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-video.cpp: the video unit's bring-up (package/video) against a model of the chip and of the unit's firmware.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
crypto=$(pkg-config --cflags --libs libcrypto 2>/dev/null || echo -lcrypto)
${CXX:-c++} -std=c++17 -g -O1 -fsanitize=undefined,address -Wall -Wextra -Wno-deprecated-declarations -I "$root/package/video" "$root/tests/surface-video.cpp" $crypto -o "$work/test"
# Level 5's pictures come out of ffmpeg's own decoders; without ffmpeg that level is left out, and the test says so.
if command -v ffmpeg >/dev/null 2>&1; then
    mkdir "$work/pictures"
    python3 "$root/tools/gen-surface-video-samples.py" --check --pictures "$work/pictures"
    export SURFACE_VIDEO_PICTURES="$work/pictures"
fi
ASAN_OPTIONS=detect_leaks=0 "$work/test"
