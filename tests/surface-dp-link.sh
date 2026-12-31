#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/surface-dp-link.c: the arithmetic of DisplayPort's main link (package/yoga-usb/surface_dp_link.c).
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
${CC:-cc} -std=gnu11 -g -fsanitize=undefined,address -Wall -Wextra -I "$root/package/yoga-usb" "$root/tests/surface-dp-link.c" "$root/package/yoga-usb/surface_dp_link.c" -o "$work/test"
"$work/test"
