#!/bin/bash
# SPDX-License-Identifier: MIT
#
# Build the USB-root loader bundle on the owner's own Mac: the steps of .github/workflows/stage1-kernel.yml, in order, for when
# GitHub has no macOS runner to give. Nothing is installed unless --install-tools is given, nothing outside the work directory
# is written, and no disk is touched (writing the bundle to the T7 stays a separate command of the owner's).
#
# Layout: this repository must be cloned as <work>/UniXNU-surface-pro-12in-2nd; the other checkouts and all build output go
# next to it in <work>.
#
#   mkdir -p ~/surface-macos-build && cd ~/surface-macos-build
#   git clone https://github.com/olunx/UniXNU-surface-pro-12in-2nd
#   UniXNU-surface-pro-12in-2nd/tools/build-local.sh --check           # say what is missing, change nothing
#   UniXNU-surface-pro-12in-2nd/tools/build-local.sh --install-tools   # Homebrew packages and the Rust toolchain
#   UniXNU-surface-pro-12in-2nd/tools/build-local.sh                   # build; ends by printing the command for the T7
#   UniXNU-surface-pro-12in-2nd/tools/build-local.sh --repack          # the last build again with this device tree and boot menu: no compiling
#
# The bundle stays in <work>/bundles (the one before it is kept beside it as the way back), and the build ends by printing
# the command that writes it to the T7. SURFACE_OUT=<directory> puts it somewhere else.
#
# The pinned revisions of the other repositories are read from the workflow file, so the two cannot drift apart.
#
# The macOS system image: if the restore image that the OS profile names is already on this Mac (in the output folder,
# ~/Downloads/surface, ~/Downloads or the work directory), it is read from there; otherwise the three system images in it
# (about 17 GB unpacked) are downloaded from Apple, with progress shown. UNIXNU_IPSW=<file> names the file directly. The
# framework checks its version and build, and this repository checks the SHA-256 of each image taken from it.
#
# Administrator rights: two steps attach disk image FILES that the build creates under <work>/tmp (an empty APFS container,
# and the first-install Data volume, which also attaches the system image read-only). The password is asked once, when the
# build starts, kept valid until the second of them is done, and dropped again (sudo -k). No real disk is read or written.
set -euo pipefail

DEVICE="$(cd "$(dirname "$0")/.." && pwd -P)"
WORK="$(dirname "$DEVICE")"
WORKFLOW="$DEVICE/.github/workflows/stage1-kernel.yml"
# The workflow's list, plus what GitHub's image already carries (cmake, and unifdef when Xcode does not provide it) and Python.
BREW_PACKAGES=(llvm lld mtools dtc openssl@3 glslang shaderc spirv-tools bison pkgconf ninja cmake rustup python@3.13 blacktop/tap/ipsw)
RUST_VERSION=1.98.0
# drivers/GopFramebuffer: SURFACE_GOP=old keeps it at this revision, the one every device run so far used ("Build the kernel" says
# more); the default since 2026-12-28 is the framework's own (c24022f), which scripts/build-yoga-display.py also fits.
GOP_REVISION=2bb3503f0d6206a14011abe5104448e82700f19d
SURFACE_GOP="${SURFACE_GOP:-new}"
case "$SURFACE_GOP" in old|new) ;; *) echo "SURFACE_GOP is old or new, not '$SURFACE_GOP'" >&2; exit 1 ;; esac
BUNDLE_NAME=surface-pro-12in-2nd-usb-root-esp.zip
OUT_DIR="${SURFACE_OUT:-$WORK/bundles}"

# Everything below is one function, so that bash has read the whole file before it runs any of it: a 'git pull' during a
# build cannot change the commands of the build that is running.
main() {

mode=build
case "${1:-}" in
    "") ;;
    --check) mode=check ;;
    --install-tools) mode=install ;;
    --repack) mode=repack ;;
    *) echo "usage: $0 [--check | --install-tools | --repack]" >&2; exit 2 ;;
esac

say() { printf '\n== %s\n' "$*"; }
# Puts the files of a component's checkout back as its pinned revision has them, before this repository's changes go in again: a checkout from an
# earlier run still holds that run's changes, and changes that have been edited since would go in on top of them. Files a patch of this
# repository created go too (git clean leaves ignored files alone); these checkouts hold nothing but what the build fetched and patched.
as_pinned() {
    git -C "$1" rev-parse --is-inside-work-tree >/dev/null || fail "$1 is not a git checkout"
    [[ "$(git -C "$1" rev-parse --show-toplevel)" == "$(cd "$1" && pwd -P)" ]] || fail "$1 is not its own checkout"
    git -C "$1" checkout --quiet -- .
    git -C "$1" clean --quiet -fd
}
fail() { printf '\nSTOPPED: %s\n' "$*" >&2; exit 1; }

