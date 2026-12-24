/** @file
  "Restart to Windows" chosen in macOS. The kernel cannot reach the firmware's variables, so it leaves a note on the system disk and the machine
  restarts; this loader finds the note and asks the firmware for Windows once (Windows.c).

  The note is only read. Which one was followed last is kept in a variable of this loader's own, written before anything else: a note
  is followed once, and if that variable cannot be written it is not followed at all, so no fault can keep macOS from starting.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "Internal.h"
#include "Notes.h"

#include <Protocol/BlockIo.h>
#include <Protocol/LoadedImage.h>

STATIC EFI_GUID  mSurfaceGuid = {
  0x5b1f4c0e, 0x7d63, 0x4a55, { 0x9c, 0x1e, 0x33, 0x0a, 0x61, 0xd2, 0x8f, 0x47 }
};

/* Bytes of a device path before its last node, 0 when it has fewer than two. */
STATIC
UINTN
BeforeLast (
  IN EFI_DEVICE_PATH_PROTOCOL  *Path
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Node;
  UINTN                     Size;
  UINTN                     Before;

  Size   = 0;
  Before = 0;
  for (Node = Path; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
    Before = Size;
    Size  += DevicePathNodeLength (Node);
  }

  return Before;
}

STATIC
SURFACE_NUMBER
NoteOn (
  IN EFI_BLOCK_IO_PROTOCOL  *Io,
  IN UINT8                  *Buffer
  )
{
  UINT32          Block;
  SURFACE_NUMBER  At;

  Block = Io->Media->BlockSize;
  if ((Block == 0) || (Block > SURFACE_BLOCK) || (SURFACE_BLOCK % Block != 0) ||
      EFI_ERROR (Io->ReadBlocks (Io, Io->Media->MediaId, 0, SURFACE_BLOCK, Buffer)))
  {
    return 0;
  }

  At = SurfaceLogsAt (Buffer, (Io->Media->LastBlock + 1) * Block);
  if ((At == ~0ull) ||
      EFI_ERROR (Io->ReadBlocks (Io, Io->Media->MediaId, (At + SURFACE_ONCE_AT) / Block, SURFACE_BLOCK, Buffer)))
  {
    return 0;
  }

  return SurfaceOnceNumber (Buffer);
}

VOID
UniXNUFollowOnce (
  IN EFI_HANDLE  ImageHandle
  )
{
  EFI_STATUS                 Status;
  EFI_LOADED_IMAGE_PROTOCOL  *Image;
  EFI_DEVICE_PATH_PROTOCOL   *Mine;
  EFI_DEVICE_PATH_PROTOCOL   *Path;
  EFI_BLOCK_IO_PROTOCOL      *Io;
  EFI_HANDLE                 *Handles;
  UINTN                      Count;
  UINTN                      Index;
  UINTN                      Disk;
  UINTN                      Size;
  UINT8                      *Buffer;
  UINT64                     Number;
  UINT64                     Last;

  if (EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Image))) {
    return;
  }

  Mine = DevicePathFromHandle (Image->DeviceHandle);
  Disk = (Mine != NULL) ? BeforeLast (Mine) : 0;            // the disk this loader came from; a note on another one is not for it
  if (Disk == 0) {
    return;
  }

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Count, &Handles))) {
    return;
  }

  Buffer = AllocatePages (1);
  Number = 0;
  for (Index = 0; (Buffer != NULL) && (Number == 0) && (Index < Count); Index++) {
    Path = DevicePathFromHandle (Handles[Index]);
    if ((Path == NULL) || (BeforeLast (Path) != Disk) || (CompareMem (Path, Mine, Disk) != 0) ||
        EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&Io)) ||
        !Io->Media->LogicalPartition || !Io->Media->MediaPresent)
    {
      continue;
    }

    Number = NoteOn (Io, Buffer);
  }

  if (Buffer != NULL) {
    FreePages (Buffer, 1);
  }

  FreePool (Handles);
  if (Number == 0) {
    return;
  }

  Size = sizeof (Last);
  if (!EFI_ERROR (gRT->GetVariable (L"SurfaceOnce", &mSurfaceGuid, NULL, &Size, &Last)) && (Size == sizeof (Last)) && (Last == Number)) {
    return;                                                 // followed already
  }

  Status = gRT->SetVariable (L"SurfaceOnce", &mSurfaceGuid, EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS, sizeof (Number), &Number);
  UniXNULog ("windows: asked for in macOS: %r", Status);
  if (!EFI_ERROR (Status)) {
    UniXNURestartToWindows ();
    UniXNULog ("windows: not possible, starting as always");
  }
}
