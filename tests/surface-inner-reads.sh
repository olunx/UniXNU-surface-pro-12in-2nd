#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# surface-inner-reads.sh: the internal disk's reads into memory the processor caches. YogaUsbTransport.cpp's two functions for it are cut
# out as they are and run over surface_ufs.c against a drive that writes behind the processor's cache.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); usb="$root/package/yoga-usb"; work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
sed -n '/^void innerReadsSet(unsigned level)$/,/^bool yogaUsbStart(const char \*\*reason)$/p' "$usb/YogaUsbTransport.cpp" | sed -e '$d' > "$work/inner-reads.h"
grep -q 'void innerReadsStart(ufs \*u)' "$work/inner-reads.h"
grep -q 'surfaceReadProve(asked' "$work/inner-reads.h"
${CC:-cc} -std=gnu11 -g -c -I"$usb" "$usb/surface_ufs.c" -o "$work/ufs.o"
${CXX:-c++} -std=c++20 -g -fsanitize=address,undefined -Wall -Wno-unused-function -Wno-unused-variable -I"$work" -I"$usb" "$root/tests/surface-inner-reads.cpp" "$work/ufs.o" -o "$work/test"
ASAN_OPTIONS=detect_leaks=0 "$work/test"
