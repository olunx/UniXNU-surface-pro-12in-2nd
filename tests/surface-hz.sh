#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-hz.cpp: SurfaceHz.cpp itself (kern.surface_hz) against a model of the display's clocks, timing and link.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
usb="$root/package/yoga-usb"
sed -e '/^#include </d' -e 's/__asm__ volatile("dsb sy" ::: "memory");//' "$usb/SurfaceHz.cpp" > "$work/hz.h"
! grep -n '__asm__' "$work/hz.h"
${CC:-cc} -std=gnu11 -g -Wall -Wextra -c "$usb/surface_dp_aux.c" -o "$work/aux.o"
${CXX:-c++} -std=c++17 -g -fsanitize=undefined,address -Wall -Wextra -Wno-format -I "$work" -I "$usb" "$root/tests/surface-hz.cpp" "$work"/*.o -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
