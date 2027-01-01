# macOS on the Surface Pro 12-inch (2nd Edition)

**English** | [简体中文](README.zh-CN.md)

An experimental port of macOS 27.3.1 to the **Microsoft Surface Pro 12-inch 2nd Edition** (model 2150, the 5G business model, Snapdragon X2 Plus `X2P-42-100`), built on [UniXNU](https://github.com/UniXNU/UniXNU). The system runs on the machine itself: the stock Surface UEFI starts the UniXNU loader from an external USB disk, and the loader starts Apple's open-source XNU kernel. It is not a virtual machine and not a remote desktop.

Read these three parts first; the rest is reference:

1. [Where it stands](#where-it-stands): which hardware works, which optimisations are done
2. [If you want to develop](#if-you-want-to-develop)
3. [If you want to run it on your own machine](#if-you-want-to-run-it-on-your-own-machine)

## Where it stands

**2026-12-31: usable every day, with the system on an external USB disk.** The desktop is there in about 55 seconds; the display, keyboard cover, touchpad, touch screen, Wi‑Fi (6 GHz too), Bluetooth, 5G, sound, microphones, sleep, the Apple account, location, AirDrop, the cameras, both volume buttons, the on-screen keyboard, automatic brightness and automatic rotation all work. What passed is in the everyday entry now (run on `ff69f2d`). Next: the system on the internal disk beside Windows, whose read-only checks have passed and which waits for the owner's word; the external display's first two steps have passed (`fc58fa2`), the third (lighting it) has the link up to the display (`c1fcf88`) and a test picture with colours arriving frame after frame (`67522b4`); on `1cd2d8c` the display switches its backlight on and shows no picture (what arrives differs at every frame, most likely a pixel clock at half of what was assumed), on `82584c4` the external display shows a picture ✅ (the controller's own chequered test picture, sharp and whole at 2560 x 1440 and 3840 x 2160; not the macOS desktop yet), and the fourth (a second screen for macOS) is not written. Pulling a display's cable no longer logs the desktop out (`166b8a6`). Wi‑Fi joins by itself after a start (`e594385`). Bluetooth works again (`9a64e02`; builds `9366261` to `e594385` had none in macOS, and so no AirDrop). After that: USB 3, hardware video decoding and battery life; 90 Hz did not come in six rounds and is set aside.

| | |
| --- | --- |
| System | macOS 27.3.1 (26C91). A disk with the older 27.3 beta cannot be updated with it; it has to be made anew |
| Last build run on the machine | `5070e15` (2027-01-01). What is marked 🧪 is written and has not run on the machine |
| Branches | The code of `main` is `5070e15`, the last build run on the machine; what `dev` has after it is marked 🧪 and has not been built |
| Machines verified | One: a 2150, 16 GB / 512 GB, firmware 10.5150.155 |
| Where the system lives | An external USB disk. The internal disk is not used and not written; Windows stays as it is |
| What this is not | Not an installer, no prebuilt package, and it does not work on another model |

✅ works　🟡 works in part　🧪 written, not yet run on the machine　⬜ not started　❌ will not be done

### Hardware

| Part | | In one line |
| --- | :-: | --- |
| Boot | ✅ | Stock UEFI (Secure Boot off) → UniXNU → XNU |
| Processor | ✅ | All 6 cores run |
| Memory | ✅ | 14 GB of the 16 GB are used |
| Screen | ✅ | 2196×1464, sharp, a choice of sizes, upright by hand; 60 Hz |
| Brightness | ✅ | Control Centre and the keyboard's brightness keys |
| GPU | ✅ | Metal acceleration on the desktop (translated to Vulkan); a hung GPU is restarted within 3 seconds |
| System disk | ✅ | An external USB disk or stick, at USB 3 speed |
| Internal disk | 🟡 | Read only so far: it reads, and the two partitions the owner made for this port are found; never written, not the system disk |
| USB | 🟡 | USB 2 disks, mice and docks work; a USB 3 device plugged in while running gets USB 2 speed only. Handed to macOS's own USB driver by a command, the port without the system disk brought a stick up at USB 3 (5 Gbit/s), read and written (run on `2dcf9b2`), and a sleep while it is handed over is fine (`a042203`); not the default yet |
| Keyboard cover, touchpad | ✅ | Typing, tap, drag, two-finger scroll |
| Touch screen | ✅ | Up to 8 fingers: scroll, zoom, switch desktops |
| Battery | ✅ | Charge and charging state in the menu bar |
| Shut down, restart, sleep | ✅ | Sleep by the cover, the power key or the Apple menu; wake by a key or the cover |
| Wi‑Fi | 🟡 | Joins networks and carries traffic, open networks with a sign-in page included; the list of networks is right; 6 GHz is listed and joined (WPA3, run on `2dcf9b2`); a phone's hotspot shows in the menu bar's list only |
| Bluetooth | 🟡 | Works: on `9a64e02` macOS has Bluetooth again and AirDrop finds the other side (builds `9366261` to `e594385` had none); a Bluetooth mouse works, keyboards, audio and file transfer have not been tried |
| 5G | ✅ | Online, with a menu bar switch and data counters; no roaming by default |
| Sound, microphones | ✅ | Speakers and both microphones |
| Cameras | ✅ | Preview and recording work in QuickTime and Photo Booth, both the right way up; in the start that draws with native Metal Photo Booth opens too (run on `2dcf9b2`); the white strip at its bottom is Photo Booth's own row of the pictures taken before, not a fault |
| Volume buttons | ✅ | Volume up and volume down work |
| Auto brightness, auto rotation | ✅ | Both work (run on `a042203`, the owner's word): the brightness follows the light around, and the picture turns when the machine is stood on its side and back when it is put down; the menu bar tool can lock the turning. In every entry since `ff69f2d` (turning and automatic brightness were right in that build's everyday entry) |
| External display | 🟡 | Two of four steps pass (run on `fc58fa2` and `166b8a6`): the display is seen as it is plugged in, and its abilities and identity are read (Studio Display, 4 lanes, 3840 x 2160 at 60 Hz). The third (light it) ran to its end on `c1fcf88`: the PLL locks, the link trains at the first try, the display itself reports that it receives a picture, and its screen stays dark. `67522b4` showed that what is sent is not black (the display's own sums over a frame prove a picture with colours arrives, frame after frame), on `1cd2d8c` the display switches its backlight on and shows no picture: what arrives is different at every frame and comes at 30 frames a second. Laid beside the built-in screen's setting, the likeliest cause is a pixel clock at half of what was assumed; **On `82584c4` the external display shows a picture ✅**: the controller's own chequered test picture on the Studio Display, sharp and whole at 2560 x 1440 and at 3840 x 2160 (60 Hz). Two things were found on the way: at 5.4 Gbit/s this chip's PHY gives the pixel clock 675 MHz, not the 1350 MHz Linux has; and link training needs to be given time. The fourth (a second screen for macOS) has three parts: the first passed on `8f9c9e2` ✅, the picture comes from the display processor (the way the built-in screen's does, through blocks that screen does not use), one colour at 60 frames a second with the built-in screen undisturbed; the second passed on `47be918` ✅: colour bars held in memory are shown at 3840 x 2160 and 60 frames a second, and the display's own sums prove that every pixel arrives as written; the third passed on `85d1f10` ✅: macOS takes the Studio Display as a second screen and extends the desktop onto it at 3840 x 2160, 13 minutes without losing the link or an error. The pale colours are found and the default is right now (macOS draws this screen in half-float frames that are already encoded, and they were brightened once more; the owner confirmed it with the switch). Pulling the cable and plugging it in again works too (`6c6289b`). A frame is now copied by four threads, 10 to 12 ms instead of 22 to 26 (`71230b7` on the machine; the owner: smoother than before). A start with the display plugged in works too (`5070e15`: both USB ports are asked which has the system disk, 0.12 s more), and the screen comes up by itself |
| Hardware video decoding | 🟡 | The video unit starts and decodes a built-in picture right; playback is still decoded by the processor |
| 90 Hz | 🟡 | The panel can do it, but six runs and more than twenty timings did not bring a picture at 90 Hz; set aside, the trial switch stays |

### System features

| Feature | | In one line |
| --- | :-: | --- |
| Login, Safari, clock | ✅ | Logs in by itself; web pages work |
| Apple account | ✅ | Signing in works (iCloud and so on) |
| Location | ✅ | Apple Maps finds the machine |
| AirDrop | 🟡 | Files go both ways with an iPhone with Wi‑Fi left or a router on channel 149; on other channels the two do not see each other yet |
| On-screen keyboard | ✅ | Apple's own Accessibility Keyboard: switched in the menu bar tool on the desktop, by itself at the login window and on the lock screen while no keyboard is there |
| Restart to Windows | ✅ | Key 3 in the boot menu, or one command; for one start only |
| Apple Music's own player | ❌ | Would need a forged Apple device attestation, which this project does not do; music.apple.com in a browser works |

### Optimisation

| Item | | In one line |
| --- | :-: | --- |
| Start-up time | ✅ | About 55 seconds to the desktop (86 before); with the faster disk reads the login window is another 5 seconds earlier |
| System disk reads | ✅ | The data of a read goes into ordinary memory and a command reads up to 128 KiB: the system gets 60 to 73 MB/s where it had about 35 |
| GPU frequency | 🟡 | Follows the load between 410 and 760 MHz |
| The chip's system cache for the GPU | ✅ | In use |
| Processor at rest | ✅ | Idle cores go to a retention state: about 1 W less with the screen on and nothing to do |
| Processor speed following the load | ✅ | Down to its lowest step at rest, up to the firmware's 3.9 GHz under load; smooth and not hot |
| 14 GB of memory | ✅ | The default |
| 5G background traffic | ✅ | The interface is marked as metered; background downloads are a fraction of before |
| Sleep power | 🟡 | About 3.4 W with the cover closed (4 before): the level that stops the screen for a sleep is the default; level 3, which also switches off the GPU, USB and the system disk's link, is the default of every entry (since `ff69f2d`; of the start under test alone before): seven sleeps all woke as they should, and 4.3 hours of sleep in a row measured about 2.9 W; the chip's own deep sleep needs the system on the internal disk |
| Native Metal (no Vulkan in between) | 🟡 | Not garbled, as smooth as the everyday entry or smoother; both entries draw with it (the everyday one since `ff69f2d`); `surface-metal=0` is Turnip again |
| On the internal disk beside Windows | 🧪 | Written; its read-only checks (partitions, room, reading, reading after a sleep) passed on the machine; the write switch is locked until the owner's word |
| Starting with Secure Boot on (no red lock) | 🧪 | Written, off by default |

### Known problems

- Short battery life: 3 to 4 W asleep with the cover closed; the chip does not reach its deep sleep yet.
- 5G: macOS downloads in the background. Switch mobile data off when you do not need it, or shut down.
- With Secure Boot off, every start of Windows asks for the BitLocker recovery key.
- The smaller faults (the hotspot in the Wi‑Fi list, AirDrop's channels) are in the detailed status.

The detail and the switch of every item are in the [detailed status](docs/status.md); which build, which start and what the log showed are in [porting.toml](porting.toml).

## If you want to develop

**What you need.** A Mac with Xcode. Without this Surface you can still change code and run the host tests; running it needs a machine of the same model.

**Read first.** [AGENTS.md](AGENTS.md) (how work is done here) and [porting.toml](porting.toml) (the record of every change and every start of the machine).

**Branches.**

| Branch | For |
| --- | --- |
| `dev` | Daily work; every attempt is pushed here |
| `main` | The main line: what is done is merged here. Last merged on 2027-01-01 (`5070e15`, which ran); what is not in the everyday entry yet is in the start without a key only |

There are these two branches and no others.

**Get the code and build.** The repository has no prebuilt output; the build takes the system from Apple's restore image on your Mac.

```sh
mkdir -p ~/surface-macos-build && cd ~/surface-macos-build
git clone https://github.com/olunx/UniXNU-surface-pro-12in-2nd
UniXNU-surface-pro-12in-2nd/tools/build-local.sh --check           # only says what is missing, changes nothing
UniXNU-surface-pro-12in-2nd/tools/build-local.sh --install-tools   # installs Homebrew packages and the Rust toolchain
UniXNU-surface-pro-12in-2nd/tools/build-local.sh                   # builds
```

**Checks that need no machine.**

```sh
python3 tests/boot-args.py                                   # the boot arguments' length and switches
sh tests/usb-hid.sh                                          # the drivers' host tests are in tests/; the compile command is each file's second line
python3 <UniXNU directory>/scripts/porting-record.py check --device .   # does the record keep up with the code
```

**Where the code is.**

| Path | Holds |
| --- | --- |
| `board.toml`, `boot-menu.toml` | Board identity, default boot arguments, the menu |
| `dts/`, `configs/` | Device tree and build configuration |
| `package/yoga-usb/` | The drivers: `Surface*.cpp` and `surface_*.c` are this board's; `Yoga*` files come from the X1E baseline |
| `package/snap-i2c/`, `snap-touchpad/`, `wcn/`, `qbt/`, `yoga-cdc/` | Touchscreen, touchpad, wireless firmware loading, Bluetooth transport, USB console |
| `package/cell-menu/` | The 5G menu bar tool (Swift); beside ErhaiStatus (`tools/build-cell-menu.py`) it is built without a menu |
| `patches/` | Changes to XNU, ArmCpu, the GPU drivers and Mesa |
| `tools/` | Build, disk and log tools |
| `tests/` | Simulated tests of the drivers and checks of the boot arguments and patches |
| `porting.toml` | The record of every round and every boot |
| `AGENTS.md` | Working rules for this repository |

**Rules when changing code.**

- Every new function has a switch, written in a list like `surface-on=wifi:4,bt:2` or as `surface-<name>=N`; the switches are listed at the top of [boot-menu.toml](boot-menu.toml).
- What is decided without hardware goes into a header, with a host test.
- A change to the code comes with its entry in the matching area of `porting.toml`.
- Apple's programs are not disassembled and not modified (the one exception is under "Changes to Apple's own programs and services" below); the internal disk is not written; keys, device identifiers, raw logs and vendor firmware stay out of the repository.
- Changes under test are collected into one batch, in the entry that starts without a key, and tested in one start.

**Running it and getting logs.** Steps 3 to 6 of the next part. The log of every start stays on the disk (the last 64), and `--dump-log` exports them all.

**What is next.** The internal disk (at the owner's word); the external display's first two steps on the machine again; the USB ports with macOS's own driver by default; the external display's last two steps; the second half of hardware video decoding; the red lock; the chip's deep sleep. The order and where each stands: [detailed status](docs/status.md#what-is-next).

## If you want to run it on your own machine

**Three things first.**

- It has been verified on **one model only: the 2150 (Surface Pro 12-inch 2nd Edition, 5G)**. Do not try another model: the register addresses and power settings belong to this board alone.
- It is not an installer. The system goes onto an **external USB disk** and starts from it; the internal disk and Windows are left alone.
- You build it yourself, on a Mac with Xcode. Read the [risks](#risks) below first.

**Steps.**

1. **Prepare.** In Windows, save your BitLocker recovery key; then switch Secure Boot off in the firmware settings. Have a USB 3 external disk ready (it will be erased). On the Mac, download Apple's restore image `UniversalMac_27.3.1_26C91_Restore.ipsw`.
2. **Build.** The three commands of the part above. `--check` lists what is still missing, including the drivers to export from your own machine's Windows (the audio firmware exists only there). The build ends by printing `device repository : <commit>` and the next command.
3. **Make the disk, the first time.** Run `UniXNU-surface-pro-12in-2nd/tools/add-macos-account.py` first: it makes the account that logs in on the Surface. The disk is ERASED; `--list` shows the external disks.

   ```sh
   sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py \
       --ipsw UniversalMac_27.3.1_26C91_Restore.ipsw --bundle bundles/surface-pro-12in-2nd-usb-root-esp.zip --disk diskN
   ```

4. **Start.** Plug the disk into the Surface, switch on and start from USB. At the menu press **2** (the everyday entry); without a key the entry with everything under test starts. The account made at build time logs in by itself.
5. **Later updates.** After a new build only the loader and kernel are replaced; data and logs stay. Do not add `--new-data`: it resets the data volume.

   ```sh
   sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py \
       --update-loader --bundle bundles/surface-pro-12in-2nd-usb-root-esp.zip
   ```

   A second disk that still has an older macOS of this port can be made anew with everything saved on the present one: attach both and run the command of step 3 with `--move` in place of `--disk diskN`. The older disk is ERASED, the present one is only read.

6. **When something goes wrong.** If the desktop does not come, hold the power key to switch off, switch on and press 2. Plug the disk back into the Mac and export the logs:

   ```sh
   sudo python3 UniXNU-surface-pro-12in-2nd/tools/make-surface-usb-disk.py --dump-log surface-logs.zip
   ```

7. **Back to Windows.** Start without the disk, or press 3 in the boot menu. With Secure Boot off Windows asks for the BitLocker recovery key.

The bundle you build holds the account you made and firmware that may not be passed on: keep it to yourself and do not upload it.

## Reference

### Boot menu

A number key starts its entry at once; without a key the first entry starts.

| Key | Entry |
| :-: | --- |
| none | All of the everyday entry, and what is being tried: the external display's first step; the GPU's self-check and the look at the native Metal plugin's log are in this start only (**uses the SIM's data plan**). If no desktop comes, restart and press 2 |
| 2 | Everyday, and the way back: everything that has run on the machine (**uses the SIM's data plan**), since `ff69f2d` with native Metal, automatic brightness and rotation, 6 GHz and level 3 of the sleep |
| 3 | Windows, for this one start |

The menu holds only the entries in use. Every other switch is still in the code and can be tried without a new build: `make-surface-usb-disk.py --update-loader --args "surface-gpu-opp=3"` adds an argument to every entry.

### Hardware specification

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

### How it boots

```
Surface UEFI (Secure Boot off)  →  UniXNU.efi (menu)  →  DarwinBoot.efi  →  XNU kernel  →  macOS 27.3.1
```

Everything is on one external USB disk, which `tools/make-surface-usb-disk.py` lays out:

| Partition | Holds |
| --- | --- |
| 1 | EFI system partition: loader, kernel, boot menu |
| 2 | The macOS system images, read by sector number |
| 3, 4 | Boot logs (the last 64 boots) and the wireless firmware |
| 5 | The macOS Data volume |

Updating the loader and kernel (`--update-loader`) leaves partitions 2 to 5 alone, so the installed system, the saved data and the logs stay.

### What this repository does not contain

- No macOS images, Apple binaries or prebuilt kernels. The build reads Apple's restore image on your own Mac.
- No vendor firmware. The Wi‑Fi and Bluetooth firmware is fetched from linux-firmware at build time, pinned by SHA-256. The audio firmware exists only in each machine's own Windows driver package and is read from your own export.
- No keys, device identifiers or raw logs.
- No changed Apple program. One is made at build time, on your Mac, from your system image: a copy of the Bluetooth daemon with its controller routing changed, by UniXNU's QcaBluetooth component (`tools/build-bluetooth-service.py`). The owner decided on this one exception to the rule of leaving Apple's programs alone; it runs only in a menu entry that asks for it.

A built bundle holds the account you made and firmware that may not be passed on. Keep it to yourself.

### Changes to Apple's own programs and services

Every one is noted here, so that each can be taken out when there is a way without it. Only item 1 changes what an Apple program contains; the others keep a service from running, do its work with a program of this port's, or write settings and data files of the system.

| # | What | What is done | Why | Way back, and when it can go |
| :-: | --- | --- | --- | --- |
| 1 | `bluetoothd`, `BlueTool` | **The one Apple program whose contents are changed.** A copy of the system's `bluetoothd` with its controller routing changed, a library of this port's (`QcaBTType0.dylib`), and a `BlueTool` of its own. The kernel shows these files over `/usr/sbin` and `/usr/lib`; the originals on the system volume are untouched (`tools/build-bluetooth-service.py`, `patches/xnu/surface-addon-sbin-switch.patch`) | The system's Bluetooth service takes every controller that is not Apple's for a Broadcom part and never opens this one | `surface-sbin=0` in the boot arguments brings the original back (no Bluetooth). When the driver can make the original `bluetoothd` take this controller, or upstream has a way without a changed program |
| 2 | `mobileactivationd`, `cryptexd`, `wifip2pd` | Unchanged. The kernel does not start them (with AirDrop's `awdl=1`, which the start without a key and the everyday entry have, `wifip2pd` itself runs); the stand-in `unixnu-absentd` holds their service names and refuses every request at once (the upstream framework's way; `tools/build-absent-service.py` puts the stand-in into the bundle) | The first two want the Secure Enclave's identity and cryptex volumes, which this machine has not; while `wifip2pd` cannot start, `airportd` waits for it for ever and Wi‑Fi does nothing | With the upstream framework. This machine has no Secure Enclave, so the first two are expected to stay |
| 3 | `locationd` | Unchanged. When it ends itself again and again in the first 30 seconds (four times or more), the log job leaves it out for this start; the next start tries again (`tools/build-wifi-log.py`) | While it keeps ending, the Wi‑Fi page and its switch wait for it | `sudo launchctl enable system/com.apple.locationd`. To be removed when location works |
| 4 | System log settings | Private data switched on for the subsystems `com.apple.iconservices` and `com.apple.renderbox` (two files under `/Library/Preferences/Logging/Subsystems`) | To find why apps show no icons | Delete the two files. To be removed when that is found |
| 5 | The Spotlight, Apps and Siri AI processes | Unchanged. Ended once when the icon check is done; the system starts them again | As above | With item 4 |
| 6 | The Wi‑Fi handshake | Unchanged. Done by the bundle's own `wpa_supplicant` 2.12 (a launchd job of its own), not by the system's. The system's Wi‑Fi menu scans and joins as usual; the kernel hands the password on | The Wi‑Fi driver comes from Linux, and the handshake is left to `wpa_supplicant` as the upstream project does | Only by having the system's own handshake take over; not planned |
| 7 | The camera extension | Unchanged. An extension of this port's, whose ad hoc signature carries entitlements private to Apple, registered by a launchd job and not through the system extensions' installation (`tools/build-camera.py`) | There is no Apple developer signature | In every entry; the boot argument `surface-camera=0` or `SURFACE_CAMERA=0` at build time leaves it out |
| 8 | The sound device | Unchanged. The audio plug-in `ShengAudio.driver` in `/Library/Audio/Plug-Ins/HAL`, the place the system has for third parties | The system lists a sound device only for a plug-in | Leave it out of the bundle |
| 9 | Display sizes | Unchanged. An override file for this panel under `/Library/Displays`, the place the system has for third parties | More sharp sizes | Delete the file |
| 10 | The account and Setup Assistant | Unchanged. A Data volume made beforehand: one local administrator, automatic login, no Setup Assistant (`tools/add-macos-account.py`) | To start at the desktop | Delete `private/account-data.dbr` and build again |
| 11 | The kernel and boot security | The kernel is built from Apple's published XNU source with patches (28 of this repository's, 72 of the upstream framework's); the system volume has no seal manifest of Apple's and is verified block by block by policies the owner signs; the bundle's programs run by the owner's own trust cache; without a Secure Enclave the system's authentication takes Apple's built-in software path (`acm_fastsim`) | What it takes to start on hardware that is not Apple's | Part of the framework; with upstream |
| 12 | What macOS is told this machine is | No program changed. macOS here has no serial number, board number or network identifier. `tools/make-identity.py` makes three random, well-formed values once on the owner's computer (private file, in no repository or log; they belong to no real device and are registered nowhere); with the switch `id` (the start under test, and the everyday entry from the build after `aa133c7`) the kernel puts them where the system looks: the serial number, the board number and an NVRAM image holding MLB and ROM (`patches/xnu/surface-own-identity.patch`). The hardware UUID and the Wi‑Fi and Bluetooth addresses come from a fourth value, the chip number: every build had the same one, so every machine built from this repository shared them. An identity file made from now on has its own, with a ROM that is the Wi‑Fi address; an older file keeps the common number, and the UUID with it, until `make-identity.py --new-chip` is run (not yet on the device). On the device (build `9acee5b`) the start is as always and the serial number shows; signing in failed, and since then the account, FairPlay, push and messaging services are, in that entry, also not told of a virtual machine (the framework's `vmm-hide` list, filled in by this port's patch) | To sign in to an Apple account (asked for by the owner, who uses an account that does not matter for it) | Leave the switch out: the values are then in the bundle and used by nothing, except the chip number. For that one, put the file `identity.env.before-new-chip` back. Do not delete `private/identity.env`: the next build makes a new one, with another hardware UUID |
| 13 | `wifip2pd` (the peer-to-peer service) kept waiting for the card; ended once, so that it starts again, only if it was refused all the same | Unchanged. With `awdl=1` (the start without a key and the everyday entry) when it asks for AirDrop's interface before the Wi‑Fi card has answered, the kernel keeps it waiting until the card has (13 s as measured, 45 at the most; `SurfaceWifiStack.cpp`, `surface-p2pwait=0` is without; run on `e594385`, Wi‑Fi joined by itself). Only when it was refused all the same does the log job end it once by a signal (`pkill -9`, `tools/build-wifi-log.py`), and launchd starts it again when a program asks for it. Until build `166b8a6` it was ended every time, and when the moment was wrong macOS joined no network by itself after a start | It tries to take the interface before the radio lets it answer, is refused and does not try again, so AirDrop finds nobody (measured, build `aa133c7`) | Not without `awdl=1`. Goes when the interface answers before the service starts |
| 14 | AirDrop's six-figure codes (`com.apple.Sharing` `PINPairingAirDrop`) off | Unchanged; a setting of macOS's own. With `awdl=1` the log job writes it once, only if nobody has set it, and starts `sharingd` again | The codes lean on a registration with Apple that this machine cannot have; the OnePlus Pad 2 Pro port found that and sends and receives without them | `sudo defaults write /Library/Preferences/com.apple.Sharing PINPairingAirDrop -bool true`, then restart |
| 15 | The Accessibility Keyboard switched on and off (the on-screen keyboard) | Unchanged. `surface-osk` opens and closes macOS's own Accessibility Keyboard: by itself at the login window and on the lock screen while no keyboard is there; on the desktop only while "On-Screen Keyboard" is on in the menu bar app (`kern.surface_osk`). Its signature carries the entitlement for that, private to Apple (`tools/build-touch-keyboard.py`) | There has to be a way to type without the cover | `SURFACE_OSK=0` at the build; at once: `sudo rm /Library/LaunchAgents/org.surface.osk.plist` and a restart |
| 16 | The display size changed by this port's own tool when the tablet is turned | Unchanged; the same call System Settings makes, for the session only. In a start with the sensors (every entry after `a042203`; the start under test alone before), `package/cell-menu/turn.swift` picks the upright size when the tablet stands on its side and puts back the size that was there before | macOS turns no built-in display by itself | "Lock Rotation" in the menu bar app; it is kept for later starts |

Bluetooth aside, no Apple program is taken apart or changed (see [AGENTS.md](AGENTS.md)). Every further change to an Apple program or service gets a row here.

### Risks

- This is a research port of one machine. It can hang, restart, run hot and lose the data on its Data volume.
- Do not run it on another model. Register addresses and power settings here are this board's.
- Turning Secure Boot off makes Windows ask for the BitLocker recovery key. Save the key first.
- Nothing here writes to the internal disk today. The planned install puts macOS beside Windows, in space the owner frees on the internal disk, and waits for his explicit go-ahead; its code is in the repository with the writing switched off.
- A 5G data connection costs what your plan charges, and more when roaming.
- Ask Microsoft about your warranty before changing how the machine boots.
- Apple's software licence allows macOS only on Apple-branded hardware. Check what applies to you; this is not legal advice.

### Credits and licences

- [UniXNU](https://github.com/UniXNU/UniXNU): the loader, the boot chain and the framework this port stands on.
- [ccmd16/UniXNU-yoga-slim7x](https://github.com/ccmd16/UniXNU-yoga-slim7x): forked at `2ad5ffd`. The X1E baseline (boot chain, patches, package sources, CI) is that project's work; files keep their `yoga` names where they started there.
- UniXNU-sheng (the Xiaomi Pad 6S Pro port): the reference for Wi‑Fi, Bluetooth and sleep.
- [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) (the OnePlus Pad 2 Pro port): one kernel change came from it (the work-loop probe of macOS 27's libdispatch, without which `locationd` ends again and again; this repository carried it as a patch until the framework brought the same change, `kqueue-wl-discover-only.patch`); its notes on what macOS 27.3's Wi‑Fi service expects of a driver are the reference for that part. The method of `patches/xnu/surface-compressor-fit.patch` (room for more than 8 GiB of memory, branch `dev`) and its header are from it too, APSL-2.0. `patches/adreno-metal/0003-core-image-kernels.patch` (Core Image's kernels compiled while a program runs) came by way of it from [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro), MIT. The cause of Photo Booth's black window (`patches/adreno-metal/0004-open-usage.patch`) was found by its Metal driver, [yzddmr6/TurnipMetal](https://github.com/yzddmr6/TurnipMetal), and what the radio's firmware is told of AirDrop's interface beside a joined network follows its Wi‑Fi driver, both BSD-2-Clause-Patent.
- [GuangYiDing/OPPO-Pad-Mini-macOS-Release](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release) (earlier under nansi00) and its [UniXNU](https://github.com/GuangYiDing/UniXNU): read for USB host mode, the external display and cameras; two kernel fixes on branch `dev` follow theirs (named in the patches; two more did until the framework brought the same changes).
- Mainline Linux (`glymur.dtsi`, `kalambo.dtsi`, the Surface Aggregator, Adreno, MHI and ath12k drivers) and Omarchy's device tree for this machine: the hardware descriptions.
- Mesa (Turnip): the GPU's user-space driver.
- [Snapintosh](https://github.com/Snapintosh): read for comparison on the X2 GPU.

Files carry their own licence headers, and inherited packages keep their `LICENSE` files. Register settings that exist only in Linux drivers (the GPU's, the USB 3 PHY's, the speaker amplifiers', DisplayPort's, the cameras', the video unit's) are generated from those files by `tools/gen-surface-*.py`; the generated headers and the code written directly from them (`package/yoga-usb/Surface*Tables.h`, `surface_wsa884x.*`, `surface_camera.*`, `SurfaceCamera.cpp`, `SurfaceLook.cpp`, `SurfaceVideo.cpp`, and three files in [`package/video`](package/video/README.md)) carry the licence of their source, GPL-2.0-only. This project is independent and has no connection to Apple, Microsoft or Qualcomm. Everything is provided as it is, with no warranty.
