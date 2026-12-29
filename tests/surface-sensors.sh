#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# surface-sensors.sh UNIXNU_SHENG_CHECKOUT: the look at the sensors, the files their processor is served, and the values taken from them.
set -e
R=$(cd "$1/package" && pwd)
cd "$(dirname "$0")/.."
T=$(mktemp -d)
for t in surface-sensors surface-sensor-files surface-sensor-data; do
    ${CXX:-c++} -std=c++17 -g -fsanitize=address,undefined -I"$R" -Ipackage/yoga-usb "tests/$t.cpp" -o "$T/$t"
    "$T/$t"
done
# The router's flow control, beside UniXNU-sheng's router itself.
${CC:-cc} -g -fsanitize=address,undefined -c "$R/QcomQrtr.c" -o "$T/QcomQrtr.o"
${CXX:-c++} -std=c++17 -g -fsanitize=address,undefined -I"$R" -Ipackage/yoga-usb tests/surface-router-flow.cpp "$T/QcomQrtr.o" -o "$T/surface-router-flow"
"$T/surface-router-flow"
