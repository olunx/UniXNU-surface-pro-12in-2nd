/** @file
  "internal-first" and "internal-remove": the firmware starts this port's loader on the internal disk before anything else, or no longer.

  The firmware gets one more boot option, "macOS (UniXNU)", for \EFI\BOOT\BOOTAA64.EFI on the volume that carries \EFI\UniXNU\internal.id (the
  installer's), and that option goes to the front of the boot order. Windows' option is not touched and stays in the order, right behind;
  so it starts when this loader does not. internal-remove takes the option out again and leaves the rest as it is. No entry of the boot menu uses
  these actions until the internal disk may be written (AGENTS.md).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "Internal.h"
#include "Notes.h"

#include <Guid/GlobalVariable.h>
#include <Protocol/SimpleFileSystem.h>

#define FIRST_NAME  "macOS (UniXNU)"
#define FIRST_ID    L"\\EFI\\UniXNU\\internal.id"
#define FIRST_FILE  L"\\EFI\\BOOT\\BOOTAA64.EFI"
#define LASTING     (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS)

STATIC
BOOLEAN
Carries (
  IN EFI_HANDLE  Handle
  )
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Volume;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_STATUS                       Status;

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Volume)) || EFI_ERROR (Volume->OpenVolume (Volume, &Root))) {
    return FALSE;
  }

  Status = Root->Open (Root, &File, FIRST_ID, EFI_FILE_MODE_READ, 0);
  if (!EFI_ERROR (Status)) {
    File->Close (File);
  }

  Root->Close (Root);
  return !EFI_ERROR (Status);
}

/* The partition's node of the one volume that is the installer's, or NULL. */
STATIC
EFI_DEVICE_PATH_PROTOCOL *
Partition (
  VOID
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Node;
  EFI_DEVICE_PATH_PROTOCOL  *Found;
  EFI_HANDLE                *Handles;
  UINTN                     Count;
  UINTN                     Index;
  UINTN                     Volumes;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles))) {
    return NULL;
  }

  Found   = NULL;
  Volumes = 0;
  for (Index = 0; Index < Count; Index++) {
    if (!Carries (Handles[Index])) {
      continue;
    }

    Volumes++;
    for (Node = DevicePathFromHandle (Handles[Index]); (Node != NULL) && !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
      if ((DevicePathType (Node) == MEDIA_DEVICE_PATH) && (DevicePathSubType (Node) == MEDIA_HARDDRIVE_DP)) {
        Found = Node;
      }
    }
  }

  FreePool (Handles);
  UniXNULog ("first: %u volume(s) of the installer", (UINT32)Volumes);
  return (Volumes == 1) ? Found : NULL;
}

