#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-dp-show.cpp: SurfaceDp.cpp itself (stages 2 to 5) against a model of the clock block, port 1's
# DisplayPort controller, its PHY and a display. $1: the pinned UniXNU-sheng checkout, for the message link's headers.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); sheng=$1/package; work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
usb="$root/package/yoga-usb"
sed -e '/^#include </d' -e '/^#include "SurfaceSwitch.h"/d' -e '/^#include "Qcom/d' -e 's/__asm__ volatile("dsb sy" ::: "memory");//' \
    -e 's/ __attribute__((section("__DATA,__data")))//' -e '/^bool yoga_safe_mmio_/d' -e '/^unsigned surface_usb_disk_controller/d' -e '/^uint32_t surface_sleep_display_dark/d' \
    -e '/^extern int surface_dp_/d' "$usb/SurfaceDp.cpp" > "$work/dp.h"
! grep -n '__asm__' "$work/dp.h"
for c in surface_dp_aux surface_dp_sink surface_dp_link surface_typec; do ${CC:-cc} -std=gnu11 -g -Wall -Wextra -c "$usb/$c.c" -o "$work/$c.o"; done
${CXX:-c++} -std=c++20 -g -fsanitize=undefined,address -Wall -Wextra -Wno-format -Wno-unused-function -Wno-unused-parameter -Wno-missing-field-initializers \
    -I "$work" -I "$usb" -I "$sheng" "$root/tests/surface-dp-show.cpp" "$work"/*.o -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
