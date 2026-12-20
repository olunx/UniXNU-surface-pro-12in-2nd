# UniXNU-surface-pro-12in-2nd

Experimental [UniXNU](https://github.com/UniXNU/UniXNU) bring-up repository for the **Microsoft Surface Pro 12-inch (2nd Edition)**, model 2150 (5G for Business), Snapdragon X2 Plus `X2P-42-100` (Kalambo).

**Hardware: Stage 1 reached (2026-12-20).** XNU boots on one core from the stock Surface UEFI at EL2 and runs to the root device wait; storage is the next stage. History of the bring-up: On 2026-12-20 the first build started from USB on the machine (Secure Boot off): the UniXNU menu and DarwinBoot ran and found the memory window and the panel, then the screen stopped at the handoff to the kernel. A second boot showed that the firmware enters at EL2 and that ExitBootServices succeeds; the stop was the cache flush of window memory the firmware does not map. A third boot skipped that memory, reached XNU's entry at EL1 and stopped on a pointer-authentication key write trapped to EL2. With that fixed, the fourth boot ran the kernel through VM, scheduler and corecrypto start-up with its text console on the panel, and panicked at the first interrupt, before the interrupt controller driver had started. The fifth boot passed that point and stopped in IOKit matching on a CPU description mismatch; the sixth boot showed the same stop with one core described, which points at the interrupt controller driver refusing this machine's GICv4; the build now accepts it and names any failing step. It is not a macOS installer and it is not usable for daily work.

Forked from [ccmd16/UniXNU-yoga-slim7x](https://github.com/ccmd16/UniXNU-yoga-slim7x) at `2ad5ffd9a88fc9cc5e6eb3a124ef29a65edeb5f5`. All credit for the X1E baseline (boot chain, patches, package sources, CI) belongs to that project and to UniXNU. Files keep their `yoga` names where they are still the unchanged X1E sources.

## Hardware target

| Component | Surface Pro 12-inch 2nd Edition (2150) |
| --- | --- |
| SoC | Snapdragon X2 Plus `X2P-42-100` (Kalambo): the Glymur platform with only CPU cluster 1 enabled, 6 Oryon cores, MPIDR `0x10000`..`0x10500` |
| Interrupts | GICv3-compatible, distributor `0x17000000`, redistributor frames of the six cores at `0x17200000`..`0x17340000` |
| Memory | 16 GiB LPDDR5X (SK hynix) |
| Storage | 512 GB UFS, Samsung KLUFG8RHKF (not used by this repository) |
| GPU | Adreno X2-45 |
| Wi-Fi / Bluetooth | FastConnect 7800, PCI `17cb:1107` |
| Modem | Snapdragon X65 (SDX65) on PCIe, PCI `17cb:0308` |
| Display | 12-inch 2196x1464 eDP panel through the stock UEFI GOP |
| Firmware | Stock Surface UEFI 10.5150.155 (2026-11-05), Secure Boot on, BitLocker on |

CPU and interrupt-controller values come from the ACPI tables dumped on the owner's machine; memory, storage, GPU, radios and firmware version come from a Windows inventory of the same machine. The CPU and interrupt-controller values agree with mainline Linux `glymur.dtsi` and the `kalambo.dtsi` accepted for Linux 7.5.

## What differs from the X1E baseline

- `dts/surface_pro_12in_2nd.dts`: six CPUs, the redistributor frames of the enabled cores only, board identity.
- `board.toml`: board identity; the boot arguments that make the inherited package touch X1E hardware (`yoga-gpu-live`, `yoga-gpu-bringup`, `yoga-cx-probe`, `gpu-metal`, `gpu-addon`, `gpu-owned-coherent`, `yoga-usb-cdc`) are not passed.
- `tools/patch-darwinboot-el2.py`: APSS watchdog address `0x17600000` (Glymur) instead of `0x17410000` (Hamoa).
- CI also packs a plain Stage 1 ESP without the USB root.

Everything else is still the X1E source: the SM8750 Oryon kernel fragment, the Hamoa patch series, the USB, GPU, thermal and frequency code in `package/`. Their hardware addresses are **not valid for this board**.

## Stage 1 goal

The XNU kernel prints its early log on the built-in screen, booted from an external USB stick through `UniXNU.efi` and `DarwinBoot.efi`. A stop or panic after the early log is the expected result.

Use only the CI artifact `surface-pro-12in-2nd-stage1-esp`. Do **not** boot the `usb-root-esp` artifact on a Surface: it passes `yoga-usb-root=1`, which starts X1E-specific USB, thermal and frequency register access.

Requirements for the test: Secure Boot off, boot from USB allowed, BitLocker recovery key saved beforehand. The test writes only to the USB stick; the internal UFS and the Windows boot entries are not touched.

## Not verified yet

- Whether the Surface firmware allows Secure Boot off and USB boot of an unsigned loader.
- Exception level at handoff, and whether pointer authentication is usable at EL1.
- `timebase-frequency` (X1E value kept) and the DRAM windows of the 16 GiB model (X1E span kept).
- Cluster numbering: all cores have MPIDR Aff2 = 1, there is no cluster 0.
- The Surface keyboard and touch go through the Surface Aggregator Module; no macOS driver exists.
- The Adreno X2-45 is not covered by the inherited GPU code.
- The physical memory map could not be read from Windows; whether the inherited 6 GiB owned window fits is unknown.

## Verification

From the companion UniXNU checkout:

```sh
./unixnu defconfig surface_pro_12in_2nd_macos_defconfig -D ../UniXNU-surface-pro-12in-2nd
./unixnu status --json -D ../UniXNU-surface-pro-12in-2nd
python3 scripts/porting-record.py check --device ../UniXNU-surface-pro-12in-2nd
```

The porting record is [porting.toml](porting.toml).
