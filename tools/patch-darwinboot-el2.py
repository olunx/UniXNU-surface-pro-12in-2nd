#!/usr/bin/env python3
"""Add the Yoga watchdog, EFI boot log, and EL2-to-EL1 handoff to DarwinBoot."""
import argparse
from pathlib import Path

DARWINBOOT_C_OLD = """  if ((Request->KextCount != 0) || (Request->DeviceTree != NULL) || (Request->DeviceTreeSize != 0) ||
      (DarwinCurrentEl () != 4)) {
    Print (L"DARWINBOOT: unsupported inputs or exception level; firmware retained\\n");"""

DARWINBOOT_C_NEW = """  if ((Request->KextCount != 0) || (Request->DeviceTree != NULL) || (Request->DeviceTreeSize != 0) ||
      ((DarwinCurrentEl () != 4) && (DarwinCurrentEl () != 8))) {
    Print (L"DARWINBOOT: unsupported inputs or exception level EL%u; firmware retained\\n",
           (UINT32)(DarwinCurrentEl () >> 2));"""

ENTER_DECL = "VOID EFIAPI DarwinEnter (UINT64 Args, UINT64 Entry, UINT64 Memory, UINT64 Size, UINT64 VideoBase, UINT64 VideoBytes);"
ENTER_DECL_YOGA = """UINT64 EFIAPI DarwinYogaArmWatchdog (UINT64 Ticks);
VOID EFIAPI DarwinEnter (UINT64 Args, UINT64 Entry, UINT64 Memory, UINT64 Size,
                         UINT64 VideoBase, UINT64 VideoBytes, UINT64 Yellow, UINT64 RowBytes, UINT64 ApssArmed);"""

READ_FILE_DECL = "STATIC\nEFI_STATUS\nReadFile ("
# The kernel has no driver for this machine's clock chip. The firmware's time goes to it as rtc=SECONDS, the time (1970 = 0) at which the
# processor's counter stood at 0, if the line has room for it; SurfaceClock.cpp sets the calendar from it.
CLOCK = r"""// 0: the firmware has no clock, or one that nobody has set.
STATIC
UINT64
SurfaceClock (VOID)
{
  EFI_TIME  Time;
  INT64     Year, Era, Day, Seconds;

  if (EFI_ERROR (gST->RuntimeServices->GetTime (&Time, NULL)) || (Time.Year < 2026) || (Time.Year > 2099) ||
      (Time.Month < 1) || (Time.Month > 12) || (Time.Day < 1) || (Time.Day > 31)) {
    return 0;
  }
  // Days since 1970 of a date, years counted from March.
  Year    = (INT64)Time.Year - ((Time.Month <= 2) ? 1 : 0);
  Era     = Year / 400;
  Day     = (153 * ((INT64)Time.Month + ((Time.Month > 2) ? -3 : 9)) + 2) / 5 + Time.Day - 1;
  Day    += (Year - Era * 400) * 365 + (Year - Era * 400) / 4 - (Year - Era * 400) / 100 + Era * 146097 - 719468;
  Seconds = Day * 86400 + (INT64)Time.Hour * 3600 + Time.Minute * 60 + Time.Second;
  // 2047: local time of an unnamed zone, as Windows keeps it. Taken as it is; the network's time puts it right.
  if (Time.TimeZone != 2047) { Seconds += (INT64)Time.TimeZone * 60; }
  return (UINT64)Seconds - READ_SYSREG (cntpct_el0) / READ_SYSREG (cntfrq_el0);
}

STATIC
VOID
SurfaceAddClock (CHAR8 *Line, UINTN Size)
{
  UINT64  Zero   = SurfaceClock ();
  UINTN   Length = AsciiStrLen (Line);

  if ((Zero != 0) && (Length + 16 <= Size)) { AsciiSPrint (Line + Length, Size - Length, " rtc=%Lu", Zero); }
}

"""
CLOCK_OLD = "  CopyMem (Args->CommandLine, CommandLine, sizeof (CommandLine));"
CLOCK_NEW = "  SurfaceAddClock (CommandLine, sizeof (CommandLine));\n" + CLOCK_OLD
BOOT_LOG = r"""// Append to the volume that supplied the selected boot entry, while Boot Services are active.
STATIC
EFI_STATUS
YogaAppendBootLog (EFI_HANDLE Volume, CONST CHAR8 *Event)
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_STATUS                       Status;
  EFI_STATUS                       CloseStatus;
  EFI_TIME                         Time;
  CHAR8                            Clock[48];
  CHAR8                            Line[416];
  UINTN                            Length;
  UINTN                            Written;

  Status = gBS->HandleProtocol (Volume, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  if (EFI_ERROR (Status)) { return Status; }
  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status)) { return Status; }
  Status = Root->Open (Root, &File, L"EFI\\UniXNU\\yoga-boot.log",
                       EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
  if (EFI_ERROR (Status)) {
    Root->Close (Root);
    return Status;
  }

  if (EFI_ERROR (gST->RuntimeServices->GetTime (&Time, NULL))) {
    AsciiSPrint (Clock, sizeof (Clock), "rtc=unavailable");
  } else {
    AsciiSPrint (Clock, sizeof (Clock), "rtc=%04d-%02d-%02dT%02d:%02d:%02d tz=%d",
                 (UINT32)Time.Year, (UINT32)Time.Month, (UINT32)Time.Day,
                 (UINT32)Time.Hour, (UINT32)Time.Minute, (UINT32)Time.Second, (INT32)Time.TimeZone);
  }
  Length = AsciiSPrint (Line, sizeof (Line), "yoga-boot-v1 %a ticks=%Lu hz=%Lu %a\r\n",
                        Clock, READ_SYSREG (cntpct_el0), READ_SYSREG (cntfrq_el0), Event);
  Status = File->SetPosition (File, MAX_UINT64);
  if (!EFI_ERROR (Status)) {
    Written = Length;
    Status = File->Write (File, &Written, Line);
    if (!EFI_ERROR (Status)) {
      Status = (Written == Length) ? File->Flush (File) : EFI_DEVICE_ERROR;
    }
  }
  CloseStatus = File->Close (File);
  Root->Close (Root);
  return EFI_ERROR (Status) ? Status : CloseStatus;
}

// Match the return codes in DarwinYogaArmWatchdog.
STATIC
CONST CHAR8 *
YogaApssResult (UINT64 Result)
{
  STATIC CONST CHAR8 *CONST Names[] = {
    "armed", "translation-fault", "not-device-memory", "not-identity-mapped",
    "already-enabled", "enable-readback", "bark-readback", "bite-readback", "not-el2", "skipped"
  };

  return (Result < ARRAY_SIZE (Names)) ? Names[Result] : "unknown";
}

"""

