#!/bin/sh
# SPDX-License-Identifier: MIT
# Build and run tests/usb3-lanes.cpp on the host. The driver's own accessors are replaced by the model's.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
usb="$root/package/yoga-usb"
sed 's/__asm__ volatile("dsb sy" ::: "memory")/__asm__ volatile("" ::: "memory")/' "$usb/xhci.c" > "$work/xhci.c"
sed -e '/^#include </d' -e '/^#include "SurfaceUsb3.h"/d' -e '/^#include "SurfaceRails.h"/d' -e 's/^extern "C" bool yoga_safe.*//' -e 's/^extern "C" uint64_t xhci_now.*//' \
    -e 's/return \*reinterpret_cast<volatile uint32_t \*>(base + at);/return rd(base + at);/' \
    -e 's/\*reinterpret_cast<volatile uint32_t \*>(base + at) = value;/wr(base + at, value);/' "$usb/SurfaceUsb3.cpp" > "$work/lanes.h"
grep -q 'return rd(base + at)' "$work/lanes.h"; grep -q 'wr(base + at, value)' "$work/lanes.h"
${CC:-cc} -std=gnu11 -g -Wno-misleading-indentation -I "$usb" -c "$work/xhci.c" -o "$work/xhci.o"
${CXX:-c++} -std=c++17 -g -fsanitize=undefined -Wall -I "$usb" -I "$work" "$root/tests/usb3-lanes.cpp" "$work/xhci.o" -o "$work/test"
"$work/test"
