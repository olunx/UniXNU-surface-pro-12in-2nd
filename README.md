# macOS on the Surface Pro 12-inch (2nd Edition)

**English** | [简体中文](README.zh-CN.md)

An experimental port of macOS 27.3 (`26C5035r`) to the **Microsoft Surface Pro 12-inch 2nd Edition**, model 2150 (5G for Business), Snapdragon X2 Plus `X2P-42-100` (Kalambo), built on [UniXNU](https://github.com/UniXNU/UniXNU). The system runs on the machine itself: the stock Surface UEFI starts the UniXNU loader from an external USB disk, and the loader starts Apple's open-source XNU kernel. No virtual machine and no remote desktop are involved.

**Where it stands (2026-12-28).** The machine boots to the macOS desktop in about 55 seconds. GPU acceleration, a sharp display at a choice of sizes (an upright one among them), brightness control, the keyboard cover, the touchpad, the multi-touch screen, the battery gauge, 5G and Wi‑Fi data, Bluetooth, sound and recording, sleep, location and 14 GB of memory work. Under test: the cameras for macOS (QuickTime Player shows a picture, in jerks; Photo Booth ends by itself), AirDrop (neither side finds the other yet) and the volume buttons (one of two found). **The system still runs from an external USB disk, and this is not an installer.**

| | |
| --- | --- |
| Last build run on the device | `aa133c7` (branch `dev`, 2026-12-28); `main` is `9acee5b` |
| Newest code | branch `dev`; what it adds over that build and has not run is marked 🧪 below |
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
- [Changes to Apple's own programs and services](#changes-to-apples-own-programs-and-services)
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
| Memory | 16 GB LPDDR5X | ✅ | macOS uses 14 GiB of the 16 GiB (the default since build `967be92`; the menu's last way back uses 6 GiB) |
| Display | 12" 2196×1464 panel | ✅ | Picture through the firmware's frame buffer; other resolutions can be chosen in System Settings |
| Sharp picture | 220 dots per inch | ✅ | macOS draws at two pixels a point for a panel larger than the real one, and the copy reduces each frame to 2196×1464. It starts at "looks like 1464×976", Windows's recommended 150% for this panel: sharp, and smooth when a window is dragged (build `988b144`). The size is changed while the system runs, in the menu bar tool or System Settings: Windows's 200, 175 and 150 percent and 1280×853. A size above the one of the start (125%) loses part of the picture, so it is offered only as a boot entry |
| Brightness | Backlight on the power chip's pulse-width output | ✅ | The slider in Control Centre and the keyboard cover's keys, in the main entry (build `988b144`). It stays as it is when the display size changes (build `e08db67`) |
| GPU | Adreno X2-45 | ✅ | Metal acceleration for the desktop; a hung GPU is restarted within 3 seconds. The list of apps shows their pictures (build `91cc3ac`) |
| System disk | External USB disk (Samsung T7) | ✅ | System and Data volume on the disk; settings and files survive a restart. USB 2 speed only |
| Internal disk | 512 GB UFS | 🟡 | Read-only test passed again in the everyday entry (build `3773fda`: 511 GB, four partitions read, about 1.77 GB/s, no write command sent). Not used for the system |
| USB | USB-C ports | 🟡 | USB 2: disk, mouse, dock work. USB 3: the system disk runs at 10 Gb/s on the port it boots from, on the firmware's settings (build `9e014ea`); this port's own bring-up of the lanes links too (`surface-usb3=1`). Until then every trial had been made with a cable that carries USB 2 only. A USB stick on the port without the system disk is recognized, read, written and ejected (USB 2 speed, build `e08db67`). Newest code 🧪 (switch `ss`): a SuperSpeed disk or stick plugged into that port while the machine runs is moved to the port's fast lanes, both ways round of the plug tried; hubs and docks stay on USB 2. The lanes after a sleep are not tried |
| Keyboard cover | Surface keyboard through SAM | ✅ | Typing, boot menu keys |
| Touchpad | Keyboard cover touchpad | ✅ | Pointer, tap, press, press-and-drag, two-finger scroll; the Trackpad pane appears in System Settings |
| Touchscreen | I2C-HID | 🟡 | One finger, as a pointer. Multi-touch: see layer 2 |
| Battery | Through SAM | ✅ | Charge level and charging state in the menu bar |
| Shutdown, restart | | ✅ | From the Apple menu |
| Sleep | | 🟡 | Sleeps from the Apple menu, by the power key and by closing the cover, also with Wi‑Fi joined; any key, the touchpad, the power key, opening the cover and a touch wake it, and the desktop is there at once, also with the system disk on USB 3. The panel goes dark as sleep is announced; with the display's own sleep (`pmset displaysleepnow`) the keys' light goes out too, and the pad brings both back (build `35cfc12`). Falling asleep still takes 10 to 45 s behind the dark screen: the log names the Bluetooth service and the power service as the ones waited for |
| Clock | Firmware clock at boot, the processor's counter over a sleep | ✅ | Time is right after boot; the time zone is chosen by hand once. The slept time is added at every wake (build `93c9457`: a sleep of 78 s, the clock 78.9 s ahead of the kernel's running time afterwards) |
| Login | | ✅ | Automatic login with an account made at build time |
| 5G | Snapdragon X65 on PCIe (MHI, MBIM) | ✅ | Registers, connects, macOS uses it as a network interface. Off unless a 5G menu entry is chosen; no connection when roaming unless the owner turns it on |
| 5G menu bar tool | `package/cell-menu` | ✅ | State, signal and usage; the switches for mobile data and roaming, without a password and kept in the user's own preferences; "运营商", looking for the networks around and choosing one by hand (or automatic again), remembered for the next start (build `b17f284`). After a size is chosen in its "显示大小" the display driver is told what macOS now draws 🧪 |
| Status tool in the menu bar (ErhaiStatus) | Fork `olunx/ErhaiStatus`, branch `surface` | ✅ | In use on the device (build `e534c46`): CPU, memory, network and temperatures in the menu bar, and the 5G menu's functions in it (mobile data, roaming, usage, choice of operator, restart to Windows, logs onto the D500, Display Size, which way up the upright size is shown). The earlier 5G tool runs without a menu, in the background only. When the fork does not compile, the build keeps the earlier 5G tool; `SURFACE_MENU=old` asks for it outright. The operator's name and the generation (4G, 5G) are in the panel's heading above the round controls; no power card; no network speed in the menu bar |
| Wi‑Fi | FastConnect 7800 | 🟡 | Networks are listed, a phone's hotspot (WPA2) is joined and web pages open (build `91cc3ac`: 13,790 data frames in 43 seconds, all of the first 1,273 acknowledged). macOS uses a private address for each network and the radio its own; the interface now has the radio's while joined. An open network with a login page is joined, the system's login assistant opens and pages load after the login (build `dca4b49`); should the assistant stay away, the menu bar tool opens the page in the browser. A phone's hotspot is in the menu bar's list and not in System Settings'; the cause is not known |
| Bluetooth | FastConnect 7800 | 🟡 | Devices are found, a Bluetooth mouse connects and moves the pointer, and it still does after sleeping and waking twice (build `adfba6d`, the everyday entry with Bluetooth added). It uses a service built for this controller on the owner's Mac. Part of every entry since build `21f11f4`; `surface-bt=0 surface-sbin=0` starts without it. Keyboards, audio and file transfer have not been tried |
| Sound | Audio processor, speaker amplifiers | ✅ | With all the memory in use since build `9acee5b` (a long video played with sound on the device); from build `dba8f56` until then the everyday entry had none, stopped by a guard that is exact now. Sounds play cleanly through both amplifiers, volume and mute work, and the click before the first sound is gone: each amplifier comes on at low gain and is raised in steps (build `e08db67`). Full volume is held to a fifth of full scale; that limit and a test tone can be set while the system runs (`sysctl kern.surface_sound_max`, `kern.surface_tone`), and `sudo sysctl kern.surface_sound_check=1` has the microphones listen to a start of the path step by step |
| Microphones | Two digital microphones on the audio block | ✅ | On only while an app records, in the entries with sound. `sysctl kern.surface_mic` (0 never, 1 while somebody records, 2 whenever sound plays) and `sudo sysctl kern.surface_mic_gain=<0..40>` (dB, 24 at the start). Recording works (build `bd6694d`) with a hiss. Compared on the machine (build `e08db67`, `sudo sysctl kern.surface_sound_check=2`), five settings of pins and clock hiss the same, nearly all of it above 3 kHz: it is the microphones' own. It is taken out per frequency: no noise is left and the voice sounds normal (build `91cc3ac`); `sudo sysctl kern.surface_mic_quiet=0`: not taken out |
| Safari | | ✅ | Opens pages over 5G (build `21f11f4`). Every page process used to end in WebKit's first step: it asks for 128 GiB of address space in one piece, and of the 512 GiB a process has in this port 384 GiB were kept free for Apple's graphics drivers (the "GPU carveout"), which this port does not use. That reservation is left out now (`surface-carveout=1` brings it back) |

### Layer 2: it works well

Speed, heat, battery life and finish, for what already works in layer 1.

| Item | Status | Where it stands |
| --- | :-: | --- |
| GPU from the start of boot | ✅ | Desktop after about 55 s instead of about 86 s; no more "WindowServer quit unexpectedly" dialog. The default |
| GPU frequency | 🟡 | 410 to 760 MHz by load, seen in a test entry (boot 11); the default from the newest code 🧪. 915 MHz is not tried |
| GPU hang recovery | ✅ | Restart within 3 seconds, the desktop stays |
| Whole-screen flashing with several windows | ✅ | Gone |
| Cost of the sharp sizes | 🟡 | Every frame is reduced on the CPU (about 16 ms a frame for 2560×1706 on the build host); the GPU's direct path is not used for them |
| Menu bar height | 🧪 | Changed to fit this panel; no report yet |
| CPU frequency | 🟡 | On the device (build `8367275`): at this chip's own places the speed controller answers: one domain for all six cores, 16 levels, top 3801 MHz, and it names no limits, so that look asked for no level. The next build logs the table of levels and takes one step down and back from it; the governor follows once the clock is seen to move. Before that: The cores run at the 3.9 GHz the firmware leaves them at; following the load would let them go down at rest. What was tried so far used the places Linux has for the reference board's chip, and this machine answered none of them (bytes that differ from start to start; a restart on reading the mailbox's transmit side, builds `7e8f5b8`, `acb139a`). Mainline Linux has a description of this machine's own chip (`kalambo.dtsi`) with other places: transmit block `0x1a980000`, shared section `0x81e08800`, all cores in one performance domain. Newest code 🧪 (switch `perf:5`, in the start under test): that section is read; only if it is a free message channel the controller is asked what it has, and then the lowest level and back for a tenth of a second. Nothing follows the load yet |
| CPU idle states | ✅ | Idle cores go into the firmware's retention state, the first core too, and the Wi‑Fi thread takes longer rests: on the device in the look of build `abe7fc0` and for a session with a video and two short sleeps in build `9acee5b`, no refusal and no fault; the default in the everyday entries since (`surface-idle=0`, `surface-rest=0` switch them off). The battery gave about a watt less with them (display on, nothing running; few readings). A long sleep with them has not been tried. Powering a core down is not tried |
| GPU and the chip's system cache | ✅ | The firmware leaves the GPU's two cache slices without a share and out of use. Now each gets its share by Linux's table and is put in use, every value read back before that, and the GPU's bus interface is told the slice; anything unexpected stops it and the GPU runs as before. On the device (build `e534c46`): both slices in use, thirteen minutes of use with a recording and two sleeps, no GPU hang, the picture as it should be. The default since then (`surface-gc=0` switches it off). What it gains in speed and power has not been measured |
| Cameras as a camera in macOS | 🟡 | On the device (build `8367275`): not tried again. QuickTime Player showed an error and no window because macOS itself reopened it at login, 26 seconds into the start, before the sound card was up (its microphone would not start); quit QuickTime before shutting down, or dismiss the error and choose File → New Movie Recording a minute after the desktop appears. Photo Booth still ends by itself with the cameras described as the OnePlus port describes its own; the next build logs Photo Booth's own last lines. Before that: In the start under test only. On the device (build `aa133c7`): QuickTime Player shows and records the front camera; the picture on screen stutters while the recorded film is fine, and the colours are wrong. The extension's own count has the stutter's cause: copying a picture out of the kernel's uncached memory takes 36 ms, more than the 33 ms between two. Photo Booth ends by itself, in a comparison of strings, whichever way the cameras are described. Newest code 🧪: the copy is made by six threads at once; the front sensor's window is set as Linux's driver sets it (it decides the colour pattern); the pattern can be given by hand (`sudo sysctl kern.surface_camera_pattern=1..4`) and the last picture's colour goes to the log as numbers; the cameras are described to macOS the way the OnePlus Pad 2 Pro port describes its own, with which Photo Booth runs. Open: Photo Booth |
| Native Metal (no Vulkan layer) | ⬜ | The framework's NativeMetal drives the Adreno 740 and 750 only; see [What is next](#what-is-next) |
| Memory above 6 GiB | ✅ | About 14 of 16 GiB usable, the default since build `dba8f56`: the kernel divides its address space at run time. Desktop twice, a sleep and a wake, nothing compressed (with 6 GiB most memory was compressed around a sleep, which made the first moments after a wake stutter). Menu entry 4 is the way back with 6 GiB. On `dev`, not yet on `main` |
| System disk speed | ✅ | USB 3 at 10 Gb/s with a cable that carries the fast lanes (build `9e014ea`): the plain start finds the disk on the fast port, on the firmware's settings. With a USB 2 cable it runs at about 18 MB/s and booting is slow; every trial before that build was made with such a cable. Moving the system to the internal disk is still the plan |
| macOS on the internal disk, beside Windows | 🧪 | Branch `dev`, written and shut: the installer copies the running system from the USB disk (system, logs and firmware, the Data while it is in use, the loader's volume), the kernel starts from the internal disk (`surface-inner=1`), and the loader can put itself in front of Windows in the firmware's order and take itself out again. Run against models and, for the loader, in an emulator with two disks; not built or run on the machine. In every build a compile-time gate (`SURFACE_INNER_WRITES`, 0) refuses each write until the owner opens it. `sudo sysctl kern.surface_inner=2` plans it and only reads. Updating it: start from the USB disk with the tested version, `sudo sysctl kern.surface_inner=4`; Data and logs stay, each piece is read back, and an update cut off half-way starts nothing mixed and is completed by the next try. Its logs: plug in the USB system disk, choose "copy the logs" in the menu bar tool (`sysctl kern.surface_logs_copy=1`), and the Mac's `--dump-log` finds them there |
| Start with Secure Boot on (no red bar) | 🧪 | Written, off by default (`SURFACE_SECUREBOOT=1`): a Microsoft-signed shim, then the loader and DarwinBoot.efi with the owner's own signature. Runs in an emulator with Secure Boot enforced; not on the machine yet, where the key is enrolled by hand once |
| Restart to Windows | ✅ | `sysctl kern.surface_windows=1` and a restart: the next start went to Windows, the one after that back to this port's menu (build `3773fda`, from the USB disk). With Secure Boot off Windows asks for its BitLocker recovery key each time; switching Secure Boot on again (see the red lock) is what ends that |
| 5G background traffic | ✅ | The interface is marked as metered; system traffic dropped to a small fraction |
| Touchscreen multi-touch | ✅ | Up to eight fingers to macOS as a built-in touch screen: two fingers scroll and zoom in Safari, three switch desktops (build `cad920f`; `kern.surface_touch_fingers=0` gives the one pointer back). On `dev`, not yet on `main` |
| Sleep power | 🟡 | Measured over three sleeps with the cover closed, on battery, started from the USB disk: 4.6 W over 14 minutes, 4.1 W over 26 minutes (build `c0c3b2d`), 4.0 W over 35 minutes (build `0404359`); awake and idle just before, 7.6 W. So a sleep takes about a tenth of the battery an hour: the cores are off and nearly everything else stays powered. The record is taken (switch `nap`, build `e534c46`, two sleeps): the system disk's USB link is in its working state as the cores stop and when they are back, and nothing puts it to rest; none of the six cores refused its rest. What this port keeps powered by its own choice is known: the USB controllers with the system disk on them, memory, the GPU and the radios at rest; bringing the draw down for real needs the chip's own deep sleep, which waits for the system on the internal disk |
| Location | ✅ | Apple's Maps finds the machine's place (build `9acee5b`, on the device). What was missing: after each Wi‑Fi scan the system has to be told that the held networks were renewed, as the OPPO Pad Mini port found. On by default since then; `surface-loc=0` leaves it out |
| Apple account | ✅ | Every start gives macOS this machine's own serial number, board number and network identifier (random values made once on the owner's computer; see "Changes to Apple's own programs and services", row 12), and the account services are not told of a virtual machine. On the device (builds `e534c46`, `aa133c7`): the serial number shows and signing in to an Apple account works, in the start under test; the everyday entry has it from the next build on (🧪 there). The identity stays generated at random; typing one in by hand is not offered. Apple Music is no part of this |
| AirDrop | 🟡 | On the device (build `8367275`): the two sides find each other and a transfer starts; it stopped part way, and Wi‑Fi was gone until the next start. The cause is in the log: the Wi‑Fi core let go of its password helper (what it had to tell it was not taken in time) and closed the radio, and nothing told the helper. On `dev` the port now ends a helper the core has dropped, so that it starts again and Wi‑Fi comes back in about 15 seconds, and logs the core's counters; why the helper fell behind is not known yet. Before that: In the start under test only (`awdl=1`). On the device (build `aa133c7`): neither side finds the other, and the cause is measured: the system's peer-to-peer service `wifip2pd` tries to take the AirDrop interface `awdl0` 19 seconds into the start, 5.5 seconds before this port's radio lets the interface answer, is refused and never tries again; it also holds every sleep up by 30 seconds. Asking the system to start it anew was refused (System Integrity Protection). Newest code 🧪: 20 seconds after the interface is there the service is ended by a signal, so that the system starts it again for the next program that asks; its words after that go to the log. Bluetooth is not yet told to step aside while AirDrop holds the channel |
| External display | 🧪 | USB-C DisplayPort, two of four stages written: the ports' plug reports, and a display that is plugged in is asked what it is. No picture yet. Build `967be92`: no restart any more (the first starts read a controller whose clocks the firmware leaves off), and the link to the control processor that reports the ports is up. Asking a display waits for a display to test with |
| Cameras | 🟡 | Both colour sensors send real pictures into memory (build `7e8f5b8`): front OV02C10 1928x1092 at 30 a second, rear OV13B10 2104x1560 at 60, no link errors. The indicator light is pin 113, seen by the owner; the same pin feeds the sensors' picture part, so there is no picture without the light (with the pin low the front sensor sent black pictures). By hand only: `sudo sysctl kern.surface_camera=3` (front), `=4` (rear), `=5` (the light alone), about five seconds each; no picture is kept. Not written: turning the raw pictures into colour ones and the camera for macOS. The infrared camera is left out |
| App compatibility | 🟡 | Two kernel fixes after the OPPO Pad Mini port (a signal while the system's shared library is paged in; the processor speed macOS reports) and the framework's own for `pipe2` and local network rules. They ran in build `cad920f` without a fault; what each one cures has not been checked one by one. Since the same build `usermanagerd` no longer ends on its assertion at every start (the device tree says the data is kept) |
| Hardware video decoding | ⬜ | Video is decoded by the processor. The OPPO Pad Mini port has it working on a neighbouring video block |
| Upright screen, by hand | ✅ | One upright size, 780 × 1170 points, in the menu bar tool's Display Size (and in System Settings); chosen, every frame is turned by a quarter as it is copied to the panel, and touches are turned with it. The menu bar tool's switch (`kern.surface_turn`) says which long edge is up. Ran on the device (build `e534c46`, the owner, 2026-12-28). Offered by default since then (`surface-turn=0` takes it away) |
| Volume buttons | ❌ | Not working yet. The firmware's tables have both on the power chips; runs on the device (builds `9acee5b`, `e534c46`) saw one button only (line 6 of the second chip, low when pressed). The wide look of build `aa133c7` (every block of the power chips, read only, for fifteen minutes) was silent for its first twenty seconds, which is when the buttons were held. Newest code 🧪 (switch `keys`): what changed in those seconds is named too; the volume function follows when both buttons are found |
| On-screen keyboard, automatic rotation, automatic brightness | ⬜ | For use without the cover. The OPPO Pad Mini port has all three |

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
| none | Under test, everything in one start: AirDrop; the cameras for macOS (QuickTime Player, Photo Booth); the look for the volume buttons; the look for the processor's speed controller; a record of what runs through a sleep. On top of everything the everyday entry has (**uses the SIM's data plan**) |
| 2 | Every day, and the way back: everything that has run on the device (the last two from the build after `aa133c7`), with sleep, brightness, the sharp sizes and the upright one, 5G (called 5G), Wi‑Fi, Bluetooth, sound, the GPU's share of the system cache and this machine's own serial number for an Apple account (**uses the SIM's data plan**) |
| 3 | Under test (branch `native-metal` only): native Metal, NativeMetal built for the X2‑45 in place of Turnip, on the everyday start |
| 4 | Windows, this once |

Since 2026-12-27 the start without a key is the one under test and key 2 is the everyday one (the owner's choice: one start tests everything; when it fails, key 2 is the way back). Something that would likely stop the start gets an entry of its own.

The menu holds only what is in use. Every other switch is still in the code and can be tried without a rebuild: `make-surface-usb-disk.py --update-loader --args "surface-gpu-opp=3"` adds arguments to every entry; [boot-menu.toml](boot-menu.toml) lists them. Each driver sits behind its own switch, `surface-<name>=N` or the list `surface-on=wifi:4,bt:2`.

## Known problems

- The case gets warm and the battery drains fast: the cores never slow down (idle ones wait in the firmware's retention state, about 1 W less); asleep the machine draws about 4 W.
- A thin band of wrong pixels sometimes shows at the top edge of the screen.
- 5G: macOS downloads in the background. Switch mobile data off, or shut down, when it is not needed.

## What is next

**2026-12-28.** After build `aa133c7` on the device: 5G called 5G and the machine's own serial number are in the everyday entry; under test on `dev` are AirDrop, the cameras for macOS, the volume buttons and the look for the processor's speed controller (🧪 above). After them, in this order: a USB 3 device plugged in while running; the sensors (automatic brightness and rotation); the higher refresh rate and native Metal with the display driver brought up to date (branch `native-metal`); the system brought up to macOS 27.3.1; the start with Secure Boot on; and last the system on the internal disk. Sleep power can only come down after that. Video decoding in hardware comes after native Metal.

Layer 1's basics run on `main`. One thing is open there: System Settings shows no Personal Hotspot section (the menu bar does, and joining works).

Done on 2026-12-26: the move to the present UniXNU framework, `UniXNU/UniXNU` `4a9aab7`, from the fork revision this port was built against. It ran on the device (build `646ece9`) with everything working as before, and is on `main`. Everything follows the framework's pins except the display driver, which stays at its old revision for now. The order from here (the owner, 2026-12-26): the optimisation items on `dev` one by one on the device, then signing in to an Apple account, and only when all of that has been tried the system goes onto the internal disk (the dual system, below); then the display driver brought up to date. The stutter after a sleep seen in that start came from memory being compressed with 6 GiB in use; with 14 GiB (the default on `dev` since `dba8f56`) nothing is compressed.

Then layer 2: macOS on the internal disk beside Windows (Windows stays for emergencies; nothing is written to the internal disk until the owner says so), CPU idle states and the power used while asleep, multi-touch, more memory, an external display, the cameras. Several of these are written on the `dev` branch and have not run on the device. They were written on a branch of their own, `optim`, which became part of `dev` on 2026-12-26; `main` gets each one after it has run on the device.

The framework's native Metal path was read on 2026-12-25 and is not taken. `NativeMetal` `7b8620c` accepts the Adreno 740 and 750 only: its command emitter (about 28,000 lines) is written for the A7xx register layout and has no A8xx code. This machine's X2-45 is a second-generation A8xx part, so the port stays on metal2vulkan + Turnip, which the framework marks as deprecated but keeps, and whose A8xx support is Mesa's own. A fork with an Adreno 830 emitter exists ([mccding/Snapdragon8Elite-Hackintosh](https://github.com/mccding/Snapdragon8Elite-Hackintosh)); it is for the first A8xx generation, another kernel driver and an older NativeMetal. The kernel driver here is the one NativeMetal talks to, so what is missing is the A8xx emitter: a large layer 2 item, or this GPU's parameters only once A8xx support exists upstream.

## Repository layout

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

## What this repository does not contain

- No macOS images, Apple binaries or prebuilt kernels. The build reads Apple's restore image on your own Mac.
- No vendor firmware. The Wi‑Fi and Bluetooth firmware is fetched from linux-firmware at build time, pinned by SHA-256. The audio firmware exists only in each machine's own Windows driver package and is read from your own export.
- No keys, device identifiers or raw logs.
- No changed Apple program. One is made at build time, on your Mac, from your system image: a copy of the Bluetooth daemon with its controller routing changed, by UniXNU's QcaBluetooth component (`tools/build-bluetooth-service.py`). The owner decided on this one exception to the rule of leaving Apple's programs alone; it runs only in a menu entry that asks for it.

A built bundle holds the account you made and firmware that may not be passed on. Keep it to yourself.

## Changes to Apple's own programs and services

Every one is noted here, so that each can be taken out when there is a way without it. Only item 1 changes what an Apple program contains; the others keep a service from running, do its work with a program of this port's, or write settings and data files of the system.

| # | What | What is done | Why | Way back, and when it can go |
| :-: | --- | --- | --- | --- |
| 1 | `bluetoothd`, `BlueTool` | **The one Apple program whose contents are changed.** A copy of the system's `bluetoothd` with its controller routing changed, a library of this port's (`QcaBTType0.dylib`), and a `BlueTool` of its own. The kernel shows these files over `/usr/sbin` and `/usr/lib`; the originals on the system volume are untouched (`tools/build-bluetooth-service.py`, `patches/xnu/surface-addon-sbin-switch.patch`) | The system's Bluetooth service takes every controller that is not Apple's for a Broadcom part and never opens this one | `surface-sbin=0` in the boot arguments brings the original back (no Bluetooth). When the driver can make the original `bluetoothd` take this controller, or upstream has a way without a changed program |
| 2 | `mobileactivationd`, `cryptexd`, `wifip2pd` | Unchanged. The kernel does not start them (in the start under test, with AirDrop's `awdl=1`, `wifip2pd` itself runs); the stand-in `unixnu-absentd` holds their service names and refuses every request at once (the upstream framework's way; `tools/build-absent-service.py` puts the stand-in into the bundle) | The first two want the Secure Enclave's identity and cryptex volumes, which this machine has not; while `wifip2pd` cannot start, `airportd` waits for it for ever and Wi‑Fi does nothing | With the upstream framework. This machine has no Secure Enclave, so the first two are expected to stay |
| 3 | `locationd` | Unchanged. When it ends itself again and again in the first 30 seconds (four times or more), the log job leaves it out for this start; the next start tries again (`tools/build-wifi-log.py`) | While it keeps ending, the Wi‑Fi page and its switch wait for it | `sudo launchctl enable system/com.apple.locationd`. To be removed when location works |
| 4 | System log settings | Private data switched on for the subsystems `com.apple.iconservices` and `com.apple.renderbox` (two files under `/Library/Preferences/Logging/Subsystems`) | To find why apps show no icons | Delete the two files. To be removed when that is found |
| 5 | The Spotlight, Apps and Siri AI processes | Unchanged. Ended once when the icon check is done; the system starts them again | As above | With item 4 |
| 6 | The Wi‑Fi handshake | Unchanged. Done by the bundle's own `wpa_supplicant` 2.12 (a launchd job of its own), not by the system's. The system's Wi‑Fi menu scans and joins as usual; the kernel hands the password on | The Wi‑Fi driver comes from Linux, and the handshake is left to `wpa_supplicant` as the upstream project does | Only by having the system's own handshake take over; not planned |
| 7 | The camera extension | Unchanged. An extension of this port's, whose ad hoc signature carries entitlements private to Apple, registered by a launchd job and not through the system extensions' installation (`tools/build-camera.py`) | There is no Apple developer signature | In the start under test only; `SURFACE_CAMERA=0` at build time leaves it out |
| 8 | The sound device | Unchanged. The audio plug-in `ShengAudio.driver` in `/Library/Audio/Plug-Ins/HAL`, the place the system has for third parties | The system lists a sound device only for a plug-in | Leave it out of the bundle |
| 9 | Display sizes | Unchanged. An override file for this panel under `/Library/Displays`, the place the system has for third parties | More sharp sizes | Delete the file |
| 10 | The account and Setup Assistant | Unchanged. A Data volume made beforehand: one local administrator, automatic login, no Setup Assistant (`tools/add-macos-account.py`) | To start at the desktop | Delete `private/account-data.dbr` and build again |
| 11 | The kernel and boot security | The kernel is built from Apple's published XNU source with patches (28 of this repository's, 72 of the upstream framework's); the system volume has no seal manifest of Apple's and is verified block by block by policies the owner signs; the bundle's programs run by the owner's own trust cache; without a Secure Enclave the system's authentication takes Apple's built-in software path (`acm_fastsim`) | What it takes to start on hardware that is not Apple's | Part of the framework; with upstream |
| 12 | What macOS is told this machine is | No program changed. macOS here has no serial number, board number or network identifier. `tools/make-identity.py` makes three random, well-formed values once on the owner's computer (private file, in no repository or log; they belong to no real device and are registered nowhere); with the switch `id` (the start under test, and the everyday entry from the build after `aa133c7`) the kernel puts them where the system looks: the serial number, the board number and an NVRAM image holding MLB and ROM (`patches/xnu/surface-own-identity.patch`). The hardware UUID does not change. On the device (build `9acee5b`) the start is as always and the serial number shows; signing in failed, and since then the account, FairPlay, push and messaging services are, in that entry, also not told of a virtual machine (the framework's `vmm-hide` list, filled in by this port's patch) | To sign in to an Apple account (asked for by the owner, who uses an account that does not matter for it) | Leave the switch out; delete `private/identity.env` to have no values in the bundle at all |
| 13 | `wifip2pd` (the peer-to-peer service) ended once, so that it starts again | Unchanged. With `awdl=1` (the start under test only) the log job ends it by a signal 20 seconds after the AirDrop interface is there (`pkill`, `tools/build-wifi-log.py`), and launchd starts it again when a program asks for it | It tries to take the interface before the radio lets it answer, is refused and does not try again, so AirDrop finds nobody (measured, build `aa133c7`) | Not without `awdl=1`. Goes when the interface answers before the service starts |

Bluetooth aside, no Apple program is taken apart or changed (see [AGENTS.md](AGENTS.md)). Every further change to an Apple program or service gets a row here.

## Risks

- This is a research port of one machine. It can hang, restart, run hot and lose the data on its Data volume.
- Do not run it on another model. Register addresses and power settings here are this board's.
- Turning Secure Boot off makes Windows ask for the BitLocker recovery key. Save the key first.
- Nothing here writes to the internal disk today. The planned install puts macOS beside Windows, in space the owner frees on the internal disk, and waits for his explicit go-ahead; its code is on the `dev` branch with the writing switched off.
- A 5G data connection costs what your plan charges, and more when roaming.
- Ask Microsoft about your warranty before changing how the machine boots.
- Apple's software licence allows macOS only on Apple-branded hardware. Check what applies to you; this is not legal advice.

## Credits and licences

- [UniXNU](https://github.com/UniXNU/UniXNU): the loader, the boot chain and the framework this port stands on.
- [ccmd16/UniXNU-yoga-slim7x](https://github.com/ccmd16/UniXNU-yoga-slim7x): forked at `2ad5ffd`. The X1E baseline (boot chain, patches, package sources, CI) is that project's work; files keep their `yoga` names where they started there.
- UniXNU-sheng (the Xiaomi Pad 6S Pro port): the reference for Wi‑Fi, Bluetooth and sleep.
- [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) (the OnePlus Pad 2 Pro port): one kernel change came from it (the work-loop probe of macOS 27's libdispatch, without which `locationd` ends again and again; this repository carried it as a patch until the framework brought the same change, `kqueue-wl-discover-only.patch`); its notes on what macOS 27.3's Wi‑Fi service expects of a driver are the reference for that part. The method of `patches/xnu/surface-compressor-fit.patch` (room for more than 8 GiB of memory, branch `dev`) and its header are from it too, APSL-2.0.
- [GuangYiDing/OPPO-Pad-Mini-macOS-Release](https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release) (earlier under nansi00) and its [UniXNU](https://github.com/GuangYiDing/UniXNU): read for USB host mode, the external display and cameras; two kernel fixes on branch `dev` follow theirs (named in the patches; two more did until the framework brought the same changes).
- Mainline Linux (`glymur.dtsi`, `kalambo.dtsi`, the Surface Aggregator, Adreno, MHI and ath12k drivers) and Omarchy's device tree for this machine: the hardware descriptions.
- Mesa (Turnip): the GPU's user-space driver.
- [Snapintosh](https://github.com/Snapintosh): read for comparison on the X2 GPU.

Files carry their own licence headers, and inherited packages keep their `LICENSE` files. Register settings that exist only in Linux drivers (the GPU's, the USB 3 PHY's, the speaker amplifiers', DisplayPort's, the cameras') are generated from those files by `tools/gen-surface-*.py`; the generated headers and the code written directly from them (`package/yoga-usb/Surface*Tables.h`, `surface_wsa884x.*`, `surface_camera.*`, `SurfaceCamera.cpp`) carry the licence of their source, GPL-2.0-only. This project is independent and has no connection to Apple, Microsoft or Qualcomm. Everything is provided as it is, with no warranty.