BOOT_ARGS_END = """  Root = NULL;
  Image = NULL;"""
WATCHDOG_TEST = """  EarlyReset = DarwinBootArgDisabled (CommandLine, "yoga-early-reset=1");
  // The firmware timer only covers the portion before ExitBootServices.
  FirmwareWatchdog = gBS->SetWatchdogTimer (45, 0x10000, 0, NULL);
  AsciiSPrint (WatchdogLog, sizeof (WatchdogLog), "%a begin efi-watchdog=%Lx",
               AsciiStrCmp (CommandLine, "yoga-watchdog-check=1") == 0 ? "watchdog-check" :
                 (EarlyReset ? "xnu-early-reset" : "xnu"),
               (UINT64)FirmwareWatchdog);
  Status = YogaAppendBootLog (Request->Volume, WatchdogLog);
  if (EFI_ERROR (Status)) { Print (L"YOGA: boot log unavailable: %r\\n", Status); }

  // The standalone entry remains available for firmware diagnostics.
  if (AsciiStrCmp (CommandLine, "yoga-watchdog-check=1") == 0) {
    ApssResult = (DarwinCurrentEl () == 8) ? DarwinYogaArmWatchdog (8 * 32764) : 8;
    if (ApssResult == 0) {
      Print (L"YOGA: checking APSS watchdog (8 s); firmware fallback at 20 s\\n");
      (VOID)YogaAppendBootLog (Request->Volume, "watchdog-check apss-armed bite=8s");
      gBS->Stall (18000000);
      (VOID)YogaAppendBootLog (Request->Volume, "watchdog-check software-reset reason=apss-did-not-reset");
    } else {
      AsciiSPrint (WatchdogLog, sizeof (WatchdogLog), "watchdog-check software-reset apss=%a",
                   YogaApssResult (ApssResult));
      (VOID)YogaAppendBootLog (Request->Volume, WatchdogLog);
      Print (L"YOGA: APSS refused: %a\\n", YogaApssResult (ApssResult));
    }
    gBS->Stall (2000000);
    gST->RuntimeServices->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
    return EFI_DEVICE_ERROR;
  }
  OutsideCount = 0;
  OutsideBytes = 0;
  Root = NULL;
  Image = NULL;"""

TRUST_FREE = '    FreePool (TrustCaches); TrustCaches = NULL;'
TRUST_READBACK = """    // Verify the final ADT pair and bytes while the source is still available.
    if ((U64 ((UINT8 *)(UINTN)(TreeAddress + TrustCacheOffset)) != TrustCacheAddress) ||
        (U64 ((UINT8 *)(UINTN)(TreeAddress + TrustCacheOffset + 8)) != TrustCacheSize) ||
        (CompareMem ((VOID *)(UINTN)TrustCacheAddress, TrustCaches, TrustCacheSize) != 0)) {
      Status = EFI_COMPROMISED_DATA;
      goto Fail;
    }
""" + TRUST_FREE

