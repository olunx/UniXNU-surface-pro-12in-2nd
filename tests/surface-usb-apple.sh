#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# surface-usb-apple.sh: the other USB-C port under macOS's own USB driver: the interrupt sources its nub serves, and the declarations
# of Apple's class made from the table of the kernel collection.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
${CXX:-c++} -std=c++17 -g -fsanitize=address,undefined -Ipackage/yoga-usb tests/surface-usb-apple.cpp -o "$T/sources"
"$T/sources"
python3 tests/surface-usb-xhci-abi.py
