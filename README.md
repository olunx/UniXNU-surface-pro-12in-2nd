# macOS on the Surface Pro 12-inch (2nd Edition)

**English** | [简体中文](README.zh-CN.md)

An experimental port of macOS 27.3 (`26C5035r`) to the **Microsoft Surface Pro 12-inch 2nd Edition**, model 2150 (5G for Business), Snapdragon X2 Plus `X2P-42-100` (Kalambo), built on [UniXNU](https://github.com/UniXNU/UniXNU). The system runs on the machine itself: the stock Surface UEFI starts the UniXNU loader from an external USB disk, and the loader starts Apple's open-source XNU kernel. No virtual machine and no remote desktop are involved.

**Where it stands (2026-12-22).** The machine boots to the macOS desktop in about 55 seconds with GPU acceleration, the keyboard cover, the touchpad, the touchscreen, the battery gauge, 5G data and sleep. Wi‑Fi, Bluetooth, sound and web pages in Safari do not work yet. **It is not usable for daily work, and it is not an installer.**

| | |
| --- | --- |
| Last build run on the device | `a53d4dc` (branch `drivers`) |
| Newest code | branch `drivers`; what it adds over that build is marked 🧪 below |
| Verified machines | one: the owner's model 2150, 16 GB / 512 GB, firmware 10.5150.155 |
| Internal disk | not used and not written; Windows stays as it is |

Every line of status below comes from the owner's boots of that one machine. The log of each claim is in [porting.toml](porting.toml).

## Contents

- [Driver status](#driver-status): [layer 1, it works](#layer-1-it-works) and [layer 2, it works well](#layer-2-it-works-well)
- [Hardware](#hardware)
- [How it boots](#how-it-boots)
- [Build and run](#build-and-run)
- [Boot menu](#boot-menu)
- [Known problems](#known-problems)
- [What is next](#what-is-next)
- [Repository layout](#repository-layout)
- [What this repository does not contain](#what-this-repository-does-not-contain)
- [Risks](#risks)
- [Credits and licences](#credits-and-licences)

## Driver status

| Mark | Meaning |
| :-: | --- |
| ✅ | Works, seen on the device |
| 🟡 | Works in part |
| 🧪 | Written and passes its simulated tests; not yet run on the device |
| ❌ | Does not work yet |
| ⬜ | Not started |
| ⏸ | Tried and set aside |

### Layer 1: it works

Whether the hardware does its basic job under macOS at all.

| Subsystem | Hardware | Status | Seen on the device |
| --- | --- | :-: | --- |
| Boot chain | Stock Surface UEFI, Secure Boot off | ✅ | UniXNU menu, DarwinBoot, XNU. The firmware hands over at EL2; the kernel runs at EL1 |
| CPU | 6 Oryon cores | ✅ | All six cores run. Interrupt controller (GICv3/v4) and timer work |
| Memory | 16 GB LPDDR5X | 🟡 | macOS uses a 6 GiB window of the 16 GiB |
| Display | 12" 2196×1464 panel | ✅ | Picture through the firmware's frame buffer; other resolutions can be chosen in System Settings |
| High-density (2x) modes | 220 dots per inch | 🟡 | macOS is told the panel's density: the default is the 2x mode, 1098×732 points, sharp (build `a53d4dc`). The sizes in between come as plain modes and are blurred. The newest code can tell macOS a larger panel, so that it draws sharp at "looks like 1280×853" and the copy reduces each frame (menu entry 7) 🧪 |
| Brightness | Backlight on the power chip's pulse-width output | 🧪 | The output was found and is this side's to write (build `a53d4dc`), but the driver's own check turned it down. Corrected in the newest code: slider and keys through a service for macOS, and a `sysctl` (menu entries 3 and 4) |
| GPU | Adreno X2-45 | ✅ | Metal acceleration for the desktop; a hung GPU is restarted within 3 seconds |
| System disk | External USB disk (Samsung T7) | ✅ | System and Data volume on the disk; settings and files survive a restart. USB 2 speed only |
| Internal disk | 512 GB UFS | 🟡 | Read-only test passed (511 GB seen, about 1.97 GB/s). Not used for the system |
| USB | USB-C ports | 🟡 | USB 2: disk, mouse, dock work. USB 3 never linked ⏸ |
| Keyboard cover | Surface keyboard through SAM | ✅ | Typing, boot menu keys |
| Touchpad | Keyboard cover touchpad | ✅ | Pointer, tap, press, press-and-drag, two-finger scroll; the Trackpad pane appears in System Settings |
| Touchscreen | I2C-HID | 🟡 | One finger, as a pointer. No multi-touch |
| Battery | Through SAM | ✅ | Charge level and charging state in the menu bar |
| Shutdown, restart | | ✅ | From the Apple menu |
| Sleep | | ✅ | In the main entry. Sleeps from the Apple menu, by the power key and by closing the cover; wakes by the power key and by opening the cover (build `a53d4dc`). After a wake the pointer stood still until the pad was pressed; the newest code sets the pad up again 🧪. Waking by a touch is not confirmed |
| Clock | Firmware clock | ✅ | Time is right after boot; the time zone is chosen by hand once |
| Login | | ✅ | Automatic login with an account made at build time |
| 5G | Snapdragon X65 on PCIe (MHI, MBIM) | ✅ | Registers, connects, macOS uses it as a network interface. Off unless a 5G menu entry is chosen; no connection when roaming unless the owner turns it on |
| 5G menu bar tool | `package/cell-menu` | ✅ | State, signal and usage; the switches for mobile data and roaming ask for the administrator password |
| Wi‑Fi | FastConnect 7800 | ❌ | The card's firmware runs and the driver finds networks; macOS does not join one |
| Bluetooth | FastConnect 7800 | ❌ | The chip's firmware runs; the system's Bluetooth service never opens it. The newest code builds the service for this controller with UniXNU's QcaBluetooth component 🧪 |
| Sound | Audio processor, speaker amplifiers | ❌ | The secure world accepts the audio processor's firmware and starts it; the processor does not report that it runs. The newest code also asks for its bus 🧪 |
| Safari | | ❌ | Starts; every page process is ended at one labelled trap (`brk 0xbb08`) in a system library. The system's own crash report never reached the log, because the excerpt watched the wrong write path; corrected in the newest code 🧪 |

### Layer 2: it works well

Speed, heat, battery life and finish, for what already works in layer 1.

| Item | Status | Where it stands |
| --- | :-: | --- |
| GPU from the start of boot | ✅ | Desktop after about 55 s instead of about 86 s; no more "WindowServer quit unexpectedly" dialog. The default |
| GPU frequency | 🟡 | 410 MHz by default. 410 to 760 MHz by load passed its test (`surface-gpu-opp=3`: no hang, 70 °C at most); not yet the default |
| GPU hang recovery | ✅ | Restart within 3 seconds, the desktop stays |
| Whole-screen flashing with several windows | ✅ | Gone |
| Sharpness of scaled resolutions | 🟡 | A size chosen in System Settings is drawn at its own size and stretched. Menu entry 7 is the sharp way to a smaller size; it reduces every frame on the CPU, about 16 ms a frame on the build host |
| Menu bar height | 🧪 | Changed to fit this panel; no report yet |
| CPU frequency | 🟡 | The cores run at the 3.9 GHz the firmware leaves them at. No scaling |
| CPU idle states | ⬜ | Six cores at full frequency all the time: the main cause of heat and battery drain |
| Memory above 6 GiB | ❌ | A 14 GiB window was tried and is unreliable |
| System disk speed | ❌ | About 18 MB/s on USB 2, which is why booting is slow. USB 3 ⏸; moving the system to the internal disk is the plan |
| 5G background traffic | ✅ | The interface is marked as metered; system traffic dropped to a small fraction |
| Touchscreen multi-touch | ⬜ | |
| Sleep power | ⬜ | After sleep works at all |
| External display | ⬜ | USB-C DisplayPort |
| Cameras | ⬜ | Not needed for now |

## Hardware

| Component | Surface Pro 12-inch 2nd Edition (2150) |
| --- | --- |
| SoC | Snapdragon X2 Plus `X2P-42-100` (Kalambo): the Glymur platform with only CPU cluster 1 enabled, 6 Oryon cores |
| Memory | 16 GiB LPDDR5X |
| Storage | 512 GB UFS |
| GPU | Adreno X2-45 |
| Wi‑Fi / Bluetooth | FastConnect 7800, PCI `17cb:1107` |
| Modem | Snapdragon X65 on PCIe, PCI `17cb:0308` |
| Display | 12-inch 2196×1464, through the stock UEFI GOP |
| Keyboard, touchpad, battery | Surface Aggregator Module (SAM) |
| Firmware | Stock Surface UEFI 10.5150.155 (2026-11-05) |

The values come from the ACPI tables and a Windows inventory of the owner's machine, and agree with mainline Linux `glymur.dtsi` and `kalambo.dtsi`. No other port for an X2-series machine was known when this one started.

## How it boots

```
Surface UEFI (Secure Boot off)  →  UniXNU.efi (menu)  →  DarwinBoot.efi  →  XNU kernel  →  macOS 27.3
```

Everything is on one external USB disk, which `tools/make-surface-usb-disk.py` lays out:

| Partition | Holds |
| --- | --- |
| 1 | EFI system partition: loader, kernel, boot menu |
| 2 | The macOS system images, read by sector number |
| 3, 4 | Boot logs (the last 64 boots) and the wireless firmware |
| 5 | The macOS Data volume |

Updating the loader and kernel (`--update-loader`) leaves partitions 2 to 5 alone, so the installed system, the saved data and the logs stay.

## Build and run

This needs a Mac with Xcode, an external USB disk that will be erased, and the Surface with Secure Boot off and its BitLocker recovery key saved. Nothing is prebuilt: the build takes the macOS images from Apple's own restore image on your Mac.

```sh
mkdir -p ~/surface-macos-build && cd ~/surface-macos-build
git clone https://github.com/olunx/UniXNU-surface-pro-12in-2nd
UniXNU-surface-pro-12in-2nd/tools/build-local.sh --check           # says what is missing, changes nothing
UniXNU-surface-pro-12in-2nd/tools/build-local.sh --install-tools   # Homebrew packages and the Rust toolchain
UniXNU-surface-pro-12in-2nd/tools/build-local.sh                   # build
```

The build ends by printing `device repository : <commit>` and the command that writes the result to the disk.

```sh
# First time: the disk is ERASED. --list shows the external disks.
sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py \
    --ipsw UniversalMac_27.3_26C5035r_Restore.ipsw --bundle bundles/surface-pro-12in-2nd-usb-root-esp.zip --disk diskN

# After every later build: loader and kernel only. Data and logs stay.
sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py \
    --update-loader --bundle bundles/surface-pro-12in-2nd-usb-root-esp.zip

# The logs of all boots on the disk, as one zip file.
sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py --dump-log surface-logs.zip
```

`--new-data` starts the Data volume over and drops everything saved in it. Leave it out when updating.

The checks that run without the device:

```sh
python3 tests/boot-args.py
python3 tests/kernel-patches.py <UniXNU checkout> <XNU checkout>
python3 <UniXNU checkout>/scripts/porting-record.py check --device .
```

## Boot menu

A number key starts an entry at once. With no key, the first entry starts.

| Key | Entry |
| :-: | --- |
| none | Main: everything that has been shown to work, sleep included |
| 2 | Main with a 5G data connection (**uses the SIM's data plan**) |
| 3 | Under test: Wi‑Fi, 5G, Bluetooth, sound and brightness together (**uses the SIM's data plan**) |
| 4 | Under test, alone: screen brightness |
| 5 | Under test, alone: audio processor |
| 6 | Way back: no sleep |
| 7 | Under test: sharp at a smaller size (looks like 1280×853) |

The menu holds only what is in use. Every other switch is still in the code and can be tried without a rebuild: `make-surface-usb-disk.py --update-loader --args "surface-gpu-opp=3"` adds arguments to every entry; [boot-menu.toml](boot-menu.toml) lists them. Each driver sits behind its own switch, `surface-<name>=N` or the list `surface-on=wifi:4,bt:2`.

## Known problems

- Booting is slow, because the system disk runs at USB 2 speed.
- The case gets warm and the battery drains fast: the cores never slow down or idle.
- Safari cannot show a page.
- The location service stops once at every boot.
- A thin band of wrong pixels sometimes shows at the top edge of the screen.
- 5G: macOS downloads in the background. Switch mobile data off, or shut down, when it is not needed.

## What is next

Layer 1 first, in this order: web pages in Safari, sound, Wi‑Fi, Bluetooth, brightness and the sharp smaller size, and sleep's remaining parts (the touchpad after a wake, waking by a touch, sleep with a radio on).

Then layer 2: the system on the internal disk for speed (this erases Windows and waits for the owner's backup and explicit go-ahead), CPU idle states, multi-touch, more memory, an external display, the cameras.

## Repository layout

| Path | Holds |
| --- | --- |
| `board.toml`, `boot-menu.toml` | Board identity, default boot arguments, the menu |
| `dts/`, `configs/` | Device tree and build configuration |
| `package/yoga-usb/` | The drivers: `Surface*.cpp` and `surface_*.c` are this board's; `Yoga*` files come from the X1E baseline |
| `package/snap-i2c/`, `snap-touchpad/`, `wcn/`, `qbt/`, `yoga-cdc/` | Touchscreen, touchpad, wireless firmware loading, Bluetooth transport, USB console |
| `package/cell-menu/` | The 5G menu bar tool (Swift) |
| `patches/` | Changes to XNU, ArmCpu, the GPU drivers and Mesa |
| `tools/` | Build, disk and log tools |
| `tests/` | Simulated tests of the drivers and checks of the boot arguments and patches |
| `porting.toml` | The record of every round and every boot |
| `AGENTS.md` | Working rules for this repository |

## What this repository does not contain

- No macOS images, Apple binaries or prebuilt kernels. The build reads Apple's restore image on your own Mac.
- No vendor firmware. The Wi‑Fi and Bluetooth firmware is fetched from linux-firmware at build time, pinned by SHA-256. The audio firmware exists only in each machine's own Windows driver package and is read from your own export.
- No keys, device identifiers or raw logs.
- No changed Apple program. One is made at build time, on your Mac, from your system image: a copy of the Bluetooth daemon with its controller routing changed, by UniXNU's QcaBluetooth component (`tools/build-bluetooth-service.py`). The owner decided on this one exception to the rule of leaving Apple's programs alone; it runs only in a menu entry that asks for it.

A built bundle holds the account you made and firmware that may not be passed on. Keep it to yourself.

## Risks

- This is a research port of one machine. It can hang, restart, run hot and lose the data on its Data volume.
- Do not run it on another model. Register addresses and power settings here are this board's.
- Turning Secure Boot off makes Windows ask for the BitLocker recovery key. Save the key first.
- Nothing here writes to the internal disk today. The planned install to the internal disk will erase Windows.
- A 5G data connection costs what your plan charges, and more when roaming.
- Ask Microsoft about your warranty before changing how the machine boots.
- Apple's software licence allows macOS only on Apple-branded hardware. Check what applies to you; this is not legal advice.

## Credits and licences

- [UniXNU](https://github.com/UniXNU/UniXNU): the loader, the boot chain and the framework this port stands on.
- [ccmd16/UniXNU-yoga-slim7x](https://github.com/ccmd16/UniXNU-yoga-slim7x): forked at `2ad5ffd`. The X1E baseline (boot chain, patches, package sources, CI) is that project's work; files keep their `yoga` names where they started there.
- UniXNU-sheng (the OnePlus tablet port): the reference for Wi‑Fi, Bluetooth and sleep.
- Mainline Linux (`glymur.dtsi`, `kalambo.dtsi`, the Surface Aggregator, Adreno, MHI and ath12k drivers) and Omarchy's device tree for this machine: the hardware descriptions.
- Mesa (Turnip): the GPU's user-space driver.
- [Snapintosh](https://github.com/Snapintosh): read for comparison on the X2 GPU.

Files carry their own licence headers, and inherited packages keep their `LICENSE` files. This project is independent and has no connection to Apple, Microsoft or Qualcomm. Everything is provided as it is, with no warranty.