ENTRY_LOG = '  Print (L"DARWINBOOT: inputs validated; exiting boot services\\n");'
ARM_WATCHDOG = """  // The explicit reset diagnostic can use APSS on firmware that starts at EL2.
  ApssResult = !EarlyReset ? 9 : ((DarwinCurrentEl () == 8) ? DarwinYogaArmWatchdog (28 * 32764) : 8);
  if (ApssResult == 0) { Print (L"YOGA: APSS armed, enable and bite read back (28 s)\\n"); }
  AsciiSPrint (WatchdogLog, sizeof (WatchdogLog),
               "xnu handoff-attempt apss=%a recovery=%a el=%u midr=0x%Lx mpidr=0x%Lx va=0x%Lx pa=0x%Lx window=0x%Lx usable=0x%Lx outside=0x%Lx ranges=%Lu trust-bytes=%Lu gop=%Lux%Lu row-bytes=%Lu bpp=%Lu",
               YogaApssResult (ApssResult), EarlyReset ? "psci-after-PE_init_platform" : "manual",
               (UINT32)(DarwinCurrentEl () >> 2), READ_SYSREG (midr_el1), READ_SYSREG (mpidr_el1),
               Kernel.Base, Address, WindowSize, Args->MemorySizeActual, OutsideBytes, (UINT64)OutsideCount,
               (UINT64)TrustCacheSize, Video[3], Video[4], Video[2], Video[5]);
  Status = YogaAppendBootLog (Request->Volume, WatchdogLog);
  if (EFI_ERROR (Status)) { Print (L"YOGA: unable to persist handoff checkpoint: %r\\n", Status); }
  Print (L"DARWINBOOT: inputs validated; exiting boot services\\n");"""

FAIL_LOG = '  Print (L"DARWINBOOT: boot refused: %r; firmware retained\\n", Status);'
FAIL_RESET = """  AsciiSPrint (WatchdogLog, sizeof (WatchdogLog), "xnu software-reset status=%Lx", (UINT64)Status);
  (VOID)YogaAppendBootLog (Request->Volume, WatchdogLog);
  Print (L"DARWINBOOT: boot refused: %r; resetting in firmware\\n", Status);
  gST->RuntimeServices->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);"""

WATCHDOG_ASM = """// x0=ticks. Firmware must map the APSS registers as identity-mapped Device memory.
// x16/x17 are scratch registers for the common programming sequence.
.macro yoga_arm_watchdog ticks
  mov x16, #0x17600000
  str wzr, [x16, #8]
  mov w17, #1
  str w17, [x16, #4]
  str \\ticks, [x16, #16]
  str \\ticks, [x16, #20]
  dsb sy
  str w17, [x16, #8]
  dsb sy
.endm

ASM_FUNC(DarwinYogaArmWatchdog)
  mov x1, #0x17600000
  mrs x2, sctlr_el2
  tbz x2, #0, 2f
  mrs x2, par_el1
  at s1e2w, x1
  isb
  mrs x3, par_el1
  msr par_el1, x2
  mov w6, #1
  tbnz x3, #0, 1f
  mov w6, #2
  tst x3, #0xf000000000000000
  b.ne 1f
  mov w6, #3
  and x3, x3, #0x0000fffffffff000
  cmp x3, x1
  b.ne 1f
2:
  mov w6, #4
  ldr w1, [x1, #8]
  cbnz w1, 1f
  yoga_arm_watchdog w0
  mov w6, #5
  ldr w1, [x16, #8]
  tbz w1, #0, 1f
  mov w6, #6
  ldr w1, [x16, #16]
  cmp w1, w0
  b.ne 1f
  mov w6, #7
  ldr w1, [x16, #20]
  cmp w1, w0
  b.ne 1f
  mov w0, wzr
  ret
1:
  mov w0, w6
  ret

"""

ENTRY_S_OLD = """  ic iallu
  dsb sy
  isb
  mrs x4, sctlr_el1
  bic x4, x4, #1
  bic x4, x4, #4
  bic x4, x4, #0x1000
  msr sctlr_el1, x4
  isb
  tlbi vmalle1
  dsb sy
  isb
  br x1"""