[[ "$(basename "$DEVICE")" == UniXNU-surface-pro-12in-2nd ]] ||
    fail "clone this repository as <work>/UniXNU-surface-pro-12in-2nd (it is at $DEVICE)"
[[ "$(uname -s)" == Darwin && "$(uname -m)" == arm64 ]] || fail "this build needs an Apple silicon Mac"

# --- what the build needs ---------------------------------------------------------------------------------------------------
missing=()
xcode_note=""
if ! developer="$(xcode-select -p 2>/dev/null)" || [[ "$developer" != *Xcode*.app* ]]; then
    xcode_note="the full Xcode app is not selected (xcode-select -p: ${developer:-none}). Install Xcode from the App Store, open it once, then: sudo xcode-select -s /Applications/Xcode.app"
elif ! xcodebuild -version >/dev/null 2>&1; then
    xcode_note="xcodebuild does not run; open Xcode once and accept its licence (sudo xcodebuild -license accept)"
fi
if command -v brew >/dev/null; then
    for package in "${BREW_PACKAGES[@]}"; do
        brew list --formula "${package##*/}" >/dev/null 2>&1 || missing+=("$package")
    done
else
    missing=("${BREW_PACKAGES[@]}")
fi
command -v unifdef >/dev/null || missing+=(unifdef)

if command -v brew >/dev/null; then
    # The order the workflow's GITHUB_PATH lines produce, plus Homebrew's Python (the framework needs tomllib: Python 3.11+)
    # and the rustup proxies, which Homebrew keeps out of its bin directory.
    for package in python@3.13 rustup llvm lld bison; do
        prefix="$(brew --prefix "$package" 2>/dev/null || true)"
        [[ -n "$prefix" && -d "$prefix" ]] || continue
        [[ "$package" == python@3.13 ]] && PATH="$prefix/libexec/bin:$PATH" || PATH="$prefix/bin:$PATH"
    done
    PATH="$HOME/.cargo/bin:$PATH"
    export PATH
fi
rust_ok=no
if command -v rustup >/dev/null && rustup toolchain list 2>/dev/null | grep -q "^$RUST_VERSION" &&
    rustup component list --toolchain "$RUST_VERSION" 2>/dev/null | grep -q '^rust-src.*(installed)'; then
    rust_ok=yes
fi
python_ok=no
python3 -c 'import sys; raise SystemExit(sys.version_info < (3, 11))' 2>/dev/null && python_ok=yes
free_gb="$(df -g "$WORK" | awk 'NR==2 {print $4}')"

