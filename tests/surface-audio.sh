#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# surface-audio.sh UNIXNU_SHENG_CHECKOUT ARMSMMU4K_CHECKOUT (the revision build-local.sh pins as wifi-reference; the framework's kits/ArmSmmu4K)
set -e
R=$(cd "$1/package" && pwd)
K=$(cd "$2" && pwd)
cd "$(dirname "$0")/.."
T=$(mktemp -d)
mkdir -p "$T/IOKit" "$T/pexpert" "$T/kern"
for h in IOKit/IOBufferMemoryDescriptor.h IOKit/IODeviceMemory.h IOKit/IOLib.h kern/thread.h pexpert/pexpert.h; do printf '#pragma once\n#include "surface-audio.h"\n' > "$T/$h"; done
S="-g -Wall -Wextra -fsanitize=address,undefined"
O=
for f in QcomGlink QcomMdt QcomQmp QcomQrtr QcomRpmh QcomSmem QcomSmp2p ShengGpr ShengAudioReach; do ${CC:-cc} $S -c "$R/$f.c" -o "$T/$f.o"; O="$O $T/$f.o"; done
${CC:-cc} $S -Ipackage/yoga-usb -c package/yoga-usb/surface_swr.c -o "$T/surface_swr.o"; O="$O $T/surface_swr.o"
${CC:-cc} $S -Ipackage/yoga-usb -c package/yoga-usb/surface_wsa884x.c -o "$T/surface_wsa884x.o"; O="$O $T/surface_wsa884x.o"
${CC:-cc} $S -Ipackage/yoga-usb -c package/yoga-usb/surface_wsa_macro.c -o "$T/surface_wsa_macro.o"; O="$O $T/surface_wsa_macro.o"
${CC:-cc} $S -Ipackage/yoga-usb -c package/yoga-usb/surface_va.c -o "$T/surface_va.o"; O="$O $T/surface_va.o"
for f in ArmSmmu4K ArmSmmu4KContext ArmSmmu4KProgram; do ${CC:-cc} $S -c "$K/$f.c" -o "$T/$f.o"; O="$O $T/$f.o"; done
${CXX:-c++} -std=gnu++17 $S -DSURFACE_AUDIO_TEST -I"$T" -Itests -I"$R" -I"$K" -Ipackage/yoga-usb tests/surface-audio.cpp $O -o "$T/t"
ASAN_OPTIONS=detect_leaks=0 "$T/t"
${CXX:-c++} -std=gnu++17 $S -I"$R" -Ipackage/yoga-usb tests/surface-tone.cpp "$T/ShengGpr.o" "$T/ShengAudioReach.o" -o "$T/tone"
"$T/tone"
