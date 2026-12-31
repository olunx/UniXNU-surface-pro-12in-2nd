# Native Metal for the Adreno X2-45: work in progress

**Where it stands (2026-12-31).** It draws the start without a key (switch `metal:1` in that start's list, `board.toml`); the everyday
entry (key 2) stays AdrenoMetal with Turnip until this one is moved there. Built on the owner's Mac. In builds `c67f21a`, `9086de5` and
`8d4626a` the desktop came up garbled in many places, while the contents of web pages and video were right. Revision `4f4084c` corrected
the likeliest cause ("Finding the garbled picture's cause" below) and ran in build `4ee52ed` (2026-12-29): nothing garbled, the self-check
38 of 38 right; that start compiled every shader for the first time and was not smooth. On `1621796` and `9366261` (stored shaders) the
owner found it as smooth as the everyday entry or smoother. Since `02de268` it is in the start without a key, in one start with AirDrop,
the cameras and the sensors: the desktop was right, and Photo Booth ended at once, because the plugin compiles shaders inside the process
and Core Image's need a header only the system's compiler service has (`CIKernelMetalLib.h`); a missing header now goes to that service,
and on `2dcf9b2` and `a042203` (2026-12-31) Photo Booth is right and the owner saw nothing garbled. Since `ff69f2d` (run on the machine, 2026-12-31, the desktop and the turn to the upright size right) the everyday entry (key 2) draws with it too; the self-check and the look at the plugin's log stay with the start without a key.

The userland lives in the owner's fork of the component, and no longer as
patches here:

| What | Where |
| --- | --- |
| Source | `olunx/NativeMetal`, branch `surface-x2-45` |
| Revision | `c84ae8ed43bf9716de87d56ebdbdb458e9c1b1ae` |
| Base | `deanu/NativeMetal-A830` `9cf9cce` (the Gen8 work of `UniXNU/NativeMetal` pull request 97) |
| Kernel side | the framework's `Adreno740` service with this repository's Gen8 backend (`patches/adreno740`); the userland is built **without** its `a830-direct` switch, so it speaks the same tunnel (open type 0x4147) AdrenoMetal uses today |

## What the fork has for this chip

| Part | State | Check |
| --- | --- | --- |
| Chip constants, profile, lookup | done | `cargo test -p backend-xnu-adreno` |
| The backend accepts the chip; simulated kernel `x2-45` | done | `cargo test -p native-metal-v2-ffi` (44 pass) |
| Chip tests in the emitter: generation where it is hardware, exact id where it is one port's policy | done | `tools/test-a830` (74 checks), `a8xx_pipe_limits_test` emits system-memory and tile passes for the X2-45 |
| Tile geometry of two slices (64 x 32 alignment, 0xa80000 less four cache units) | done, not confirmed on hardware | `a8xx_x2_45_tiles_test`, `cargo test -p metal-plan` |
| Rendering mode | system memory for every process until the tile geometry is confirmed (`NATIVE_METAL_X2_45_GMEM=1` gives the planner's choice back) | read only; the plugin is not compiled on the host |
| LRZ | off; the two-slice layout is written by rule from Mesa's block table and waits behind `NM_X2_45_LRZ=1` | emitter tests |
| Shader compiler | takes the chip, compiled with the A840's Mesa entry of the same generation | not built on the host (needs the pinned Mesa tree) |
| UBWC for owned targets | off (linear and TILED_6_3), as the A830 before its opt-in | `x2_45_batch_flags_have_no_ubwc` |

## In the build

| Part | Where | State |
| --- | --- | --- |
| Plugin build | `tools/build-native-metal.py`, called by `tools/build-surface-gpu-addon-ci.py` once the everyday plugin is built | runs on the owner's Mac since `c67f21a`. Runs the fork's `tools/build-bundle` with `NM_FFI_FEATURES=""`, keeps the result per revision in `cache/native-metal/` |
| In the payload | `GPUBundles/NMAdrenoMetal.bundle`, beside the everyday `NativeAdrenoMetal.bundle`; its code hashes go into the same trust-cache module | follows from the addon script's `--extra` |
| Choice at a start | `metal:1` in `surface-on`: the kernel publishes `NMAdrenoMetal` / `NMAdrenoMetalDevice` (`YogaAdrenoRuntime.cpp`) | on the device since `c67f21a` |
| Menu | no entry of its own since 2026-12-29: `metal:1` is in the list of the start without a key (`board.toml`) and, after `a042203`, in the everyday entry's (`boot-menu.toml`); key 3 is Windows. Before that: entry `metal`, key 3 | `tests/boot-args.py`, `tests/native-metal.py` |
| Scanout rule | accepts 2196 x 1464 (the rule is not on the plugin's live path) | `cargo test -p metal-plan` |
| Display driver at the framework's revision (GopFramebuffer `c24022f`, reference `70a7880`) | `scripts/build-yoga-display.py` serves both revisions; `SURFACE_GOP=old` builds `2bb3503` as every device run so far | `tests/display-fit.py` on both; the changed source of both passes a syntax check against the kernel headers |

`SURFACE_NATIVE_METAL=0 tools/build-local.sh ...` leaves the plugin out of a build.

## Open

- The garbled picture: gone since `4ee52ed`; how its cause was found is the next part.
- Tile memory. Every pass is drawn in system memory until the two-slice tile geometry is confirmed on the machine
  (`NATIVE_METAL_X2_45_GMEM=1` gives the planner its choice back).
- LRZ and UBWC for owned targets are off.
- The vendor name Apple's OpenGL-on-Metal wants was corrected in the other plug-in only (round 40's Safari finding).
- Speed. In one short stretch 8 % of the frames waited for the GPU where the everyday plug-in had 74 %; what is left of that once the
  picture is right is to be measured.

## Finding the garbled picture's cause

`package/gpu-check/main.m` (2026-12-28) draws 38 things whose every pixel is known, reads them back and
says which come out wrong, where, and in what pattern. `tools/build-gpu-check.py` runs it on the building Mac first, where all have to
pass. In the start that draws with native Metal (entry 3 then, the start without a key since 2026-12-29) it runs by itself 45 s into the start, ten times: as any program, under the window server's name (the plug-in
goes by the name for some choices), and with one part of the plug-in switched off at a time (`CHECK_ROUNDS` in
`tools/build-wifi-log.py`). The log lines begin with `Surface GPU check`.

On the device (build `9086de5`, boot 51): the first round had `fetch` and `fetch-screen` wrong (16 draws that each add to the pixel
underneath came out as 12, everywhere but in one pixel), the other five rounds everything right. The first round alone had to compile its
shaders. Since then (not run): the X2-45 waits in two steps before such a draw (`1c07b72`, `NATIVE_METAL_FB_FETCH_DRAIN=3`; 1 is the old
way), two more checks say which of the 16 draws are missing (the first ones: their shader was not there yet; here one, there another:
they did not wait for each other), and three more rounds repeat these checks without the shader store.

Taken from upstream since (2026-12-29, not run): unbound texture and sampler slots of an argument buffer hold valid empty descriptors in this
chip's layout, no zeros; after a split of the command stream the descriptor bases are set again (`6790a6d`; the emitter splits between
passes, and every pass sets its bases, so this one is a precaution); Core Image's joined kernels with names longer than 255 bytes are
found (`80ef94b`). Host test: `a8xx_bindless_split_test`. The upstream changes for the Adreno 740 and 750 alone were left.