ENTRY_S_NEW = """  ic iallu
  dsb sy
  isb
  // White, left of the EL2 rectangle: the owned window left the data cache; MMU still on.
  surface_mark 144, 0xFFFF, 0xFFFF, 1
  mrs x4, CurrentEL
  cmp x4, #8
  b.ne 5f
  mrs x4, sctlr_el2
  bic x4, x4, #1
  bic x4, x4, #4
  bic x4, x4, #0x1000
  msr sctlr_el2, x4
  isb
  tlbi alle2
  dsb sy
  isb
  // Cyan at width-228: the EL2 MMU and caches are off.
  surface_mark 288, 0xFFFF, 0xFF00, 0
  // Confirm the counter survived ExitBootServices with its original budget.
  // Some firmware watchdog drivers stop the timer during that transition.
  cbz x8, 10f
  mov x16, #0x17600000
  movz w5, #0xff90
  movk w5, #0x000d, lsl #16 // 28 * 32764
  ldr w4, [x16, #8]
  tbz w4, #0, 11f
  ldr w4, [x16, #20]
  cmp w4, w5
  b.eq 10f
11:
  yoga_arm_watchdog w5
10:
  // RW, with API and APK so that EL1 owns pointer authentication, and ATA as Linux sets for an nVHE
  // host. Third Surface boot: XNU's first write to APIAKeyLo_EL1 trapped to EL2 under RW alone.
  movz x4, #0x8000, lsl #16
  movk x4, #0x0300, lsl #32
  movk x4, #0x0100, lsl #48
  msr hcr_el2, x4
  isb
  msr hstr_el2, xzr
  msr cntvoff_el2, xzr
  mrs x4, hcr_el2
  tbnz x4, #34, 12f
  mrs x4, cnthctl_el2
  orr x4, x4, #3
  msr cnthctl_el2, x4
  mov x4, #0x33ff
  msr cptr_el2, x4
  b 13f
12:
  // E2H reads back set: the core has no E2H0, so CNTHCTL_EL2 and CPTR_EL2 use their EL1-style layout.
  mrs x4, cnthctl_el2
  orr x4, x4, #0xc00
  msr cnthctl_el2, x4
  mov x4, #0x300000
  msr cptr_el2, x4
13:
  // No debug or PMU traps to EL2, all counters to EL1, as Linux leaves MDCR_EL2 for a host kernel.
  mrs x4, id_aa64dfr0_el1
  ubfx x4, x4, #8, #4
  cbz x4, 14f
  cmp x4, #0xf
  b.eq 14f
  mrs x4, pmcr_el0
  ubfx x4, x4, #11, #5
  b 15f
14:
  mov x4, #0
15:
  msr mdcr_el2, x4
  isb
  mrs x4, midr_el1
  msr vpidr_el2, x4
  mrs x4, mpidr_el1
  msr vmpidr_el2, x4
  // Blue at width-264: HCR, timer and trap controls for EL1 are written.
  surface_mark 432, 0x80FF, 0xFF40, 0
  mrs x4, id_aa64pfr0_el1
  ubfx x4, x4, #24, #4
  cbz x4, 6f
  mrs x4, s3_4_c12_c9_5
  orr x4, x4, #0xf
  msr s3_4_c12_c9_5, x4
  isb
  // The firmware leaves its Group 1 interrupts enabled at the CPU interface. Fourth Surface boot: one
  // reached XNU before ArmCpu had installed a handler, and sleh_irq called a null pointer. Under a
  // hypervisor the kernel starts with a quiet virtual GIC; give it the same here. ArmCpu clears the
  // distributor and redistributor enables itself and sets ICC_IGRPEN1_EL1 when it is ready.
  msr s3_0_c12_c12_7, xzr
  isb
6:
  // The firmware's timers stay off as well.
  msr cnthp_ctl_el2, xzr
  msr cntp_ctl_el0, xzr
  msr cntv_ctl_el0, xzr
  isb
  // Orange at width-300: past the GIC system register enable.
  surface_mark 576, 0x8000, 0xFFFF, 0
  mrs x4, sctlr_el1
  bic x4, x4, #1
  bic x4, x4, #4
  bic x4, x4, #0x1000
  bic x4, x4, #0x80000
  msr sctlr_el1, x4
  isb
  tlbi vmalle1
  dsb sy
  isb
  // The loader validated this rectangle against the GOP dimensions.
  // Yellow means EL2 setup reached the last instructions before ERET.
  mov x4, x19
  cbz x4, 7f
  movz w6, #0xFF00
  movk w6, #0xFFFF, lsl #16
  mov x7, #24
8:
  mov x9, #96
9:
  subs x9, x9, #4
  str w6, [x4, x9]
  b.ne 9b
  add x4, x4, x20
  subs x7, x7, #1
  b.ne 8b
  dsb sy
7:
  mov x4, sp
  msr sp_el1, x4
  msr elr_el2, x1
  mov x4, #0x3c5
  msr spsr_el2, x4
  eret
5:
  mrs x4, sctlr_el1
  bic x4, x4, #1
  bic x4, x4, #4
  bic x4, x4, #0x1000
  msr sctlr_el1, x4
  isb
  tlbi vmalle1
  dsb sy
  isb
  // Orange, where EL2 paints yellow: EL1 is past the MMU shutdown, one instruction before the kernel.
  surface_mark 0, 0x8000, 0xFFFF, 0
  br x1"""


