#!/bin/sh
# SPDX-License-Identifier: MIT
# Build and run tests/usb-read-long.c on the host. The driver's barrier and its pause are arm64 instructions; a compiler barrier stands in for them.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
sed 's/__asm__ volatile("dsb sy" ::: "memory")/__asm__ volatile("" ::: "memory")/' "$root/package/yoga-usb/xhci.c" > "$work/xhci.c"
sed 's/__asm__ volatile("yield")/__asm__ volatile("" ::: "memory")/' "$root/package/yoga-usb/usb_msc.c" > "$work/usb_msc.c"
${CC:-cc} -std=gnu11 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Werror -Wno-misleading-indentation \
    -I "$root/package/yoga-usb" "$work/xhci.c" "$work/usb_msc.c" "$root/tests/usb-read-long.c" -o "$work/test"
"$work/test"