Build `8d4626a` on the device (2026-12-29, third start): 38 of 38 right in seven rounds, and in the rounds that repeat the draws that read
what is under them 2 of 24, 1 of 114, 6 of 24 and 8 of 24 wrong. The same draws were missing in the small target and in the
large one, which no cache can do; and in one picture the right pixels had the shape of the full-screen triangle at 0.26 of its size, with
its corners where a wrong `w` of the position puts them. So the triangles were wrong, not the reading. The constant part of a vertex
position (its `w` of 1.0) is one of the shader's immediates, and this plug-in loaded those with `CP_LOAD_STATE6`; Mesa's driver never does
on this generation (`load_shader_consts_via_preamble`), and the Adreno 840 port found the same cause for its trails and
woven menus (`mzakamin-hub/UniXNU-iceland`, its patch 0044, already in this fork for that chip). When the X2-45 was added here that option
was left to the A840; since `4f4084c` the X2-45 has it too, and build `4ee52ed` ran without the garbling. The round `loaded` draws the old way, to compare.

Ruled out by reading so far: the display driver does see this plug-in's submissions (28 frames were held for them in boot 49) and
flushes the surface before it copies; the window server's commits are submitted before they return; colour targets are all linear on
this chip in this build, so no tiling or compression layout is involved.

## If a build stops

| Where | What to do |
| --- | --- |
| `display-fit.py` reports a change that does not fit | the framework moved the display driver again; `SURFACE_GOP=old` builds as before |
| the display step, compiler error | send the log; `SURFACE_GOP=old` builds as before |
| the kernel link names an undefined function of the display driver | the driver's optional hooks need placeholders in this build; send the log |
| `build-native-metal.py` | send `cache/native-metal/build-bundle.log`; `SURFACE_NATIVE_METAL=0` builds without the plugin (no entry has a desktop then, since both name `metal:1`; add `surface-metal=0` with `--update-loader --args` for Turnip); a failure there leaves the plugin out and the build goes on |
