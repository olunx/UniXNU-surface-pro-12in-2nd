#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# The external screen's frame put into its buffer by several threads (package/yoga-usb/surface_screen_copy.h), on a host: once
# plainly, once with the thread sanitizer when the compiler has one.
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
c++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread -I "$here/../package/yoga-usb" "$here/surface-screen-copy.cpp" -o "$out/copy"
"$out/copy"
if c++ -std=c++17 -O1 -g -fsanitize=thread -pthread -I "$here/../package/yoga-usb" "$here/surface-screen-copy.cpp" -o "$out/copy-tsan" 2>/dev/null; then
    SURFACE_COPY_QUICK=1 "$out/copy-tsan" | sed 's/^PASS:/PASS (thread sanitizer, the small sizes):/'
fi