# Surface bring-up markers. The first hardware boot (2026-12-20) stopped after "exiting boot services"
# with no square on screen, so each stage between that line and the kernel branch now leaves its own.
SYSREG_DECL = '#define READ_SYSREG(Name)  ({ UINT64 Value_; __asm__ volatile ("mrs %0, " #Name : "=r" (Value_)); Value_; })'
SURFACE_MARK = r"""// Surface bring-up: one 24x24 square in the bottom-left corner per reached stage. Each row leaves the
// data cache at once, so a square shows even when nothing after it runs and the firmware maps the frame
// buffer as cached memory.
STATIC
VOID
SurfaceMark (CONST UINT64 *Video, UINT64 VideoBytes, UINT64 Slot, UINT32 Color)
{
  UINT64  Row;
  UINT64  Column;
  UINT64  Base;

  if ((VideoBytes == 0) || (Video[5] != 32) || (Video[4] < 48) || (Video[3] > Video[2] / 4) ||
      (Video[3] < 48 + (Slot + 1) * 36) || (Video[0] > MAX_UINT64 - VideoBytes)) {
    return;
  }
  for (Row = 0; Row < 24; Row++) {
    Base = Video[0] + (Video[4] - 48 + Row) * Video[2] + (24 + Slot * 36) * 4;
    for (Column = 0; Column < 24; Column++) {
      *(volatile UINT32 *)(UINTN)(Base + Column * 4) = Color;
    }
    DarwinFlush (Base, 96);
  }
}

// Second boot (2026-12-20): EL2, ExitBootServices returned, then nothing. From here on the loader owns
// the exception vectors, so a fault is reported on screen instead of ending in the firmware's handler.
VOID EFIAPI SurfaceInstallVectors (VOID);
UINT64 EFIAPI SurfaceFlushTry (UINT64 Base, UINT64 Size, UINT64 *Far);
VOID EFIAPI SurfaceFault (UINT64 Esr, UINT64 Elr, UINT64 Far, UINT64 El, UINT64 Spsr, UINT64 Hcr);
STATIC UINT64  mSurfaceVideo[6];
STATIC UINT64  mSurfaceVideoBytes;

"""

SURFACE_TEXT = r"""// Surface bring-up: text straight into the frame buffer, usable after ExitBootServices and with the MMU
// off. 5x12 glyphs scaled 3x on six fixed rows below the menu; each row is cleared, drawn and pushed out
// of the data cache.
STATIC
VOID
SurfaceText (UINTN Row, CONST CHAR8 *Text)
{
  CONST UINT64     *Video = mSurfaceVideo;
  UINTN            Scale = 3, X = 0, Y, Index, Gx, Gy, Dx, Dy, Cell, Line;
  volatile UINT32  *Fb;
  UINT64           Glyph, Data;
  CHAR8            Ch;

  Cell = 6 * Scale;
  Line = 14 * Scale;
  if ((mSurfaceVideoBytes == 0) || (Video[5] != 32) || (Video[3] > Video[2] / 4) || (Video[3] < Cell)) { return; }
  Y = Video[4] * 9 / 16 + Row * Line;
  if (Y + Line > Video[4]) { return; }
  Fb = (volatile UINT32 *)(UINTN)Video[0];
  for (Gy = 0; Gy < Line; Gy++) {
    for (Gx = 0; Gx < Video[3]; Gx++) { Fb[(Y + Gy) * (Video[2] / 4) + Gx] = 0xFF000000; }
  }
  for (Index = 0; Text[Index] != 0; Index++) {
    Ch = Text[Index];
    if ((Ch < 32) || (Ch > 126)) { continue; }
    if (X + Cell > Video[3]) { break; }
    Glyph = mDiagFont[Ch - 32];
    for (Gy = 0; Gy < 12; Gy++) {
      Data = (Gy < 6) ? ((Glyph >> 32) >> (Gy * 5)) : ((Glyph & 0xFFFFFFFFULL) >> ((Gy - 6) * 5));
      for (Gx = 0; Gx < 5; Gx++) {
        if ((Data >> Gx) & 1) {
          for (Dy = 0; Dy < Scale; Dy++) {
            for (Dx = 0; Dx < Scale; Dx++) {
              Fb[(Y + Gy * Scale + Dy) * (Video[2] / 4) + X + Gx * Scale + Dx] = 0xFFFFFFFF;
            }
          }
        }
      }
    }
    X += Cell;
  }
  DarwinFlush (Video[0] + Y * Video[2], Line * Video[2]);
}

// Reached from SurfaceTrap in Entry.S for every exception the flush probe does not expect.
VOID
EFIAPI
SurfaceFault (UINT64 Esr, UINT64 Elr, UINT64 Far, UINT64 El, UINT64 Spsr, UINT64 Hcr)
{
  CHAR8  Line[120];

  if ((Esr >> 26) == 0x18) {
    // A trapped system register access: name it by its encoding, with the direction and the register.
    AsciiSPrint (Line, sizeof (Line), "SURFACE FAULT el=%lu esr=0x%lx  %a S%lu_%lu_C%lu_C%lu_%lu x%lu", El, Esr,
                 (Esr & 1) ? "mrs" : "msr", (Esr >> 20) & 3, (Esr >> 14) & 7, (Esr >> 10) & 15, (Esr >> 1) & 15,
                 (Esr >> 17) & 7, (Esr >> 5) & 31);
  } else {
    AsciiSPrint (Line, sizeof (Line), "SURFACE FAULT el=%lu esr=0x%lx", El, Esr);
  }
  SurfaceText (3, Line);
  AsciiSPrint (Line, sizeof (Line), "elr=0x%lx far=0x%lx spsr=0x%lx", Elr, Far, Spsr);
  SurfaceText (4, Line);
  AsciiSPrint (Line, sizeof (Line), "hcr=0x%lx enter=0x%lx", Hcr, (UINT64)(UINTN)DarwinEnter);
  SurfaceText (5, Line);
  SurfaceMark (mSurfaceVideo, mSurfaceVideoBytes, 8, 0xFFFF0000); // slot 8 red: fault reported
  CpuDeadLoop ();
}

// The owned window behind the head, 2 MiB at a time. A chunk the firmware does not map is skipped and
// counted instead of stopping the boot; row 1 shows progress and elapsed time every 64 MiB.
STATIC
VOID
SurfaceFlushTail (UINT64 Base, UINT64 Size)
{
  CHAR8   Line[120];
  UINT64  Done, Step, Faults, FirstFar, FirstEsr, LastFar, Far, Esr, Start, Hz;

  Faults = 0; FirstFar = 0; FirstEsr = 0; LastFar = 0;
  Start = READ_SYSREG (cntpct_el0);
  Hz = READ_SYSREG (cntfrq_el0);
  if (Hz < 1000) { Hz = 1000; }
  for (Done = 0; Done < Size; Done += Step) {
    Step = MIN (Size - Done, SIZE_2MB);
    Far = 0;
    Esr = SurfaceFlushTry (Base + Done, Step, &Far);
    if (Esr != 0) {
      if (Faults == 0) { FirstFar = Far; FirstEsr = Esr; }
      LastFar = Far;
      Faults++;
    }
    if (((Done & (SIZE_64MB - 1)) == 0) || (Done + Step >= Size)) {
      AsciiSPrint (Line, sizeof (Line), "flush 0x%lx: %lu/%lu MiB  skipped=%lu  ms=%lu", Base, (Done + Step) >> 20,
                   Size >> 20, Faults, (READ_SYSREG (cntpct_el0) - Start) / (Hz / 1000));
      SurfaceText (1, Line);
    }
  }
  if (Faults != 0) {
    AsciiSPrint (Line, sizeof (Line), "skipped: first far=0x%lx esr=0x%lx  last far=0x%lx", FirstFar, FirstEsr, LastFar);
    SurfaceText (2, Line);
  }
}

"""
ALLOC_DECL = 'STATIC\nEFI_STATUS\nAllocateWindow ('

