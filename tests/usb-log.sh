#!/bin/sh
# SPDX-License-Identifier: MIT
# Build and run tests/usb-log.cpp on the host. The glue's register accesses, clock and barriers are replaced by the model's.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
cdc="$root/package/yoga-cdc"
mkdir -p "$work/pexpert"; : > "$work/pexpert/pexpert.h"
sed -e '/^#include </d' -e 's/asm volatile("mrs %0, cntvct_el0" : "=r"(value));/value = model_tick();/' \
    -e '/asm volatile("dsb osh\(st\)\{0,1\}" ::: "memory");/d' -e 's/asm volatile("yield")/(void)0/' \
    -e 's/const uint32_t value = \*reinterpret_cast<volatile uint32_t \*>(address);/const uint32_t value = model_rd(address);/' \
    -e 's/\*reinterpret_cast<volatile uint32_t \*>(address) = value;/model_wr(address, value);/' "$cdc/YogaUsbConsole.cpp" > "$work/console.h"
! grep -n 'asm\|reinterpret_cast<volatile' "$work/console.h"
sed -e 's/__asm__ volatile("dmb oshld" ::: "memory");//' "$cdc/qcom-dwc3.c" > "$work/dwc3.c"
${CC:-cc} -std=gnu11 -g -Wall -I "$cdc" -c "$work/dwc3.c" -o "$work/dwc3.o"
${CXX:-c++} -std=c++17 -g -fsanitize=undefined -Wall -Wno-unused-function -I "$work" -I "$cdc" -I "$root/package/yoga-usb" "$root/tests/usb-log.cpp" "$work/dwc3.o" -o "$work/test"
"$work/test" 1; "$work/test" 2; "$work/test" 0
