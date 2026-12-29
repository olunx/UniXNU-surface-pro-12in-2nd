# Detailed status

**English** | [简体中文](status.zh-CN.md) · [Back to the README](../README.md)

Where every item stands, and its switch or command. The [README](../README.md) has one line of each; the record behind every line (which build, which start, what the log showed) is [porting.toml](../porting.toml).

## This version

| | |
| --- | --- |
| System | macOS 27.3.1 (26C91) |
| Last build run on the machine | `8d4626a` (2026-12-29, three starts) |
| Branches | `main` is at `7da774c` (merged 2026-12-29); `dev` has one thing more, the reads of the system disk. What came after `8d4626a` (the batch marked 🧪 below) has not been built or run |
| Machines verified | One: a 2150, 16 GB / 512 GB, firmware 10.5150.155 |
| Where the system lives | An external USB disk. The internal disk is not used and not written |

| Mark | Meaning |
| :-: | --- |
| ✅ | Works, seen on the machine |
| 🟡 | Works in part, or works with a known fault |
| 🧪 | Written and passes its simulated tests on a host; not yet run on the machine. Inside a sentence, 🧪 marks the change that sentence names |
| ⬜ | Not started |
| ❌ | Will not be done |

Switches are names in the boot arguments' list `surface-on=` (`surface-on=wifi:4,camera`, say) or `surface-<name>=N` by themselves; `--update-loader --args "..."` adds them without a build. `kern.surface_*` are `sysctl` values of the running system.

## Hardware