SURFACE_INFO = ENTRY_LOG + r"""
  // Surface bring-up: the processor state at the handoff, on screen for a photograph.
  Print (L"SURFACE: el=%u midr=0x%lx mpidr=0x%lx cntfrq=%lu sctlr=0x%lx\n", (UINT32)(DarwinCurrentEl () >> 2),
         READ_SYSREG (midr_el1), READ_SYSREG (mpidr_el1), READ_SYSREG (cntfrq_el0),
         (DarwinCurrentEl () == 8) ? READ_SYSREG (sctlr_el2) : READ_SYSREG (sctlr_el1));
  Print (L"SURFACE: mmfr0=0x%lx pfr0=0x%lx isar1=0x%lx isar2=0x%lx\n", READ_SYSREG (id_aa64mmfr0_el1),
         READ_SYSREG (id_aa64pfr0_el1), READ_SYSREG (id_aa64isar1_el1), READ_SYSREG (s3_0_c0_c6_2));
  SurfaceMark (Video, VideoBytes, 0, 0xFFFFFFFF); // slot 0 white: the lines above returned"""

SURFACE_MAP_OLD = """    MapSize = Capacity;
    Status = gBS->GetMemoryMap (&MapSize, Map, &Key, &Stride, &Version);
    if (EFI_ERROR (Status)) {
      if (Attempt == 0) { goto Fail; }
      DEBUG ((DEBUG_ERROR, "EBS FAIL(GetMap): status=0x%lx attempt=%lu map=0x%lx cap=0x%lx\\n", (UINT64)Status, (UINT64)Attempt, (UINT64)MapSize, (UINT64)Capacity));
      CpuDeadLoop ();
    }"""
SURFACE_MAP_NEW = """    MapSize = Capacity;
    SurfaceMark (Video, VideoBytes, 4 + Attempt, 0xFF808080); // slots 4-6 grey: one per attempt started
    Status = gBS->GetMemoryMap (&MapSize, Map, &Key, &Stride, &Version);
    if (EFI_ERROR (Status)) {
      SurfaceMark (Video, VideoBytes, 1, 0xFFFF0000);         // slot 1 red: no memory map
      if (Attempt == 0) { goto Fail; }
      DEBUG ((DEBUG_ERROR, "EBS FAIL(GetMap): status=0x%lx attempt=%lu map=0x%lx cap=0x%lx\\n", (UINT64)Status, (UINT64)Attempt, (UINT64)MapSize, (UINT64)Capacity));
      CpuDeadLoop ();
    }
    SurfaceMark (Video, VideoBytes, 1, 0xFF00FFFF);           // slot 1 cyan: memory map read"""

SURFACE_EXIT_OLD = """    Status = gBS->ExitBootServices (mImage, Key);
    if (!EFI_ERROR (Status)) {"""
