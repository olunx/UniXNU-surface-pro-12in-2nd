# Detailed status

**English** | [简体中文](status.zh-CN.md) · [Back to the README](../README.md)

Where every item stands, and its switch or command. The [README](../README.md) has one line of each; the record behind every line (which build, which start, what the log showed) is [porting.toml](../porting.toml).

## This version

| | |
| --- | --- |
| System | macOS 27.3.1 (26C91) |
| Last build run on the machine | `1621796` (2026-12-29, three starts: without a key, with key 3, with key 2) |
| Branches | `main` is at `1621796`, the last build run on the machine; what `dev` has after it (marked 🧪 below) has not been built or run |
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
| Wi‑Fi | 🟡 | FastConnect 7800, 2.4 and 5 GHz (no 6 GHz, so it sees fewer networks than a Mac). Lists and joins networks (WPA2, open networks with a sign-in page) and carries traffic. Found on `1621796`: once joined macOS rarely asks for a scan, and the driver handed out only the networks heard in the last minute, so after a minute the list held the joined one alone; after a sleep the driver had only the three channels scanned on waking. Now what is handed out is what the last real scan heard, and when the system asks for the list and that scan is a minute old, one of every channel goes out beside the answer 🧪. A phone's hotspot is in the menu bar's list and not in System Settings' list, and System Settings has no Personal Hotspot row | `surface-rescan=0` leaves the scan beside the answer out |
| Bluetooth | 🟡 | FastConnect 7800. Devices are found, a Bluetooth mouse pairs and works, also after a sleep. Keyboards, audio and file transfer have not been tried. The Bluetooth service is the one generated for this chip at the build (row 1 of the README's table of changes) | `surface-bt=0 surface-sbin=0` starts without it |
| 5G | ✅ | Snapdragon X65 (PCIe, MHI, MBIM). Registers and dials, macOS uses it as a network interface and calls it 5G; the interface is marked as metered, which leaves a fraction of the background traffic. No roaming by default. The menu bar tool has switches for mobile data and roaming, the data counters and the choice of operator | `kern.surface_cell_data`, `kern.surface_cell_roaming` |
| Sound, microphones | ✅ | The audio processor and two speaker amplifiers: clean sound, volume and mute work, and the loudest is a fifth of full scale. The two digital microphones are on only while a program records; their noise floor is taken out by frequency and voices sound right | `kern.surface_sound_max`, `kern.surface_mic`, `kern.surface_mic_gain`, `kern.surface_mic_quiet=0` |
| Cameras | 🟡 | Front OV02C10 and rear OV13B10, as cameras macOS can use, in every entry. Preview, recording and playback in QuickTime Player are right, colours too; both previews run in Photo Booth and the rear one is the right way up (run on `4ee52ed`). Photo Booth has a white strip in the lower part of its window: with two 4:3 sizes offered as well (run on `1621796`) it still takes the largest, 1920x1080, the strip stays, and its own line in the log about a transform that "contains NAN values" is still there once. So it is not known yet whether the picture's proportions are the cause. `kern.surface_camera_wide=0` leaves 1920x1080 out, so that the largest size is 1440x1080 (4:3), to tell the two apart 🧪. The light and the supply of the sensors are one pin. The infrared camera will not be done | `surface-camera=0` leaves them out; `kern.surface_camera_mirror=1` mirrors the front one; `kern.surface_camera_rear=0` to `3` turns the rear one; `kern.surface_camera_wide=0` leaves 1920x1080 out |
| Volume buttons | ✅ | Both work, in every entry (run on `4ee52ed`). The one next to the power key is volume up, the other one volume down; volume down hangs on another bus of the power chips | switch `vol` (both), `vol:3` (up alone); `kern.surface_volume_swap=1` changes them round |
| Auto brightness, auto rotation | 🧪 | The light and motion sensors hang on the audio processor, which wants their settings served to it and a place to write its own register. Run on `1621796` (the second start after the register was written): the processor named `accel` (motion) and `ambient_light`, both were switched on, and in six minutes not one value came back; of some eighty questions by name six were answered. The likely cause is one item of the requests: they said "do not wake the asker for this", and the sensor core, which is not told that the main processor is awake, holds such data back. Requests now go out first as Linux's client library makes them (the application processor, always delivered), and while a sensor is on and silent the three other forms follow in turn; the one that brings a value is kept 🧪. Questions by name go out one at a time. The log says for each sensor how many packets and values came and of which kinds. The light goes to macOS's own automatic brightness; the picture turns by which side is up, and the menu bar tool can lock that. In the start without a key only | switch `sens`; `sysctl kern.surface_light kern.surface_side` shows the values |
| External display | 🧪 | USB-C DisplayPort. Two of four steps are written: the port's plug reports, and reading a display's abilities and identity once one is plugged in. There is no display at hand to test with, and no picture yet | switch `dp` |
| Hardware video decoding | 🟡 | The video unit powers up, reaches memory, starts its firmware and decodes one built-in H.264 picture right, and everything is put back afterwards. Microsoft's firmware refuses this chip's only core; the way round it is one two other projects published ([`package/video`](../package/video/README.md)). Playback is still decoded by the processor. Not done: pictures of any size, H.265 / VP9 / AV1, and the side that hands it to macOS's playback | `sudo sysctl kern.surface_video=4`, then read `kern.surface_video`: 4 is a pass |
| 90 Hz | 🟡 | The panel can do it (Microsoft says up to 90 Hz). Its link's fastest rate is 2.7 Gbit/s, of which 90 Hz takes 89 %, and there is no other link to change to. Earlier runs: 89 to 90 Hz counted, not one line of pixels late, the panel reporting lock and sync after the link was trained anew, and the picture garbage. `1621796` sent seven timings and was filmed: the firmware's own 60 Hz timing, put through the same stop, training and start, kept its picture and the panel's checksums; the other six lost both, among them 60 Hz at 67 % of the link, two different ways of packing, and 75 Hz (black). So neither the link's filling nor the frame's length nor one way of packing is the cause by itself; those six changed the clock, the clock ratio the panel is told and the packing words together. The film shows the picture squeezed and repeated with every line broken, and at 90 Hz the lowest fifth or so black. Written and not yet run: `94` is ten timings now, each one thing away from the one that works (the panel told that the timing may vary; the clock ratio told wrongly on purpose; other packing words that fit; ones that cannot; a longer frame; the clock moved by a third of a thousandth; the clock 2 % faster); the single change that breaks the picture names the cause | `sudo sysctl kern.surface_hz=90` tries for 20 seconds (two parts) and goes back by itself; `91` and `92` stay, one way or the other; `93` is a try of 8 seconds with the panel put to sleep first; `94` is ten timings of about 3 seconds each, back by itself after some 40 seconds; `60` goes back |

## System features

| Item | | Where it stands | Switches and commands |
| --- | :-: | --- | --- |
| Login, Safari, clock | ✅ | Logs in by itself with the account made at the build. Safari opens web pages. The time is right after a start; the time zone is chosen by hand once |  |
| Apple account | ✅ | Signing in works. Every start gives macOS this machine's own serial number, board number and network identifier: made once at random on the owner's computer, belonging to no real device (row 12 of the README's table of changes). Typing one in by hand is not offered | switch `id` |
| Location | ✅ | Apple Maps shows where the machine is (by Wi‑Fi scans) | `surface-loc=0` is off |
| AirDrop | 🟡 | With Wi‑Fi left, or joined on one of AirDrop's own channels (6, 44, 149), files go both ways with an iPhone. Joined on another channel (52, say) the iPhone does not see this machine yet: a router whose 5 GHz is set to 149 needs no leaving. The six-figure code depends on a registration with Apple this machine cannot have and is switched off (row 14 of the table of changes). In the everyday entry too from this version on | `awdl=1`; `kern.surface_airdrop_near=2` keeps both channels, `0` is off |
| Menu bar tool | ✅ | A branch of ErhaiStatus (`olunx/ErhaiStatus`, `surface`): CPU, memory, network and temperatures in the menu bar; its panel has the switches for mobile data and roaming, the data counters, the choice of operator, the display size, which way up the upright size is, Lock Rotation, the on-screen keyboard, the restart to Windows and the copy of the logs to the system disk. When it does not compile, the build keeps the older 5G tool | `SURFACE_MENU=old` at the build takes the older tool |
| On-screen keyboard | ✅ | For use without the cover: macOS's own Accessibility Keyboard, in every entry (run on `4ee52ed`). On the desktop it stays away until "On-Screen Keyboard" is switched on in the menu bar tool, and its own close button counts too; at the login window and on the lock screen it comes by itself while no keyboard is there. Its size is changed by dragging a corner, and macOS remembers it | `kern.surface_osk`; `surface-osk=0` in the boot arguments keeps it away; `SURFACE_OSK=0` at the build leaves it out |
| Restart to Windows | ✅ | Key 4 in the boot menu, or "Restart to Windows" in the menu bar tool: the next start is Windows, the one after it this port's menu again. With Secure Boot off Windows asks for the BitLocker recovery key every time | `sudo sysctl kern.surface_windows=1`, then restart |
| Apple Music's own player | ❌ | The songs are protected by FairPlay, and before playing a device proves itself to Apple with keys in a real Mac's hardware, which this machine has not. Forging that is not done here. music.apple.com in a browser works |  |

## Optimisation

| Item | | Where it stands | Switches and commands |
| --- | :-: | --- | --- |
| Start-up time | ✅ | About 55 seconds to the desktop (86 before): the GPU runs from the start, and "WindowServer quit unexpectedly" is gone. Since `4ee52ed` the system disk is read twice as fast and the login window comes at about 13 s after the start where it came at 18; the time to the desktop has not been measured again |  |
| System disk reads | ✅ | Through `7da774c` the data of a read came into the memory of the USB controller, which the processor does not cache, and was copied out of there; that copy was half to three fifths of the time a read took, which is why the T7 and the D500 both gave 35 to 40 MB/s. Now the data comes into ordinary memory whose cache lines are dropped after every command, a read command is up to 128 KiB instead of 64, and at every start eight places of the disk are read the old way and the new way; one byte of difference or one failed command and the old way stays. Run on `4ee52ed` (the D500): the eight places alike; 64 KiB copied out of the old memory in 881 us and out of the new in 16; 60 to 73 MB/s for the system; threads waited 276 s for the disk in all where they waited about 880; the login window about 5 s earlier. Writes are unchanged. Not done: several commands at once, and the same change for the reader of the internal disk | `surface-read=0` (the old way), `1` (the memory only), `2` (long commands too, the default) |
| GPU frequency | 🟡 | Follows the load between 410 and 760 MHz. 915 MHz has not been tried | `surface-gpu-opp=N` sets the ceiling |
| The chip's system cache for the GPU | ✅ | The firmware gives the GPU's two caches no share. They are set up by Linux's table and switched on, every value read back after it is written. How much faster or cooler that is has not been measured | `surface-gc=0` is off |
| Processor at rest | ✅ | Idle cores wait in the firmware's retention state (the first core too) and the Wi‑Fi thread rests longer. About 1 W less from the battery with the screen on and nothing to do. Powering cores down has not been tried | `surface-idle=0`, `surface-rest=0` are off |
| Processor speed following the load | ✅ | Follows the load: at rest mostly on the lowest step, under load up to the highest the controller itself names, 3900 MHz measured and never above the firmware's. Browsing does not feel slower | switch `perf:6`; `sudo sysctl kern.surface_cpu_governor=0` stays at the ceiling |
| 14 GB of memory | ✅ | The default |  |
| 5G background traffic | ✅ | The interface is marked as metered; background downloads are a fraction of before |  |
| Sleep power | 🟡 | Cover closed, on battery, started from the USB disk: about 4 W before, a tenth of the battery for an hour of sleep. The cores are off and nearly everything else stays powered. More is switched off for the length of a sleep, level by level: 1 the picture is no longer fetched and sent, and the last core rests in the firmware's state until an interrupt; 2 the GPU and the USB port that is empty as well; 3 the USB link of the system disk; 4 the cluster the cores are in. Level 1 ran (`4ee52ed`, a sleep of 2.7 hours, about 3.4 W, awake as it should be) and is the default. Level 2 ran on `1621796`: down as it should be, and on waking the GPU's power controller failed to start three times (its own way to the chip's power management had been put to sleep with the GPU and was not woken before the start), so the GPU stayed off, the screen grey, and the machine hung soon after. Now that way is woken before the start, as Linux and another port do 🧪. Levels 3 and 4 are not tried | `sudo sysctl kern.surface_sleep_save=N` (0 to 4, until the next start; 1 by default) |
| Native Metal (no Vulkan in between) | 🟡 | NativeMetal with an X2-45 of this port's ([`patches/native-metal`](../patches/native-metal/README.md)), an entry of its own (key 3). It was garbled in many places: drawing began before the constants of the vertex positions were in place. With the shaders writing those constants themselves, as the Adreno 840 port does, the run on `4ee52ed` is not garbled any more and the self-check has 38 of 38 right. The owner found that start not smooth enough: every shader was compiled for the first time. `1621796` was the second start with the same compiler revision, 155 of 192 shader requests were served from the stored ones, and the owner found it as smooth as the everyday entry; the window server's processor time in the logs is about the same in both, so they do not show native Metal to be cheaper | switch `metal:1`; `SURFACE_NATIVE_METAL=0` at the build leaves it out |
| On the internal disk beside Windows | 🧪 | Written and shut: the installer copies the running system from the USB disk, the kernel can start from the internal disk, and the loader can put itself in front of Windows and take itself out again. Run against a model and in an emulator with two disks, not on the machine. A compile-time switch in every build (`SURFACE_INNER_WRITES`, fixed at 0) stops every write until the owner allows it | `sudo sysctl kern.surface_inner=2` plans only, reading |
| Starting with Secure Boot on (no red lock) | 🧪 | Written, off by default: Microsoft's signed shim starts the loader and DarwinBoot.efi with the owner's own signature. Run in an emulator that enforces Secure Boot; not on the machine, where a key has to be enrolled by hand once | `SURFACE_SECUREBOOT=1` at the build |


## What each boot menu entry has

| Key | Entry | What is in it |
| :-: | --- | --- |
| none | Everything under test | All of the everyday entry, and what the machine has not confirmed yet: the sensors, a USB 3 device plugged in while running, the record of a sleep |
| 2 | Everyday, and the way back | Everything that has run on the machine: display, input, Wi‑Fi, Bluetooth, 5G, sound, sleep, the Apple account, location, AirDrop, the cameras, both volume buttons, the on-screen keyboard, the processor's speed by the load |
| 3 | Native Metal | The everyday entry with the NativeMetal plug-in, without AirDrop (the boot arguments have no room for it). It may not reach a desktop |
| 4 | Windows | For this one start |

## Known problems

- Short battery life: about 3.4 W asleep with the cover closed; the chip does not reach its deep sleep yet.
- Now and then a stripe of noise at the top edge of the screen.
- 5G: macOS downloads in the background. Switch mobile data off when you do not need it, or shut down.
- Wi‑Fi: a phone's hotspot is missing from System Settings' list (it is in the menu bar's, and joins); System Settings has no Personal Hotspot row.
- AirDrop: with Wi‑Fi joined on a channel other than 6, 44 or 149 the two devices do not see each other.
- Photo Booth: a white strip in the lower part of its window (corrected, not run).
- 90 Hz: the rate is reached and the picture is garbage; the run of seven timings showed that only the firmware's own works; the cause is not found, and the next build's ten timings change one thing at a time.
- A USB 3 device plugged in while running gets USB 2 speed only.

## What is next

1. Build and run what is marked 🧪: 4:3 pictures for Photo Booth, the sensors' second start, levels 2 to 4 of the sleep, a second start of native Metal.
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
| 2026-12-29 | Build `4ee52ed`: volume down, the on-screen keyboard, the rear camera's direction, the screen stopped over a sleep and the system disk read twice as fast all passed and are every entry's default; native Metal is not garbled any more; 90 Hz still flickers |
| 2026-12-29 | Build `1621796`: the everyday entry (key 2) has everything that passed on the build before and shows the login window after 12 seconds; native Metal is smooth from its second start on; the sensors are found and give no value; after sleep level 2 the GPU does not start again; the seven timings for 90 Hz were filmed, and only the firmware's own works |