| Item | | Where it stands | Switches and commands |
| --- | :-: | --- | --- |
| Boot | ✅ | Stock Surface UEFI (Secure Boot off) → UniXNU menu → DarwinBoot → XNU. The firmware hands over at EL2, the kernel runs at EL1 |  |
| Processor | ✅ | All six Oryon cores run; the interrupt controller (GICv3) and the timers work |  |
| Memory | ✅ | About 14 GiB of the 16 GiB are used, by default: the kernel sizes its maps by the address space that is left |  |
| Screen | ✅ | 2196×1464 at 60 Hz, through the firmware's framebuffer. The default looks like 1464×976 (Windows' 150 %): sharp, and windows drag smoothly. The size can be changed while running, in the menu bar tool or System Settings (200 %, 175 %, 150 %, 1280×853). Every frame is scaled to the panel by the processor, not on the GPU's direct path |  |
| Upright by hand | ✅ | Display Size has one upright size more, 780×1170: every frame is turned by a quarter on its way to the panel, and touches with it. "Flip Upright Screen" in the menu bar tool says which long edge is up | `kern.surface_turn`; `surface-turn=0` leaves it out |
| Brightness | ✅ | The backlight hangs on a PWM output of the power chip. The slider in Control Centre and the cover's brightness keys work, and the brightness stays when the display size changes | `kern.surface_brightness` |
| GPU | ✅ | Adreno X2-45. The desktop has Metal acceleration: AdrenoMetal turns Metal into Vulkan for Mesa's Turnip. A hung GPU is restarted within 3 seconds and the desktop stays |  |
| System disk | ✅ | An external USB disk with the system and the Data volume on it. With a cable that has the fast wires it runs at USB 3: a Samsung T7 at 10 Gb/s, the D500 stick at 5 Gb/s. What the system gets when it reads is the same from both, about 35 to 40 MB/s: the disk driver of this port is what is slow, not the disk or the cable (see "System disk reads" under Optimisation); writing to the T7 runs at about 400 MB/s. A USB 2 cable gives about 18 MB/s and a very slow start |  |
| Internal disk | 🟡 | 512 GB UFS. The read-only test passed: 511 GB recognised, four partitions read, about 1.77 GB/s (the controller bringing the data into memory, without the copy the driver then makes), no write command sent. Not the system disk and never written; Windows stays as it is |  |
| USB | 🟡 | USB 2 disks, mice and docks work. A stick plugged into the port without the system disk while running is recognised, read, written and ejected, at USB 2 speed only: that port's fast lanes were switched on for both ways round of the plug and the link still did not come up (to be fixed). Docks and hubs run at USB 2 | switch `ss` |
| Keyboard cover, touchpad | ✅ | The Surface keyboard cover, through SAM. Typing, and the keys of the boot menu; the touchpad moves, taps, presses, drags and scrolls with two fingers, and System Settings has its Trackpad page |  |
| Touch screen | ✅ | I2C-HID, up to 8 fingers, handed to macOS as a built-in touch screen: two fingers scroll and zoom, three switch desktops | `kern.surface_touch_fingers=0` is one pointer again |
| Battery | ✅ | Through SAM. The menu bar shows the charge and whether it is charging |  |
| Shut down, restart, sleep | ✅ | The Apple menu, the power key and the cover all bring a sleep, with Wi‑Fi joined too; a key, the touchpad, the power key, the cover or a touch wakes it, and the desktop is there at once. From closing the cover to being asleep takes about 7 seconds. Every wake adds the time slept to the clock |  |
| Wi‑Fi | 🟡 | FastConnect 7800. Lists and joins networks (WPA2, open networks with a sign-in page) and carries traffic. A phone's hotspot is in the menu bar's list and not in System Settings' list, and System Settings has no Personal Hotspot row |  |
| Bluetooth | 🟡 | FastConnect 7800. Devices are found, a Bluetooth mouse pairs and works, also after a sleep. Keyboards, audio and file transfer have not been tried. The Bluetooth service is the one generated for this chip at the build (row 1 of the README's table of changes) | `surface-bt=0 surface-sbin=0` starts without it |
| 5G | ✅ | Snapdragon X65 (PCIe, MHI, MBIM). Registers and dials, macOS uses it as a network interface and calls it 5G; the interface is marked as metered, which leaves a fraction of the background traffic. No roaming by default. The menu bar tool has switches for mobile data and roaming, the data counters and the choice of operator | `kern.surface_cell_data`, `kern.surface_cell_roaming` |
| Sound, microphones | ✅ | The audio processor and two speaker amplifiers: clean sound, volume and mute work, and the loudest is a fifth of full scale. The two digital microphones are on only while a program records; their noise floor is taken out by frequency and voices sound right | `kern.surface_sound_max`, `kern.surface_mic`, `kern.surface_mic_gain`, `kern.surface_mic_quiet=0` |
| Cameras | 🟡 | Front OV02C10 and rear OV13B10, as cameras macOS can use. Preview, recording and playback in QuickTime Player are right, colours too; both previews run in Photo Booth. The rear picture came upside down and is turned by half a turn now 🧪; Photo Booth has a white strip in the lower part of its window, to be looked into. The light and the sensors' supply are one pin. In the start without a key only; the infrared camera will not be done | switch `camera`; `kern.surface_camera_mirror=1` mirrors the front one; `kern.surface_camera_rear=0` to `3` turns the rear one |
| Volume buttons | 🟡 | Volume up (next to the power key) works, in the everyday entry too. Volume down: the build before found its line by two presses in a row and took one that toggles by itself, so the volume fell by itself; it is one fixed line now (line 5 of chip 11 on the second bus), not yet pressed under a build that reads it, and so in the start without a key only 🧪 | switch `vol` (up alone), `vol:2` (both); `kern.surface_volume_swap=1` changes them round |
| Auto brightness, auto rotation | 🧪 | The light and motion sensors hang on the audio processor, which wants their settings served to it and a place to write its own register. Run once: the channel came up, the processor read the first settings file and stopped, with no values. Every line of that file ends the Windows way, and the Linux packages for machines of this kind take that out first; so does this now 🧪. The first start may only write the register, with values after a restart. The light goes to macOS's own automatic brightness; the picture turns by which side is up, and the menu bar tool has "Lock Rotation". The Surface Laptop 8 with the same processor shows no motion sensor, so rotation is the less certain half. In the start without a key only | switch `sens`; `sysctl kern.surface_light kern.surface_side` shows the values |
| External display | 🧪 | USB-C DisplayPort. Two of four steps are written: the port's plug reports, and reading a display's abilities and identity once one is plugged in. There is no display at hand to test with, and no picture yet | switch `dp` |
| Hardware video decoding | 🟡 | The video unit powers up, reaches memory, starts its firmware and decodes one built-in H.264 picture right, and everything is put back afterwards. Microsoft's firmware refuses this chip's only core; the way round it is one two other projects published ([`package/video`](../package/video/README.md)). Playback is still decoded by the processor. Not done: pictures of any size, H.265 / VP9 / AV1, and the side that hands it to macOS's playback | `sudo sysctl kern.surface_video=4`, then read `kern.surface_video`: 4 is a pass |
| 90 Hz | 🧪 | The panel can do it (Microsoft says up to 90 Hz). Changed over twice: 90 Hz counted, not one line of pixels late, and the picture flickers all the while; at 90 Hz the panel cannot name the checksums of the pictures it gets, so its side has not followed. Linux stops the output for every change of timing, tells the panel to be awake and trains the link anew; this port left that out and has it now 🧪, trained with what the firmware trained it with, read from the panel before the change | `sudo sysctl kern.surface_hz=90` tries for 20 seconds (two parts) and goes back by itself; `91` and `92` stay, one way or the other; `93` is a try of 8 seconds with the panel put to sleep first; `60` goes back |

## System features

| Item | | Where it stands | Switches and commands |
| --- | :-: | --- | --- |
| Login, Safari, clock | ✅ | Logs in by itself with the account made at the build. Safari opens web pages. The time is right after a start; the time zone is chosen by hand once |  |
| Apple account | ✅ | Signing in works. Every start gives macOS this machine's own serial number, board number and network identifier: made once at random on the owner's computer, belonging to no real device (row 12 of the README's table of changes). Typing one in by hand is not offered | switch `id` |
| Location | ✅ | Apple Maps shows where the machine is (by Wi‑Fi scans) | `surface-loc=0` is off |
| AirDrop | 🟡 | With Wi‑Fi left, or joined on one of AirDrop's own channels (6, 44, 149), files go both ways with an iPhone. Joined on another channel (52, say) the iPhone does not see this machine yet: a router whose 5 GHz is set to 149 needs no leaving. The six-figure code depends on a registration with Apple this machine cannot have and is switched off (row 14 of the table of changes). In the everyday entry too from this version on | `awdl=1`; `kern.surface_airdrop_near=2` keeps both channels, `0` is off |
| Menu bar tool | ✅ | A branch of ErhaiStatus (`olunx/ErhaiStatus`, `surface`): CPU, memory, network and temperatures in the menu bar; its panel has the switches for mobile data and roaming, the data counters, the choice of operator, the display size, which way up the upright size is, Lock Rotation, the on-screen keyboard, the restart to Windows and the copy of the logs to the system disk. When it does not compile, the build keeps the older 5G tool | `SURFACE_MENU=old` at the build takes the older tool |
| On-screen keyboard | 🧪 | For use without the cover: macOS's own Accessibility Keyboard. In the build before it came up and typed, too small, and could not be closed (the other keyboard, a ported one, is not allowed to run by macOS and is gone). On the desktop it now stays away until "On-Screen Keyboard" is switched on in the menu bar tool, and its own close button counts too; at the login window and on the lock screen it still comes by itself while no keyboard is there 🧪. Its size changes by dragging a corner; a default size cannot be set yet. In the start without a key only | `kern.surface_osk`; `SURFACE_OSK=0` at the build leaves it out |
| Restart to Windows | ✅ | Key 4 in the boot menu, or "Restart to Windows" in the menu bar tool: the next start is Windows, the one after it this port's menu again. With Secure Boot off Windows asks for the BitLocker recovery key every time | `sudo sysctl kern.surface_windows=1`, then restart |
| Apple Music's own player | ❌ | The songs are protected by FairPlay, and before playing a device proves itself to Apple with keys in a real Mac's hardware, which this machine has not. Forging that is not done here. music.apple.com in a browser works |  |

## Optimisation

| Item | | Where it stands | Switches and commands |
| --- | :-: | --- | --- |
| Start-up time | ✅ | About 55 seconds to the desktop (86 before): the GPU runs from the start, and "WindowServer quit unexpectedly" is gone |  |
| System disk reads | 🧪 | Through `7da774c` the data of a read came into the memory of the USB controller, which the processor does not cache, and was copied out of there; by the counters of 51 starts that copy took about 42 us for 4 KiB, half to three fifths of the time a read took, which is why the T7 and the D500 both gave 35 to 40 MB/s. 🧪 Now the data comes into ordinary memory whose cache lines are dropped after every command, and a read command is up to 128 KiB instead of 64. At the start eight places of the disk are read the old way and the new way; one byte of difference or one failed command and the old way stays. Writes are unchanged. Expected: about 70 MB/s from the D500, about 100 from the T7, and a shorter start; the line `Surface disk reads:` of the log has the comparison and the measured copy times | `surface-read=0` (the old way), `1` (the memory only), `2` (long commands too); 2 in the start without a key, 0 in the others |
| GPU frequency | 🟡 | Follows the load between 410 and 760 MHz. 915 MHz has not been tried | `surface-gpu-opp=N` sets the ceiling |
| The chip's system cache for the GPU | ✅ | The firmware gives the GPU's two caches no share. They are set up by Linux's table and switched on, every value read back after it is written. How much faster or cooler that is has not been measured | `surface-gc=0` is off |
| Processor at rest | ✅ | Idle cores wait in the firmware's retention state (the first core too) and the Wi‑Fi thread rests longer. About 1 W less from the battery with the screen on and nothing to do. Powering cores down has not been tried | `surface-idle=0`, `surface-rest=0` are off |
| Processor speed following the load | ✅ | Follows the load: at rest mostly on the lowest step, under load up to the highest the controller itself names, 3900 MHz measured and never above the firmware's. Browsing does not feel slower | switch `perf:6`; `sudo sysctl kern.surface_cpu_governor=0` stays at the ceiling |
| 14 GB of memory | ✅ | The default |  |
| 5G background traffic | ✅ | The interface is marked as metered; background downloads are a fraction of before |  |
| Sleep power | 🟡 | Cover closed, on battery, started from the USB disk, measured three times: about 4 W, a tenth of the battery for an hour of sleep (7.6 W idle before). The cores are off and nearly everything else stays powered. Written 🧪: more is switched off for the length of a sleep, level by level: 1 the picture is no longer fetched and sent, and the last core rests in the firmware's state until an interrupt; 2 also the GPU and the empty USB port; 3 also the system disk's USB link; 4 also the cores' cluster. A start begins at 0. The chip's own deep sleep waits for the system on the internal disk | `sudo sysctl kern.surface_sleep_save=N` (0 to 4, until the next start) |
| Native Metal (no Vulkan in between) | 🟡 | NativeMetal with an X2-45 of this port's ([`patches/native-metal`](../patches/native-metal/README.md)), an entry of its own (key 3). The desktop comes up and is garbled in many places; the contents of web pages and video are right. In the self-check (`package/gpu-check`) only the repeated tests of "read the pixel underneath, then draw" go wrong now and then, and it is the triangles that are wrong: some are missing, once they came out at a quarter of their size. The likeliest cause is a drawing that begins before the constants of the vertex position are in place; the Adreno 840 port traced its garbled picture to the same thing and has the shaders write those constants themselves. The X2-45 does so too now 🧪 | switch `metal:1`; `SURFACE_NATIVE_METAL=0` at the build leaves it out |
| On the internal disk beside Windows | 🧪 | Written and shut: the installer copies the running system from the USB disk, the kernel can start from the internal disk, and the loader can put itself in front of Windows and take itself out again. Run against a model and in an emulator with two disks, not on the machine. A compile-time switch in every build (`SURFACE_INNER_WRITES`, fixed at 0) stops every write until the owner allows it | `sudo sysctl kern.surface_inner=2` plans only, reading |
| Starting with Secure Boot on (no red lock) | 🧪 | Written, off by default: Microsoft's signed shim starts the loader and DarwinBoot.efi with the owner's own signature. Run in an emulator that enforces Secure Boot; not on the machine, where a key has to be enrolled by hand once | `SURFACE_SECUREBOOT=1` at the build |


## What each boot menu entry has

| Key | Entry | What is in it |
| :-: | --- | --- |
| none | Everything under test | All of the everyday entry, and what the machine has not confirmed yet: the cameras, volume down, the sensors, the on-screen keyboard, a USB 3 device plugged in while running, the record of a sleep, the new way of reading the system disk |
| 2 | Everyday, and the way back | Everything that has run on the machine: display, input, Wi‑Fi, Bluetooth, 5G, sound, sleep, the Apple account, location, AirDrop, volume up, the processor's speed by the load |
| 3 | Native Metal | The everyday entry with the NativeMetal plug-in, without AirDrop (the boot arguments have no room for it). It may not reach a desktop |
| 4 | Windows | For this one start |

## Known problems

- Short battery life: about 4 W asleep with the cover closed; the chip does not reach its deep sleep yet.
- Now and then a stripe of noise at the top edge of the screen.
- 5G: macOS downloads in the background. Switch mobile data off when you do not need it, or shut down.
- Wi‑Fi: a phone's hotspot is missing from System Settings' list (it is in the menu bar's, and joins); System Settings has no Personal Hotspot row.
- AirDrop: with Wi‑Fi joined on a channel other than 6, 44 or 149 the two devices do not see each other.
- Photo Booth: a white strip in the lower part of its window.
- A USB 3 device plugged in while running gets USB 2 speed only.

## What is next

1. Build and run the batch marked 🧪: volume down, the sensors, the on-screen keyboard, the rear camera's direction, 90 Hz, native Metal, the four levels that switch more off in a sleep, the reads of the system disk. What passes goes into the everyday entry.
2. The second half of hardware video decoding: H.264 of any size, H.265, VP9, AV1, and handing it to macOS's playback.
3. The fast lanes for a USB 3 device plugged in while running.
4. The red lock at the start; the system on the internal disk beside Windows (when the owner says so).
5. The chip's deep sleep, after the move to the internal disk.

**Will not be done.** Apple Music's own player (it needs a forged Apple device attestation); a serial number typed in by hand (it would pass this machine off as another); infrared face recognition, the NPU, GNSS, speaker effects; the factory colour profile Enhanced (it rests on Windows' private data). There is no pen and no external display at hand to test with.

## How it went

| Date | What |
| --- | --- |
| 2026-12-26 | The framework became `UniXNU/UniXNU` `4a9aab7`, with everything working as before (build `646ece9`) |
| 2026-12-27 | Build `9acee5b`: sound with 14 GB of memory, the place in Maps and the idle cores' retention state became defaults; the boot menu was cut down to no key, 2 and Windows |
| 2026-12-28 | The branches for macOS 27.3.1 and native Metal were merged into `dev` and run the same day (build `c67f21a`); the camera works in QuickTime; volume up and the processor's speed by the load passed (build `e40043d`); signing in to an Apple account works and 5G is called 5G (build `aa133c7`) |
| 2026-12-29 | Build `8d4626a`: AirDrop both ways, both previews in Photo Booth, one picture decoded by the video unit. The system disk moved from the T7 to the D500. `dev` merged into `main` |