/* Number of the option of this name, or of the first free one. */
STATIC
BOOLEAN
Slot (
  IN  BOOLEAN  Free,
  OUT UINT16   *Number
  )
{
  CHAR16      Name[9];
  VOID        *Option;
  UINTN       Size;
  UINTN       Index;
  BOOLEAN     Yes;
  EFI_STATUS  Status;

  for (Index = 0; Index < 0x200; Index++) {
    UnicodeSPrint (Name, sizeof (Name), L"Boot%04X", (UINT32)Index);
    Status = GetVariable2 (Name, &gEfiGlobalVariableGuid, &Option, &Size);
    if (Status == EFI_NOT_FOUND) {
      if (Free) {
        *Number = (UINT16)Index;
        return TRUE;
      }

      continue;
    }

    if (EFI_ERROR (Status)) {
      continue;
    }

    Yes = !Free && (SurfaceOptionNamed (Option, Size, FIRST_NAME) != 0);
    FreePool (Option);
    if (Yes) {
      *Number = (UINT16)Index;
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
EFI_STATUS
WriteOption (
  IN UINT16                    Number,
  IN EFI_DEVICE_PATH_PROTOCOL  *Node
  )
{
  CHAR16      Name[9];
  UINT8       *Option;
  UINT8       *At;
  UINTN       Text;
  UINTN       NodeSize;
  UINTN       FileSize;
  UINTN       Size;
  EFI_STATUS  Status;

  Text     = sizeof (FIRST_NAME) * sizeof (CHAR16);
  NodeSize = DevicePathNodeLength (Node);
  FileSize = 4 + sizeof (FIRST_FILE);
  Size     = 6 + Text + NodeSize + FileSize + END_DEVICE_PATH_LENGTH;
  Option   = AllocateZeroPool (Size);
  if (Option == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  // EFI_LOAD_OPTION: attributes, length of the paths, description, then the partition, the file and the end.
  Option[0] = LOAD_OPTION_ACTIVE;
  Option[4] = (UINT8)(Size - 6 - Text);
  Option[5] = (UINT8)((Size - 6 - Text) >> 8);
  AsciiStrToUnicodeStrS (FIRST_NAME, (CHAR16 *)(VOID *)(Option + 6), sizeof (FIRST_NAME));
  At = Option + 6 + Text;
  CopyMem (At, Node, NodeSize);
  At   += NodeSize;
  At[0] = MEDIA_DEVICE_PATH;
  At[1] = MEDIA_FILEPATH_DP;
  At[2] = (UINT8)FileSize;
  At[3] = (UINT8)(FileSize >> 8);
  CopyMem (At + 4, FIRST_FILE, sizeof (FIRST_FILE));
  At += FileSize;
  SetDevicePathEndNode (At);

  UnicodeSPrint (Name, sizeof (Name), L"Boot%04X", (UINT32)Number);
  Status = gRT->SetVariable (Name, &gEfiGlobalVariableGuid, LASTING, Size, Option);
  FreePool (Option);
  return Status;
}

EFI_STATUS
UniXNUInternalFirst (
  IN BOOLEAN  First
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Node;
  EFI_STATUS                Status;
  CHAR16                    Name[9];
  UINT16                    *Order;
  UINT16                    *Next;
  UINT16                    Number;
  UINTN                     Size;
  UINTN                     Count;
  BOOLEAN                   Known;

  Node = NULL;
  if (First) {
    Node = Partition ();
    if (Node == NULL) {
      return EFI_NOT_FOUND;
    }
  }

  Known = Slot (FALSE, &Number);
  if (!Known && (!First || !Slot (TRUE, &Number))) {
    return First ? EFI_OUT_OF_RESOURCES : EFI_NOT_FOUND;
  }

  Order  = NULL;
  Size   = 0;
  Status = GetVariable2 (L"BootOrder", &gEfiGlobalVariableGuid, (VOID **)&Order, &Size);
  if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) {
    return Status;                                          // an order that cannot be read is not replaced
  }

  Count = (Order != NULL) ? Size / sizeof (UINT16) : 0;
  Next  = AllocatePool ((Count + 1) * sizeof (UINT16));
  if (Next == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
  } else {
    // The option before the order that names it, and the other way round when it goes: the order never names one that is not there.
    Status = First ? WriteOption (Number, Node) : EFI_SUCCESS;
    if (!EFI_ERROR (Status)) {
      Size   = SurfaceOrder (Order, (UINT32)Count, Number, First, Next) * sizeof (UINT16);
      Status = gRT->SetVariable (L"BootOrder", &gEfiGlobalVariableGuid, LASTING, Size, Next);
    }

    if (!EFI_ERROR (Status) && !First) {
      UnicodeSPrint (Name, sizeof (Name), L"Boot%04X", (UINT32)Number);
      Status = gRT->SetVariable (Name, &gEfiGlobalVariableGuid, 0, 0, NULL);
    }

    FreePool (Next);
  }

  if (Order != NULL) {
    FreePool (Order);
  }

  UniXNULog ("first: Boot%04x %a: %r", (UINT32)Number, First ? "goes first" : "taken out", Status);
  return Status;
}
