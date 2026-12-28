#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-perf.cpp: SurfacePerf.cpp itself (surface-perf=6) against a model of the speed controller, its shared
# memory and doorbell, the clock, the load, the sensors and a sleep.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
usb="$root/package/yoga-usb"
# The clock is the model's, the barriers go, the rest is the file as it is built.
sed -e '/^#include </d' -e '/^#include "SurfaceSwitch.h"/d' -e 's/__asm__ volatile("dsb sy" ::: "memory");//' \
    -e '/^uint32_t megahertz()/,/^}/c uint32_t megahertz() { return modelMegahertz(); }' "$usb/SurfacePerf.cpp" > "$work/perf.h"
! grep -n '__asm__' "$work/perf.h"
${CC:-cc} -std=gnu11 -g -Wall -Wextra -c "$usb/surface_scmi.c" -o "$work/scmi.o"
${CXX:-c++} -std=c++17 -g -fsanitize=undefined,address -Wall -Wextra -Wno-unused-function -Wno-format -I "$work" -I "$usb" "$root/tests/surface-perf.cpp" "$work/scmi.o" -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