SURFACE_EXIT_NEW = """    SurfaceMark (Video, VideoBytes, 2, 0xFFFFFF00);           // slot 2 yellow: calling ExitBootServices
    Status = gBS->ExitBootServices (mImage, Key);
    // Slot 3: green = firmware released the machine, red = stale map key (retried), orange = other error.
    SurfaceMark (Video, VideoBytes, 3,
                 !EFI_ERROR (Status) ? 0xFF00FF00 : ((Status == EFI_INVALID_PARAMETER) ? 0xFFFF0000 : 0xFFFF8000));
    if (!EFI_ERROR (Status)) {
      CopyMem (mSurfaceVideo, Video, sizeof (mSurfaceVideo));
      mSurfaceVideoBytes = VideoBytes;
      SurfaceInstallVectors ();
      SurfaceText (0, "SURFACE: firmware released the machine; loader exception vectors installed");"""

SURFACE_TAIL_A_OLD = '        if (DarwinRangeBase (Excluded, Index) > Cursor) { DarwinFlush (Cursor, DarwinRangeBase (Excluded, Index) - Cursor); }'
SURFACE_TAIL_A_NEW = '        if (DarwinRangeBase (Excluded, Index) > Cursor) { SurfaceFlushTail (Cursor, DarwinRangeBase (Excluded, Index) - Cursor); }'
SURFACE_TAIL_B_OLD = '      if (Address + WindowSize > Cursor) { DarwinFlush (Cursor, Address + WindowSize - Cursor); }'
SURFACE_TAIL_B_NEW = """      if (Address + WindowSize > Cursor) { SurfaceFlushTail (Cursor, Address + WindowSize - Cursor); }
      SurfaceMark (Video, VideoBytes, 7, 0xFF4080FF);           // slot 7 blue: tail done, entering DarwinEnter"""

SURFACE_ASM = r"""// Surface bring-up: a 24x24 square, "back" bytes left of the rectangle the loader validated
// (x19, row bytes in x20: DarwinEnter does not return, and since DarwinBoot 44dd5f0 its green square uses x14 and
// x15 for its own cache flush). x9-x13 are scratch. With "flush" set, each row leaves the data cache at
// once, for use while the MMU is still on.
.macro surface_mark back, lo, hi, flush
  cbz x19, 99f
  sub x9, x19, #\back
  movz w10, #\lo
  movk w10, #\hi, lsl #16
  mov x11, #24
97:
  mov x12, #96
98:
  subs x12, x12, #4
  str w10, [x9, x12]
  b.ne 98b
.if \flush
  dc cvac, x9
  add x13, x9, #64
  dc cvac, x13
  add x13, x9, #92
  dc cvac, x13
.endif
  add x9, x9, x20
  subs x11, x11, #1
  b.ne 97b
  dsb sy
99:
.endm

// Surface bring-up: loader-owned exception vectors. Everything below shares one section, so the adr and
// branch targets need no relocation. x18 is reserved by the platform ABI and holds the probe's recovery
// address while SurfaceFlushTry runs; SurfaceTrap clobbers only x16 and x17 on the recovery path.
ASM_FUNC(SurfaceInstallVectors)
  msr daifset, #15
  mov x18, #0
  adr x0, SurfaceVectors
  mrs x1, CurrentEL
  cmp x1, #8
  b.ne 1f
  msr vbar_el2, x0
1:
  // At EL2 this also catches a fault of the kernel's first EL1 instructions, until XNU sets its own.
  msr vbar_el1, x0
  isb
  ret

// UINT64 SurfaceFlushTry (UINT64 Base, UINT64 Size, UINT64 *Far): 0 when the range left the data cache,
// otherwise the syndrome of the fault that ended it, with the fault address in *Far.
.global SurfaceFlushTry
SurfaceFlushTry:
  cbz x1, 2f
  add x1, x0, x1
  mrs x3, ctr_el0
  ubfx x3, x3, #16, #4
  mov x4, #4
  lsl x3, x4, x3
  sub x4, x3, #1
  bic x0, x0, x4
  adr x18, SurfaceFlushRecover
1:
  dc civac, x0
  add x0, x0, x3
  cmp x0, x1
  b.lo 1b
  dsb sy
  mov x18, #0
2:
  mov x0, #0
  ret
SurfaceFlushRecover:
  mrs x4, CurrentEL
  cmp x4, #8
  b.ne 3f
  mrs x0, esr_el2
  mrs x4, far_el2
  b 4f
3:
  mrs x0, esr_el1
  mrs x4, far_el1
4:
  str x4, [x2]
  ret

SurfaceTrap:
  adr x16, SurfaceFlushRecover
  cmp x18, x16
  b.ne 2f
  mov x18, #0
  mrs x17, CurrentEL
  cmp x17, #8
  b.ne 1f
  msr elr_el2, x16
  eret
1:
  msr elr_el1, x16
  eret
2:
  mrs x3, CurrentEL
  lsr x3, x3, #2
  cmp x3, #2
  b.ne 3f
  mrs x0, esr_el2
  mrs x1, elr_el2
  mrs x2, far_el2
  mrs x4, spsr_el2
  mrs x5, hcr_el2
  b 4f
3:
  mrs x0, esr_el1
  mrs x1, elr_el1
  mrs x2, far_el1
  mrs x4, spsr_el1
  mov x5, #0
4:
  bl SurfaceFault
5:
  b 5b

.balign 0x800
SurfaceVectors:
.rept 16
  b SurfaceTrap
  .balign 0x80
.endr

"""


