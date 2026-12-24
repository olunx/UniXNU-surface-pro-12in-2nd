/** @file
  "windows": the next start, and only that one, goes to Windows.

  The firmware is asked to do it, by the BootNext variable, which it deletes when it has used it: Windows then starts exactly as it
  does without this loader, so BitLocker's measurements are the usual ones. Starting its boot manager from here would put this loader
  into them. The boot options themselves and their order are only read.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "Internal.h"
#include "BootOption.h"

#include <Guid/GlobalVariable.h>

#define WINDOWS_FILE  "\\EFI\\Microsoft\\Boot\\bootmgfw.efi"

STATIC
BOOLEAN
StartsWindows (
  IN UINT16  Number
  )
{
  CHAR16   Name[9];
  VOID     *Option;
  UINTN    Size;
  BOOLEAN  Yes;

  UnicodeSPrint (Name, sizeof (Name), L"Boot%04X", (UINT32)Number);
  if (EFI_ERROR (GetVariable2 (Name, &gEfiGlobalVariableGuid, &Option, &Size))) {
    return FALSE;
  }

  Yes = SurfaceOptionStarts (Option, Size, WINDOWS_FILE) != 0;
  FreePool (Option);
  return Yes;
}

EFI_STATUS
UniXNURestartToWindows (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT16      *Order;
  UINT16      Number;
  UINTN       Size;
  UINTN       Index;
  BOOLEAN     Found;

  Found  = FALSE;
  Number = 0;
  Status = GetVariable2 (L"BootOrder", &gEfiGlobalVariableGuid, (VOID **)&Order, &Size);
  if (!EFI_ERROR (Status)) {
    for (Index = 0; !Found && (Index < Size / sizeof (UINT16)); Index++) {
      Number = Order[Index];
      Found  = StartsWindows (Number);
    }

    FreePool (Order);
  }

  if (!Found) {
    UniXNULog ("windows: no active boot option in BootOrder starts %a (BootOrder: %r)", WINDOWS_FILE, Status);
    return EFI_NOT_FOUND;
  }

  Status = gRT->SetVariable (
                  L"BootNext",
                  &gEfiGlobalVariableGuid,
                  EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                  sizeof (Number),
                  &Number
                  );
  UniXNULog ("windows: BootNext = %04x: %r", (UINT32)Number, Status);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
  return EFI_DEVICE_ERROR;
}
