#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# surface-wifi6.sh UNIXNU_SHENG_CHECKOUT: Wi-Fi's 6 GHz band in scans and in the card's list of channels, beside UniXNU-sheng's own.
set -e
R=$(cd "$1/package" && pwd)
cd "$(dirname "$0")/.."
T=$(mktemp -d)
${CXX:-c++} -std=c++17 -g -fsanitize=address,undefined -I"$R" -Ipackage/yoga-usb tests/surface-wifi6.cpp -o "$T/wifi6"
"$T/wifi6"