report() {
    say "Build prerequisites"
    echo "work directory : $WORK ($free_gb GB free; the build was sized for about 60 GB, not measured on this Mac)"
    echo "bundle goes to : $OUT_DIR"
    if [[ -z "$xcode_note" ]]; then
        echo "Xcode          : $(xcodebuild -version | tr '\n' ' ')(GitHub's runner used Xcode 26.6, build 17F113)"
    else
        echo "Xcode          : MISSING: $xcode_note"
    fi
    command -v brew >/dev/null && echo "Homebrew       : $(brew --prefix)" || echo "Homebrew       : MISSING (https://brew.sh)"
    [[ ${#missing[@]} -eq 0 ]] && echo "brew packages  : all present" || echo "brew packages  : MISSING: ${missing[*]}"
    echo "Rust $RUST_VERSION    : $rust_ok (with rust-src)"
    echo "python3 >= 3.11: $python_ok ($(command -v python3 || echo none))"
}

if [[ "$mode" == install ]]; then
    command -v brew >/dev/null || fail "install Homebrew first (https://brew.sh); this script does not install it"
    if [[ ${#missing[@]} -gt 0 ]]; then
        say "brew install ${missing[*]}"
        HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_ENV_HINTS=1 brew install "${missing[@]}"
    fi
    PATH="$(brew --prefix rustup)/bin:$PATH"
    say "rustup toolchain install $RUST_VERSION (with rust-src)"
    rustup toolchain install "$RUST_VERSION" --profile minimal --component rust-src
    echo
    echo "Tools installed. Run $0 --check to confirm, then $0 to build."
    exit 0
fi

report
if [[ -n "$xcode_note" || ${#missing[@]} -gt 0 || "$rust_ok" != yes || "$python_ok" != yes ]]; then
    echo
    [[ -n "$xcode_note" ]] && echo "1. Xcode: $xcode_note"
    [[ ${#missing[@]} -gt 0 || "$rust_ok" != yes || "$python_ok" != yes ]] && echo "2. Tools: $0 --install-tools"
    [[ "$mode" == check ]] && exit 1
    fail "prerequisites are missing"
fi
[[ "$mode" == check ]] && { echo; echo "Everything the build needs is present."; exit 0; }

# --- the build ----------------------------------------------------------------------------------------------------------------
STAMP="$(date +%Y%m%d-%H%M%S)"
mkdir -p "$WORK/logs" "$WORK/tmp"
LOG="$WORK/logs/build-$STAMP.log"
exec > >(tee "$LOG") 2>&1
keepalive=""
drop_admin() { if [[ -n "$keepalive" ]]; then kill "$keepalive" 2>/dev/null || true; keepalive=""; sudo -k; fi; }
trap 'status=$?; drop_admin; [[ $status -eq 0 ]] || printf "\nBUILD FAILED (exit %s). Send this file to Claude: %s\n" "$status" "$LOG"' EXIT

export HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_INSTALL_CLEANUP=1 HOMEBREW_NO_ENV_HINTS=1
export GITHUB_WORKSPACE="$WORK"
cd "$WORK"
if [[ "$mode" == repack ]]; then
# --- the last build once more, with what goes into the bundle as text ------------------------------------------------------------
export RUNNER_TEMP="$(find "$WORK/tmp" -mindepth 1 -maxdepth 1 -name 'run-*' -type d | sort | tail -n 1)"
built="$(python3 -c 'import json; print(json.load(open("stage1-out/manifest.json"))["build"]["revision"])' 2>/dev/null || true)"
[[ -n "$built" && -f "$RUNNER_TEMP/yoga-gpuaddon.bin" && -f "$RUNNER_TEMP/yoga-owner.trustcache" ]] ||
    fail "there is no finished build to repack; run $0 without --repack"
# Only these end up in the bundle without having been compiled into the kernel, the add-on or the boot program.
changed="$(git -C "$DEVICE" diff --name-only "$built" HEAD -- . ':!dts' ':!boot-menu.toml' ':!porting.toml' ':!README.md' ':!AGENTS.md' ':!tests' ':!tools/build-local.sh')"
[[ -z "$changed" ]] || fail "these changed since the last build and have to be compiled; run $0 without --repack:
$changed"
UNIXNU_OUT_DIR="$(cd UniXNU && ./unixnu status --json | python3 -c 'import json,sys; print(json.load(sys.stdin)["output"])')"
export UNIXNU_OUT_DIR
say "Repack the build of $built with the device tree and boot menu of $(git -C "$DEVICE" rev-parse HEAD)"
else
export RUNNER_TEMP="$WORK/tmp/run-$STAMP"
# Earlier runs' temporary files (a 2 GiB disk image among them) are not needed once a new run starts.
find "$WORK/tmp" -mindepth 1 -maxdepth 1 -name 'run-*' -exec rm -rf {} + 2>/dev/null || true
mkdir -p "$RUNNER_TEMP"

say "Device repository $(git -C "$DEVICE" rev-parse HEAD) $(git -C "$DEVICE" status --porcelain | grep -q . && echo '(with local changes)' || true)"
clang --version | head -n 1
xcodebuild -version | tr '\n' ' '; echo
cargo "+$RUST_VERSION" --version

say "Administrator password, once, now, so that the build can then run unattended: two later steps attach disk image files that this build creates under $WORK/tmp"
sudo -v
( while kill -0 $$ 2>/dev/null; do sudo -n -v 2>/dev/null || exit 0; sleep 50; done ) &
keepalive=$!

# The repository, revision and directory of each extra checkout, from the workflow's actions/checkout steps.
checkouts="$(python3 - "$WORKFLOW" <<'PY'
import re, sys
text = open(sys.argv[1]).read()
for block in re.split(r'\n      - name: ', text):
    if 'uses: actions/checkout@' not in block or 'repository:' not in block:
        continue
    field = lambda key: re.search(rf'^\s+{key}:\s*(\S+)', block, re.M).group(1)
    print(field('repository'), field('ref'), field('path'))
PY
)"
[[ "$(wc -l <<<"$checkouts" | tr -d ' ')" == 3 ]] || fail "expected three pinned checkouts in the workflow, found: $checkouts"
while read -r repository revision directory; do
    say "Check out $repository at $revision into $directory"
    [[ -d "$directory/.git" ]] || git clone --quiet "https://github.com/$repository" "$directory"
    # The framework's repository changed with the framework upgrade (ccmd16/UniXNU to UniXNU/UniXNU): an existing checkout follows.
    git -C "$directory" remote set-url origin "https://github.com/$repository"
    # This build's own change to the framework (below) must not stand in the way of another revision.
    git -C "$directory" checkout --quiet -- .
    git -C "$directory" cat-file -e "$revision^{commit}" 2>/dev/null || git -C "$directory" fetch --quiet origin "$revision"
    git -C "$directory" checkout --quiet --detach "$revision"
done <<<"$checkouts"

# The framework moves a component to the revision it pins only while the component's files are as its present revision has them
# ("has local changes, not updated"). The build before this one left this repository's patches in several of them; with those in
# place a new framework revision would keep building the old components.
say "Put the framework's components back as their revisions have them, so that the framework can move them"
# The Data volume's maker runs as the administrator, and Python left its compiled files in a component's directory under that name, where
# this user cannot remove them (the build of 2026-12-29 stopped here). It leaves none any more; what is there goes, and only that.
sudo -n find UniXNU -xdev -type d -name __pycache__ ! -user "$(id -u)" -prune -exec rm -rf {} +
while read -r component; do
    if [[ -e "UniXNU/$component/.git" ]]; then as_pinned "UniXNU/$component"; fi
done < <(git -C UniXNU config -f .gitmodules --get-regexp '^submodule\..*\.path$' | awk '{print $2}')

# The one change to the framework itself (patches/unixnu/adt-apple-phandle.patch says what and why).
git -C UniXNU apply "$DEVICE/patches/unixnu/adt-apple-phandle.patch"
# The system this port runs, which the framework does not describe at this revision: macOS 27.3.1 (tools/add-os-profile.py).
python3 "$DEVICE/tools/add-os-profile.py" UniXNU

# Wi-Fi: the radio's driver, and the project whose network side presents it to this macOS (scripts/build-yoga-display.py, tools/build-wifi-service.py).
while read -r repository revision directory; do
    say "Check out $repository at $revision into $directory"
    [[ -d "$directory/.git" ]] || git clone --quiet "https://github.com/$repository" "$directory"
    git -C "$directory" cat-file -e "$revision^{commit}" 2>/dev/null || git -C "$directory" fetch --quiet origin "$revision"
    git -C "$directory" checkout --quiet --detach "$revision"
done <<'PINS'
UniXNU/Ath12kWifi aa9a1b024ffb5ca782fda6a4f43c23e32f5383af wifi-component
UniXNU/UniXNU-sheng 70a78800ec3b7a0231007179ac9b112768b72d94 wifi-reference
UniXNU/QcaBluetooth 2e10ce0cb3282d24ba511dc3ac11b9d108ec2073 bt-component
PINS
export SURFACE_WIFI_COMPONENT="$WORK/wifi-component"
export SURFACE_WIFI_REFERENCE="$WORK/wifi-reference"
# Bluetooth: the component whose serial device is in the kernel already (package/qbt), for its user side (tools/build-bluetooth-service.py).
export SURFACE_BT_COMPONENT="$WORK/bt-component"

if [[ -z "${UNIXNU_IPSW:-}" ]]; then
    # The restore image's name: the last part of the [ipsw] url in the framework's OS profile that board.toml selects.
    image_name="$(python3 - "$DEVICE/board.toml" "$WORK/UniXNU/profiles/os" <<'PY' || true
import sys, tomllib
board = tomllib.load(open(sys.argv[1], 'rb'))
def url(table):
    return (table.get('ipsw') or {}).get('url', '')
found = url(board)
if not found:
    name = board.get('os_profile') or next(t['os_profile'] for t in board.values() if isinstance(t, dict) and 'os_profile' in t)
    profile = tomllib.load(open(f"{sys.argv[2]}/{name}/profile.toml", 'rb'))
    found = url(profile) or url(profile.get('board', {}))
print(found.rsplit('/', 1)[-1])
PY
)"
    [[ -n "$image_name" ]] && for directory in "$OUT_DIR" "$HOME/Downloads/surface" "$HOME/Downloads" "$WORK"; do
        [[ -d "$directory" ]] || continue
        found="$(find "$directory" -maxdepth 2 -type f -name "$image_name" 2>/dev/null | head -n 1 || true)"
        if [[ -n "$found" ]]; then export UNIXNU_IPSW="$found"; break; fi
    done
fi
say "macOS system image: ${UNIXNU_IPSW:-not on this Mac; the needed parts are downloaded from Apple, with progress}"

say "Check the porting record and run the host tests"
(cd UniXNU && python3 scripts/porting-record.py check --device ../UniXNU-surface-pro-12in-2nd)
python3 UniXNU-surface-pro-12in-2nd/tests/yoga-launch-policy.py UniXNU
python3 UniXNU-surface-pro-12in-2nd/tests/yoga-worker.py
python3 UniXNU-surface-pro-12in-2nd/tests/boot-args.py
python3 UniXNU-surface-pro-12in-2nd/tests/late-classes.py UniXNU
python3 UniXNU-surface-pro-12in-2nd/tests/airdrop-wiring.py "$SURFACE_WIFI_REFERENCE"
python3 UniXNU-surface-pro-12in-2nd/tests/system-release.py UniXNU
python3 UniXNU-surface-pro-12in-2nd/tests/bluetooth-adapter.py "$SURFACE_BT_COMPONENT"
python3 UniXNU-surface-pro-12in-2nd/tests/airdrop-visits.py "$SURFACE_WIFI_COMPONENT"

say "Resolve the configuration, fetch components and system image members, assemble the tree"
(
    cd UniXNU
    ./unixnu defconfig surface_pro_12in_2nd_macos_defconfig -D ../UniXNU-surface-pro-12in-2nd
    ./unixnu status --json
    ./unixnu fetch
    python3 "$DEVICE/tools/add-os-profile.py" . --pointers
    ./unixnu ipsw info
    ./unixnu ipsw fetch
    ./unixnu tree
)

say "Fetch the three system images (from the local restore image if found, else from Apple; progress every 10 s)"
(cd UniXNU && for component in OS Cryptex1,SystemOS Cryptex1,AppOS; do ./unixnu ipsw fetch "$component"; done)

say "Generate an empty, temporary APFS container image and verify it (a disk image file; no real disk is touched)"
formatter="$RUNNER_TEMP/prepare_qemu_isc.py"
curl --fail --silent --show-error --retry 3 -o "$formatter" \
    'https://raw.githubusercontent.com/CrossDarwin/macOS-ForSheng/ca57db73c066162323e77156a9f0f1d72b1de4ff/scripts/prepare_qemu_isc.py'
echo "2c74e18057449e92e51afa670dfd84e73ba6e1e5f99eedf9985f50807cc44410  $formatter" | shasum -a 256 -c -
if ! python3 "$formatter" --output "$RUNNER_TEMP/yoga-isc"; then
    # The formatter makes a 2 GiB image file, attaches it without mounting, creates an APFS container with three empty volumes
    # on that image and detaches it. GitHub's runner does this as root; ask for that only if it does not work without.
    echo "The formatter did not complete as this user; running it once more with sudo (it changes only its own image file)."
    sudo rm -rf "$RUNNER_TEMP/yoga-isc"
    sudo "$(command -v python3)" "$formatter" --output "$RUNNER_TEMP/yoga-isc"
    sudo chown -R "$(id -u):$(id -g)" "$RUNNER_TEMP/yoga-isc"
fi
python3 UniXNU-surface-pro-12in-2nd/tools/pack-yoga-isc.py "$RUNNER_TEMP/yoga-isc" "$RUNNER_TEMP/YogaIscSeed.h"
clang++ -std=c++17 -Wall -Werror -IUniXNU-surface-pro-12in-2nd/package/yoga-usb -I"$RUNNER_TEMP" \
    UniXNU-surface-pro-12in-2nd/tests/yoga-isc.cpp -o "$RUNNER_TEMP/test-isc"
"$RUNNER_TEMP/test-isc" "$RUNNER_TEMP/yoga-isc/isc.raw"
export YOGA_ISC_HEADER="$RUNNER_TEMP/YogaIscSeed.h"

say "Fetch the hash-pinned public GPU firmware"
python3 UniXNU-surface-pro-12in-2nd/tools/fetch-yoga-gpu-fw.py "$RUNNER_TEMP/YogaGen70500Fw.h"
export YOGA_GPU_FW_HEADER="$RUNNER_TEMP/YogaGen70500Fw.h"
python3 UniXNU-surface-pro-12in-2nd/tools/fetch-wireless-fw.py "$RUNNER_TEMP/wireless-fw.img" --cache "$WORK/cache/wireless-fw" \
    --local "${SURFACE_DRIVERS:-$HOME/Downloads/surface/surface-drivers}"

say "Bundle the original trust caches, verify the APFS windows and generate Data"
UNIXNU_OUT_DIR="$(cd UniXNU && ./unixnu status --json | python3 -c 'import json,sys; print(json.load(sys.stdin)["output"])')"
export UNIXNU_OUT_DIR
# The display driver's build recipe and the class description it reads belong to one revision of the driver: the older driver has the
# reference the workflow pins (UniXNU-sheng 632d260), the framework's present one has the reference of the framework's own pin
# (70a7880), which is already here as wifi-reference. The other files this port takes from the reference are the same in both.
if [ "$SURFACE_GOP" = new ]; then
    export YOGA_DISPLAY_REFERENCE="$WORK/wifi-reference"
else
    export YOGA_DISPLAY_REFERENCE="$WORK/display-reference"
fi
export YOGA_STORAGE_REFERENCE="$WORK/storage-reference"
export YOGA_ROOT_POLICIES="$RUNNER_TEMP/yoga-root-policies"
(cd UniXNU && python3 ../UniXNU-surface-pro-12in-2nd/tools/prepare-usb-root-ci.py "$UNIXNU_OUT_DIR/tree" "$RUNNER_TEMP")

# Before the administrator rights are dropped: the system image is attached read-only for one file, as this user if that works.
say "Build the Bluetooth service for this board's controller (a changed copy of the system's own, for your bundle only; skipped if it cannot be made)"
python3 UniXNU-surface-pro-12in-2nd/tools/build-bluetooth-service.py "$SURFACE_BT_COMPONENT" "$RUNNER_TEMP/bluetooth-service"
drop_admin

say "Build the Wi-Fi password service (its sources, and the driver's, are fetched the first time: a few minutes)"
python3 UniXNU-surface-pro-12in-2nd/tools/build-wifi-service.py "$SURFACE_WIFI_COMPONENT" "$RUNNER_TEMP/wifi-service"

say "Build the status tool in the menu bar (ErhaiStatus with the 5G switches; its sources are fetched the first time)"
python3 UniXNU-surface-pro-12in-2nd/tools/build-cell-menu.py "$RUNNER_TEMP/cell-menu" "$WORK/cache/erhai-status"

say "Build the cameras' extension for macOS (used only with the start entry for the cameras)"
python3 UniXNU-surface-pro-12in-2nd/tools/build-camera.py "$RUNNER_TEMP/camera"

say "Build the on-screen keyboard"
python3 UniXNU-surface-pro-12in-2nd/tools/build-touch-keyboard.py "$RUNNER_TEMP/touch-keyboard"

say "Build the check of the GPU's drawing and try it on this Mac (it runs on the Surface in the start that names metal:1, the one without a key)"
python3 UniXNU-surface-pro-12in-2nd/tools/build-gpu-check.py "$RUNNER_TEMP/gpu-check"

say "Write the display's list of sharp sizes for System Settings"
python3 UniXNU-surface-pro-12in-2nd/tools/build-display-sizes.py "$RUNNER_TEMP/display-sizes"
python3 UniXNU-surface-pro-12in-2nd/tools/build-colour-profiles.py "${SURFACE_DRIVERS:-$HOME/Downloads/surface/surface-drivers}" "$RUNNER_TEMP/colour-profiles"
python3 UniXNU-surface-pro-12in-2nd/tools/build-wifi-log.py "$RUNNER_TEMP/wifi-log"

say "Build the stand-in for system services that cannot run on this board (Wi-Fi waits for one of them)"
python3 UniXNU-surface-pro-12in-2nd/tools/build-absent-service.py "$UNIXNU_OUT_DIR/tree" "$RUNNER_TEMP/absent-service"

say "Build the sound device's plug-in for macOS (the reference project's, unchanged)"
python3 UniXNU-surface-pro-12in-2nd/tools/build-sound-device.py "$SURFACE_WIFI_REFERENCE" "$RUNNER_TEMP/sound-device"

# The other Metal plugin (NativeMetal for the X2-45), in the same addon beside the Turnip one; a start draws with it when its list has
# metal:1 (the start without a key since 2026-12-29, the everyday entry since 2026-12-31). It is built inside the next step, once the Turnip
# plugin's tools are there, and kept between builds per revision. When it cannot be built the build ends (both entries need it).
# SURFACE_NATIVE_METAL=0 leaves it out, and is refused while a list asks for it.
NATIVE_METAL=()
if [ "${SURFACE_NATIVE_METAL:-1}" != 0 ]; then NATIVE_METAL=(--native-metal "$WORK/cache/native-metal"); fi
# Since 2026-12-31 both menu entries draw with it (metal:1): a bundle without the plugin would have no desktop in either.
if [ "${SURFACE_NATIVE_METAL:-1}" = 0 ] && grep -q '^[^#]*metal:1' UniXNU-surface-pro-12in-2nd/board.toml UniXNU-surface-pro-12in-2nd/boot-menu.toml; then
    fail "SURFACE_NATIVE_METAL=0 leaves the native Metal plugin out, and the menu entries ask for it (metal:1 in board.toml or boot-menu.toml): take metal:1 out of both lists first"
fi

say "Build the Metal plugin (metal2vulkan + Turnip), the GPU addon and the extended trust cache"
python3 UniXNU-surface-pro-12in-2nd/tools/build-surface-gpu-addon-ci.py \
    --tree "$UNIXNU_OUT_DIR/tree" \
    --base-trust "$RUNNER_TEMP/yoga.trustcache" \
    --gpu-addon "$RUNNER_TEMP/yoga-gpuaddon.bin" \
    --wifi-service "$RUNNER_TEMP/wifi-service" \
    --extra "$RUNNER_TEMP/cell-menu" --extra "$RUNNER_TEMP/camera" --extra "$RUNNER_TEMP/touch-keyboard" \
    --extra "$RUNNER_TEMP/bluetooth-service" \
    --extra "$RUNNER_TEMP/display-sizes" \
    --extra "$RUNNER_TEMP/colour-profiles" \
    --extra "$RUNNER_TEMP/gpu-check" \
    --extra "$RUNNER_TEMP/wifi-log" \
    --extra "$RUNNER_TEMP/absent-service" \
    --extra "$RUNNER_TEMP/sound-device" \
    ${NATIVE_METAL[@]+"${NATIVE_METAL[@]}"} \
    --out-trust "$RUNNER_TEMP/yoga-owner.trustcache"

say "Build the kernel"
# The CPU driver's patches build on each other (the third changes lines of the first), so an already patched checkout from
# an earlier run cannot be checked patch by patch: put its files back as the pinned revision has them, then apply all of them.
armcpu="$UNIXNU_OUT_DIR/tree/drivers/ArmCpu"
as_pinned "$armcpu"
for patch in hamoa-12-cpu.patch surface-gicv4.patch surface-el2-secondary.patch surface-sleep-poll.patch surface-cpu-done.patch surface-spi-boot-core.patch; do
    git -C "$armcpu" apply "$DEVICE/patches/armcpu/$patch"
done
# The display driver stays, for now, at the revision this port's display code is written against (scripts/build-yoga-display.py
# changes 45 places of it, and the pinned display reference fits that revision): the framework's present one is 4200 lines further
# on and turns the display hardware's own scan-out on by default, which this board does not use. Everything else is the framework's.
gop="$UNIXNU_OUT_DIR/tree/drivers/GopFramebuffer"
as_pinned "$gop"
if [ "$SURFACE_GOP" = new ]; then
    # Since 2026-12-28 (branch native-metal before): the framework's own revision. The setting that held the component back in earlier builds is
    # taken away, and the component is put at the revision the framework records for it, which the setting kept it from.
    git -C UniXNU config --unset submodule.drivers/GopFramebuffer.update 2>/dev/null || true
    gop_framework="$(git -C UniXNU ls-tree HEAD drivers/GopFramebuffer | awk '{print $3}')"
    git -C "$gop" cat-file -e "$gop_framework^{commit}" 2>/dev/null || git -C "$gop" fetch --quiet origin "$gop_framework"
    git -C "$gop" checkout --quiet --detach "$gop_framework"
    say "Display driver: the framework's revision $gop_framework (SURFACE_GOP=old builds $GOP_REVISION, as every device run so far)"
else
git -C "$gop" cat-file -e "$GOP_REVISION^{commit}" 2>/dev/null || git -C "$gop" fetch --quiet origin "$GOP_REVISION"
git -C "$gop" checkout --quiet --detach "$GOP_REVISION"
# Every build step of the framework brings each component without local changes back to the framework's own revision (its
# scripts/unixnu/feeds.py, update_submodules: git submodule update), which undid the line above in the first local build of the new
# framework (2026-12-25; the display step then met revision c24022f). Git's own setting for a submodule that is not to be moved keeps
# it; it is set here, after the component exists, because the same setting would also keep a new checkout from fetching it.
git -C UniXNU config submodule.drivers/GopFramebuffer.update none
fi
# The display step comes late in the kernel build: see now, in a second, that every change this port makes to the driver fits it.
python3 UniXNU-surface-pro-12in-2nd/tests/display-fit.py "$gop"
# The kernel's link cannot leave a weak import undefined, and it is the build's last step: see now that the CPU driver's all have a definition.
python3 UniXNU-surface-pro-12in-2nd/tests/weak-imports.py UniXNU "$armcpu"
(cd UniXNU && ./unixnu build kernel --skip-prelink)

say "Prelink the kernel and extensions"
(cd UniXNU && ./unixnu build prelink)
python3 - "$UNIXNU_OUT_DIR/kernel/kernel.json" <<'PY'
import json
import sys
with open(sys.argv[1]) as stream:
    report = json.load(stream)
needed = {'com.apple.iokit.IOStorageFamily', 'com.apple.filesystems.apfs',
          'com.apple.iokit.IOSurface', 'com.apple.iokit.IOMobileGraphicsFamily',
          'com.apple.driver.AppleUSBAudio', 'com.apple.iokit.IOAudioFamily'}
if (not report.get('mapping_complete') or report.get('missing') or report.get('stubbed')
        or not needed.issubset(report['closure'])):
    raise SystemExit('Incomplete System/Data fileset prelink')
PY

say "Build UniXNU.efi and DarwinBoot.efi"
python3 UniXNU-surface-pro-12in-2nd/tools/patch-loader.py UniXNU
(cd UniXNU && ./unixnu build package --target RELEASE)
as_pinned "$UNIXNU_OUT_DIR/tree/drivers/DarwinBoot"
python3 UniXNU-surface-pro-12in-2nd/tools/patch-darwinboot-el2.py --driver-dir "$UNIXNU_OUT_DIR/tree/drivers/DarwinBoot"
TARGET=RELEASE \
UNIXNU_EDK2="$UNIXNU_OUT_DIR/tree/refer/edk2" \
CONF_PATH="$UNIXNU_OUT_DIR/package/Build/Conf" \
CLANG_BIN="$UNIXNU_OUT_DIR/toolchain/" \
JOBS="$(sysctl -n hw.ncpu)" \
bash "$UNIXNU_OUT_DIR/tree/scripts/build-darwinboot.sh"
fi

# This machine's own identity for macOS (serial number, board number, network identifier, chip number): made once, random, private
# to this computer; the kernel uses the first three only in a menu entry with the switch "id". A file made before 2026-12-28 has no
# chip number and is kept so (tools/make-identity.py says why). The bundle then holds it: do not upload the bundle.
python3 UniXNU-surface-pro-12in-2nd/tools/make-identity.py "$WORK/private/identity.env"

data_seed="$RUNNER_TEMP/yoga-data.dbr"
if [[ -f "$WORK/private/account-data.dbr" ]]; then
    # Made by tools/add-macos-account.py: the same first-install volume with the owner's account in it.
    data_seed="$WORK/private/account-data.dbr"
    say "Use the Data volume with your account ($data_seed). The bundle then holds that account's password: do not upload it"
fi

# What the next step of the port has to know about this build; it comes back with the logs. Not worth failing for.
room="$(python3 UniXNU-surface-pro-12in-2nd/tools/kernel-room.py "$UNIXNU_OUT_DIR/kernel/kernel.macho" || echo '{}')"
[[ -n "$room" ]] || room='{}'
build_note="{\"revision\": \"$(git -C "$DEVICE" rev-parse HEAD)\", \"room\": $room}"
echo "$build_note"

# SURFACE_SECUREBOOT=1 (not the default): a bundle that also starts with Secure Boot on, so that the red bar goes. The two
# UEFI programs get the owner's own signature (the key is made once and stays in $WORK/private/secureboot; it is never put
# into the bundle), and the Microsoft-signed shim is fetched to start them. Nothing changes on a disk until the bundle is
# written there, and such a bundle starts with Secure Boot off as before. tools/sign-boot.py says what the key can do.
loader_efi="$UNIXNU_OUT_DIR/package/Build/Out/AARCH64-RELEASE/UniXNU.efi"
second_efi="$UNIXNU_OUT_DIR/tree/build/DarwinBoot/RELEASE_CLANGPDB/AARCH64/DarwinBoot.efi"
secure_boot=""
if [[ "${SURFACE_SECUREBOOT:-0}" == 1 ]]; then
    say "Sign the loader and DarwinBoot.efi with your own key, for a start with Secure Boot on"
    secure_boot="$RUNNER_TEMP/secure-boot"
    rm -rf "$secure_boot"
    mkdir -p "$secure_boot"
    python3 UniXNU-surface-pro-12in-2nd/tools/sign-boot.py key "$WORK/private/secureboot"
    python3 UniXNU-surface-pro-12in-2nd/tools/fetch-shim.py "$secure_boot" --cache "$WORK/cache/shim"
    python3 UniXNU-surface-pro-12in-2nd/tools/sign-boot.py sign "$WORK/private/secureboot" "$loader_efi" "$secure_boot/grubaa64.efi" unixnu-surface
    python3 UniXNU-surface-pro-12in-2nd/tools/sign-boot.py sign "$WORK/private/secureboot" "$second_efi" "$secure_boot/DarwinBoot.efi" darwinboot-surface
    cp "$WORK/private/secureboot/mok.cer" "$secure_boot/mok.cer"
    loader_efi="$secure_boot/grubaa64.efi"
    second_efi="$secure_boot/DarwinBoot.efi"
fi

say "Seal and verify the USB root loader bundle"
rm -rf stage1-out
python3 UniXNU-surface-pro-12in-2nd/tools/pack-stage1-esp.py \
    --unixnu-root UniXNU \
    --device-root UniXNU-surface-pro-12in-2nd \
    --unixnu-efi "$loader_efi" \
    --darwinboot-efi "$second_efi" \
    ${secure_boot:+--secure-boot "$secure_boot"} \
    --kernel "$UNIXNU_OUT_DIR/kernel/kernel.macho" \
    --root-policies "$UNIXNU_OUT_DIR/tree/build/sheng-source-storage/root-policies.bin" \
    --data-seed "$data_seed" \
    --identity "$WORK/private/identity.env" \
    --wireless-fw "$RUNNER_TEMP/wireless-fw.img" \
    --build-note "$build_note" \
    --trust-cache "$RUNNER_TEMP/yoga-owner.trustcache" \
    --gpu-addon "$RUNNER_TEMP/yoga-gpuaddon.bin" \
    --output-dir stage1-out

mkdir -p "$OUT_DIR"
target="$OUT_DIR/$BUNDLE_NAME"
[[ -f "$target" ]] && mv -f "$target" "$OUT_DIR/${BUNDLE_NAME%.zip}-previous.zip"
cp "stage1-out/$BUNDLE_NAME" "$target"
say "Done"
echo "device repository : $(git -C "$DEVICE" rev-parse HEAD)"
echo "bundle            : $target"
echo "sha256            : $(shasum -a 256 "$target" | cut -d' ' -f1)"
echo "build log         : $LOG"
echo
echo "Next, with the T7 attached to this Mac (the tool finds the disk it made by its layout; no disk number is needed):"
echo "  sudo python3 $DEVICE/tools/make-surface-usb-disk.py --update-loader --bundle $target"
}

main "$@"
