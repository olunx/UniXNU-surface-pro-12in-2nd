# The video unit (hardware decoding)

The headers that drive the chip's video unit, used by `package/yoga-usb/SurfaceVideo.cpp` (`sudo sysctl kern.surface_video=1` to `5`).
Host tests: `tests/surface-video.sh`, `tests/surface-video-kernel.sh <UniXNU-sheng checkout>`.

**Where it stands (2027-01-01).** The unit decodes H.264, H.265, VP9 and AV1 right on the machine: level 4 (one built-in 320x240 picture) on build
`8d4626a`, level 5 (six streams of real sizes) on build `41acc4f`, 6 of 6, the first picture after 14 to 23 ms. Everything is switched off again
afterwards. macOS does not know of the unit yet: its playback is still decoded by the processor, and handing it over is not begun.

`kern.surface_video=5` goes on to six short streams of real sizes, each run the way a player runs one (four
pictures, the later ones depending on the earlier ones, then the end of the stream): H.264, H.265, VP9 and AV1 at 1920x1080, H.264 and ten-bit H.265 at
3840x2160. Every picture is compared with what a software decoder makes of it, and the log has one line a stream: right or not, and how long each
picture took. A stream that fails does not keep the others from being tried. It needs 384 MiB of memory while it runs.

| File | From | Licence |
| --- | --- | --- |
| `VideoHfi.h`, `VideoSession.h`, `VideoStreamState.h`, `VideoDiagnostics.h`, `VideoFixture.h`, `VideoOps.h`, `vt/Sm8750VideoCaps.h` | [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos) 1.0.1 (Leo Zhang), changed where the file says so | BSD-2-Clause-Patent (`LICENSE`) |
| `VideoHw.h`, `VideoSmmu.h`, `VideoBuffers.h` | rewritten after the same project's | BSD-2-Clause-Patent |
| `VideoPower.h`, `VideoBringup.h` | written for this port after the same project's, with Linux's order and values | GPL-2.0-only |
| `VideoGeometry.h` | the same project at 1.0.0 (`4c19514f`): how large each buffer is for a codec and a size, after Linux's `iris_vpu_buffer.c`; here the buffer of type 5 for AV1 alone | GPL-2.0-only |
| `VideoSamples.h` | `tools/gen-surface-video-samples.py`: pictures, streams and sums all made there | BSD-2-Clause-Patent |
| `SurfaceVideoTables.h` | `tools/gen-surface-video-tables.py` from Linux and patches to it; sources and their SHA-256 in the file | GPL-2.0-only |

## The unit and its firmware

- The unit is Glymur's (`iris`, version register `80520000`) with one core. The fuse word (`88000800`) says so; it is the same on Mahua.
- The firmware is `qcvss8480.mbn` from the owner's own Windows drivers; `tools/fetch-wireless-fw.py --local` puts the newest into the boot bundle as
  `vss.mbn`. It is not redistributable, and neither is a bundle with it.
- Microsoft's version (`video-firmware.3.6-aeb98f00`, up to at least July 2026) reads the fuses the wrong way round and refuses the only core there is.
  [theflyingrahul/linux-hp-omnibook-5-glymur](https://github.com/theflyingrahul/linux-hp-omnibook-5-glymur) (`846cc5c6`) found how to have it work:
  the core is named with 4, with 2 just before a port starts, and with 4 again after it. `VideoBringup.h` does that when the fuses and the version
  call for it. Qualcomm's later firmware (`vfw-3.6`) needs none of it.
- The region kept for the firmware is `0x92900000`, 12 MiB, and it fills it. The sound buffer used to lie at its end; it is at `0x928f0000` now
  (`SurfaceAudio.cpp`).
- On a machine without Qualcomm's hypervisor the firmware's own stream (`0x19e2`) needs an entry in the I/O memory unit before it is started
  ([rygo6/Surface8-Arch](https://github.com/rygo6/Surface8-Arch), `docs/video.md`: without it that machine restarted).
