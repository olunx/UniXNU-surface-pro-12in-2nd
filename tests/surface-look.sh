#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-look.cpp: SurfaceLook.cpp itself (surface-peek=3) against a model of the clock blocks, the display block,
# the panel behind its DisplayPort controller, and the video unit.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
usb="$root/package/yoga-usb"
sed -e '/^#include </d' -e '/^#include "SurfaceSwitch.h"/d' -e 's/__asm__ volatile("dsb sy" ::: "memory");//' "$usb/SurfaceLook.cpp" > "$work/look.h"
! grep -n '__asm__' "$work/look.h"
for c in surface_dp_aux surface_dp_sink; do ${CC:-cc} -std=gnu11 -g -Wall -Wextra -c "$usb/$c.c" -o "$work/$c.o"; done
${CXX:-c++} -std=c++17 -g -fsanitize=undefined,address -Wall -Wextra -Wno-format -I "$work" -I "$usb" "$root/tests/surface-look.cpp" "$work"/*.o -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
