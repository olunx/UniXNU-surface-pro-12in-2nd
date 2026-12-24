#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Build and run tests/usb-hid.c on the host. The driver's barrier is an arm64 instruction; a compiler barrier stands in for it.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
sed 's/__asm__ volatile("dsb sy" ::: "memory")/__asm__ volatile("" ::: "memory")/' "$root/package/yoga-usb/xhci.c" > "$work/xhci.c"
${CC:-cc} -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -Wno-misleading-indentation \
    -I "$root/package/yoga-usb" "$work/xhci.c" "$root/package/yoga-usb/usb_hid.c" "$root/package/yoga-usb/usb_storage.c" "$root/tests/usb-hid.c" -o "$work/test"
"$work/test"
