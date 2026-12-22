#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
mkdir -p "$T/IOKit" "$T/pexpert"
printf '#pragma once\n#include <stddef.h>\n#include <stdint.h>\nextern "C" { void IOLog(const char *, ...); void *IOMallocZero(size_t); void IOFree(void *, size_t); }\n' > "$T/IOKit/IOLib.h"
printf '#pragma once\nextern "C" { bool PE_parse_boot_argn(const char *, void *, int); bool PE_parse_boot_arg_str(const char *, char *, int); }\n' > "$T/pexpert/pexpert.h"
P=package/snap-touchpad
S="-g -Wall -Wextra -fsanitize=address,undefined"
${CC:-cc} $S -c $P/hid-ptp.c -o "$T/a.o"
${CC:-cc} $S -c $P/hid-mt2.c -o "$T/b.o"
${CXX:-c++} -std=gnu++17 $S -I"$T" -Ipackage/yoga-usb -I$P tests/surface-trackpad.cpp package/yoga-usb/SurfaceTrackpad.cpp "$T/a.o" "$T/b.o" -o "$T/t"
"$T/t"
