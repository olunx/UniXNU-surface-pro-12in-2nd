#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-sleep.cpp. $1: the pinned UniXNU-sheng checkout, for QcomRpmh.c and QcomQmp.c.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); sheng=$1/package; work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
usb="$root/package/yoga-usb"
change() {
    sed -e '/^#include </d' -e '/^#include "SurfaceRails.h"/d' -e '/^extern bool yoga_safe/d' -e '/^extern volatile uint64_t surface_slept/d' -e '/^extern volatile int32_t armcpu/d' \
        -e 's/^uint64_t ticks() .*/uint64_t ticks() { pass(40); return now; }/' -e 's/^uint64_t rate() .*/uint64_t rate() { return 19200000; }/' \
        -e 's/return at\[offset \/ 4\];/return rd(uint64_t(at) + offset);/' -e 's/{ at\[offset \/ 4\] = v; .*/{ wr(uint64_t(at) + offset, v); }/' \
        -e 's/__asm__ volatile("msr cntv_cval.*/(void)on;/' \
        -e 's/^uint32_t pendingLine() .*/uint32_t pendingLine() { return modelLine(); }/' -e 's/^void rest(uint64_t) .*/void rest(uint64_t until) { modelRest(until); }/' "$1"
}
{ change "$usb/SurfaceSleep.cpp"; change "$usb/SurfaceRails.cpp" | sed -e 's/struct Page/struct RailPage/' -e 's/    Page commands;/    RailPage commands;/' -e 's/^Page gController/RailPage gController/'; } > "$work/sleep.h"
! grep -n "__asm__" "$work/sleep.h"
# The mailbox code reads the message memory itself: let it go through the model.
sed -e 's/volatile uint32_t \*r = q->ram;/struct Mail { uint64_t at; struct Word { uint64_t a; operator uint32_t() const { return rd(a); } void operator=(uint32_t v) const { regs[a] = v; } void operator=(const Word \&o) const { regs[a] = rd(o.a); } }; Word operator[](uint32_t i) const { return {at + 4 * i}; } } r = {uint64_t(q->ram)};/' \
    -e 's/q->ram\[q->box \/ 4\] = 0;//' -e 's/\*q = (QcomQmp){ram, ram_bytes, 0, 0, QcomQmpIdle, k, context};/*q = QcomQmp{ram, ram_bytes, 0, 0, QcomQmpIdle, k, context};/' "$sheng/QcomQmp.c" > "$work/mail.h"
cat "$root/tests/surface-sleep.cpp" | sed 's/^#include "sleep.h"/#include "sleep.h"\n#include "mail.h"/' > "$work/test.cpp"
${CC:-cc} -std=gnu11 -g -c "$sheng/QcomRpmh.c" -o "$work/rpmh.o"
${CXX:-c++} -std=c++17 -g -DSURFACE_SLEEP_TEST -fsanitize=undefined,address -Wall -Wno-int-to-pointer-cast -Wno-unused-function -Wno-unused-variable -I "$work" -I "$sheng" -I "$usb" "$work/test.cpp" "$work/rpmh.o" -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