def replace_once(path: Path, text: str, old: str, new: str) -> str:
    if new in text:
        return text
    count = text.count(old)
    if count != 1:
        raise SystemExit(f'{path}: expected 1 match for patch block, found {count}')
    return text.replace(old, new, 1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--driver-dir', required=True, type=Path)
    args = parser.parse_args()

    driver_dir = args.driver_dir.resolve() / 'DarwinBootPkg/Driver'
    c_path = driver_dir / 'DarwinBoot.c'
    entry_path = driver_dir / 'Entry.S'
    c_source = c_path.read_text(encoding='utf-8')
    entry_source = entry_path.read_text(encoding='utf-8')

    for old, new in (
        (ENTER_DECL, ENTER_DECL_YOGA),
        (DARWINBOOT_C_OLD, DARWINBOOT_C_NEW),
        (READ_FILE_DECL, BOOT_LOG + CLOCK + READ_FILE_DECL),
        (CLOCK_OLD, CLOCK_NEW),
        ('ReadFile (Root, TreePath, SIZE_128MB, &Policies, &PolicySize)',
         'ReadFile (Root, TreePath, 144 * SIZE_1MB, &Policies, &PolicySize)'),
        (BOOT_ARGS_END, WATCHDOG_TEST),
        (TRUST_FREE, TRUST_READBACK),
        (ENTRY_LOG, ARM_WATCHDOG),
        (FAIL_LOG, FAIL_RESET),
        ('  UINT64                          VideoBytes;',
         '  UINT64                          VideoBytes;\n'
         '  UINT64                          Yellow;\n'
         '  EFI_STATUS                      FirmwareWatchdog;\n'
         '  UINT64                          ApssResult;\n'
         '  BOOLEAN                         EarlyReset;\n'
         '  CHAR8                           WatchdogLog[328];'),
        ('  for (Attempt = 0; Attempt < 3; Attempt++) {\n    MapSize = Capacity;',
         '  Yellow = 0;\n'
         '  if ((VideoBytes != 0) && (Video[3] >= 156) && (Video[4] >= 48) &&\n'
         '      (Video[5] == 32) && (Video[3] <= Video[2] / 4) &&\n'
         '      (Video[0] <= MAX_UINT64 - VideoBytes)) {\n'
         '    Yellow = Video[0] + (Video[4] - 48) * Video[2] + (Video[3] - 156) * 4;\n'
         '  }\n'
         '  for (Attempt = 0; Attempt < 3; Attempt++) {\n    MapSize = Capacity;'),
        ('WindowSize, Video[0], Video[2] * Video[4]);',
         'WindowSize, Video[0], VideoBytes, Yellow, Video[2], ApssResult == 0);'),
        ('HeadSize, Video[0], Video[2] * Video[4]);',
         'HeadSize, Video[0], VideoBytes, Yellow, Video[2], ApssResult == 0);'),
        (SYSREG_DECL, SYSREG_DECL + '\n\n' + SURFACE_MARK.rstrip('\n')),
        (ENTRY_LOG, SURFACE_INFO),
        (SURFACE_MAP_OLD, SURFACE_MAP_NEW),
        (SURFACE_EXIT_OLD, SURFACE_EXIT_NEW),
        (ALLOC_DECL, SURFACE_TEXT + ALLOC_DECL),
        (SURFACE_TAIL_A_OLD, SURFACE_TAIL_A_NEW),
        (SURFACE_TAIL_B_OLD, SURFACE_TAIL_B_NEW),
    ):
        c_source = replace_once(c_path, c_source, old, new)

    handoff = 'ASM_FUNC(DarwinEnter)\n  msr daifset, #15'
    entry_source = replace_once(entry_path, entry_source, handoff,
                                handoff + '\n  ldr x8, [sp] // The ninth argument is the APSS armed flag.\n'
                                '  mov x19, x6\n  mov x20, x7')
    entry_source = replace_once(entry_path, entry_source, 'ASM_FUNC(DarwinCurrentEl)',
                                SURFACE_ASM + WATCHDOG_ASM + 'ASM_FUNC(DarwinCurrentEl)')
    entry_source = replace_once(entry_path, entry_source, ENTRY_S_OLD, ENTRY_S_NEW)
    c_path.write_text(c_source, encoding='utf-8')
    entry_path.write_text(entry_source, encoding='utf-8')
    print(f'Patched DarwinBoot in {driver_dir} for APSS watchdog and EL2 handoff')


if __name__ == '__main__':
    main()
