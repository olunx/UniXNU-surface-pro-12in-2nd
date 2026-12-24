#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-install.cpp, with the gate open and shut. $1: the framework's RamBlock checkout.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); usb="$root/package/yoga-usb"; work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
for file in surface_inner surface_ufs; do ${CC:-cc} -std=gnu11 -g -c -I"$usb" "$usb/$file.c" -o "$work/$file.o"; done
for gate in -DSURFACE_INNER_WRITES=1 -DTHE_DEFAULT; do
    ${CXX:-c++} -std=c++20 -g -fsanitize=address,undefined "$gate" -I"$usb" -I"$1" "$root/tests/surface-install.cpp" "$usb/SurfaceInner.cpp" "$work/surface_inner.o" "$work/surface_ufs.o" -o "$work/test"
    ASAN_OPTIONS=detect_leaks=0 "$work/test"
done
