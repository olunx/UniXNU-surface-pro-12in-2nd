#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-save.cpp: SurfaceSave.cpp as it is, and the part of SurfaceUsbInput.cpp that rests the empty port.
# $1: the pinned UniXNU-sheng checkout, for QcomSmem.h.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); usb="$root/package/yoga-usb"; work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
sed -e '/^#include </d' -e '/^extern bool yoga_safe/d' -e '/^#include "QcomSmem.h"/d' "$usb/SurfaceSave.cpp" > "$work/save.h"
# The block between its heading and the probe; the clock's own accesses go through the model.
sed -n '/^\/\/ ---- This port at rest/,/^extern "C" void surface_usb_input_probe/p' "$usb/SurfaceUsbInput.cpp" | sed -e '$d' -e 's/^extern "C" //' \
    -e 's/    \*at = on ? \*at | 1u : \*at & ~1u;/    clockWrite(at, on ? clockRead(at) | 1u : clockRead(at) \& ~1u);/' -e 's/((\*at >> 31) == 0)/((clockRead(at) >> 31) == 0)/' -e '/__asm__ volatile/d' > "$work/port.h"
grep -q surface_usb_port_rest_ready "$work/port.h"
if grep -v 'volatile uint32_t \*at = gPortClocks' "$work/port.h" | grep '\*at '; then echo 'an access of a clock past the model'; exit 1; fi
${CXX:-c++} -std=c++17 -g -fsanitize=undefined,address -Wall -Wno-int-to-pointer-cast -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -I "$work" -I "$1/package" "$root/tests/surface-save.cpp" -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
