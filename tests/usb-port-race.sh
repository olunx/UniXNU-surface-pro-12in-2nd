#!/bin/sh
# SPDX-License-Identifier: MIT
# Build and run tests/usb-port-race.c on the host. The driver's barrier is an arm64 instruction; a compiler barrier stands in for it.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
sed 's/__asm__ volatile("dsb sy" ::: "memory")/__asm__ volatile("" ::: "memory")/' "$root/package/yoga-usb/xhci.c" > "$work/xhci.c"
${CC:-cc} -std=gnu11 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -Wno-misleading-indentation \
    -I "$root/package/yoga-usb" "$work/xhci.c" "$root/tests/usb-port-race.c" -o "$work/test"
"$work/test"
