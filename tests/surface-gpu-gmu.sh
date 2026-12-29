#!/bin/sh
# SPDX-License-Identifier: MIT
# Build tests/surface-gpu-gmu.cpp and run it for every mode, failure and number of operating points.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd); work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
${CXX:-c++} -std=c++17 -g -fsanitize=undefined,address -Wall -Wno-unused-lambda-capture -I "$root/package/yoga-usb" "$root/tests/surface-gpu-gmu.cpp" -o "$work/test" 2> "$work/warnings" || { cat "$work/warnings"; exit 1; }
for points in 0 1 2 3 4; do
    "$work/test" 5 0 $points > "$work/out" || { cat "$work/out"; exit 1; }
    for scenario in 0 1 2 3; do "$work/test" 4 $scenario $points > "$work/out" || { cat "$work/out"; exit 1; }; done
    for mode in 1 2 3; do "$work/test" $mode 0 $points > "$work/out" || { cat "$work/out"; exit 1; }; done
done
"$work/test" 4 7 3 > "$work/out" && grep -q hfi-acd-fail "$work/out"
for scenario in 4 5 6; do "$work/test" 3 $scenario 0 > "$work/out" || { cat "$work/out"; exit 1; }; done
echo "PASS: GPU power controller: modes, failures, one to four operating points, clock protection, later clock changes; off for a sleep and started again"
