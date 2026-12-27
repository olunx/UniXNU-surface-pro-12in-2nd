/** @file
  Started by shim with Secure Boot on: the firmware's check of a program asks shim as well.

  For the red bar to go, Secure Boot is on and the firmware starts a Microsoft-signed shim, which starts this loader because
  it is signed with a key the owner enrolled in shim (the machine owner's key). The firmware itself does not know that key:
  its LoadImage refuses the next program, DarwinBoot.efi, though it carries the same signature. shim offers its check to the
  programs it starts (the shim lock protocol), and the firmware asks two replaceable services whether a file may run (the
  security architectural protocols of the UEFI Platform Initialization specification). While this loader loads a program,
  those two services first ask shim; what shim accepts runs, everything else gets the firmware's own answer as before. The
  services are put back as they were after every load.

  Without shim (Secure Boot off, as on every start so far) nothing here does anything.

  Copyright (c) 2026 the UniXNU-surface-pro-12in-2nd authors
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "Internal.h"

#include <Guid/FileInfo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/Security.h>
#include <Protocol/Security2.h>
#include <Protocol/SimpleFileSystem.h>

//
// What shim installs for the programs it starts; its first member is the check of a program held in memory.
//
typedef struct {
  EFI_STATUS (EFIAPI *Verify)(
    IN VOID    *Buffer,
    IN UINT32  Size
    );
} UNIXNU_SHIM_LOCK;

STATIC EFI_GUID  mShimLockGuid = {
  0x605dab50, 0xe046, 0x4300, { 0xab, 0xb6, 0x3d, 0xd8, 0x10, 0xdd, 0x8b, 0x23 }
};

STATIC UNIXNU_SHIM_LOCK                       *mShim;
STATIC BOOLEAN                                mLooked;
STATIC UINTN                                  mDepth;
STATIC EFI_SECURITY_ARCH_PROTOCOL             *mSecurity;
STATIC EFI_SECURITY_FILE_AUTHENTICATION_STATE mFirmwareState;
STATIC EFI_SECURITY2_ARCH_PROTOCOL            *mSecurity2;
STATIC EFI_SECURITY2_FILE_AUTHENTICATION      mFirmwareAuthentication;

STATIC
BOOLEAN
ShimAccepts (
  IN VOID   *Buffer,
  IN UINTN  Size
  )
{
  return (BOOLEAN)((Buffer != NULL) && (Size != 0) && (Size <= MAX_UINT32) && !EFI_ERROR (mShim->Verify (Buffer, (UINT32)Size)));
}

/**
  The file a device path names, read whole: for a firmware that asks about a path and holds no copy of the file.
**/
STATIC
EFI_STATUS
ReadPath (
  IN  CONST EFI_DEVICE_PATH_PROTOCOL  *File,
  OUT VOID                            **Buffer,
  OUT UINTN                           *Size
  )
{
  EFI_STATUS                       Status;
  EFI_DEVICE_PATH_PROTOCOL         *Rest;
  EFI_HANDLE                       Device;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Volume;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *Opened;
  EFI_FILE_INFO                    *Info;
  UINTN                            InfoSize;

  Rest   = (EFI_DEVICE_PATH_PROTOCOL *)File;
  Status = gBS->LocateDevicePath (&gEfiSimpleFileSystemProtocolGuid, &Rest, &Device);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((DevicePathType (Rest) != MEDIA_DEVICE_PATH) || (DevicePathSubType (Rest) != MEDIA_FILEPATH_DP) || !IsDevicePathEnd (NextDevicePathNode (Rest))) {
    return EFI_UNSUPPORTED;
  }

  Status = gBS->HandleProtocol (Device, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Volume);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Volume->OpenVolume (Volume, &Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Root->Open (Root, &Opened, ((FILEPATH_DEVICE_PATH *)Rest)->PathName, EFI_FILE_MODE_READ, 0);
  Root->Close (Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  InfoSize = SIZE_OF_EFI_FILE_INFO + 512;
  Info     = AllocatePool (InfoSize);
  Status   = Info == NULL ? EFI_OUT_OF_RESOURCES : Opened->GetInfo (Opened, &gEfiFileInfoGuid, &InfoSize, Info);
  if (!EFI_ERROR (Status) && ((Info->FileSize == 0) || (Info->FileSize > SIZE_64MB))) {
    Status = EFI_UNSUPPORTED;
  }

  if (!EFI_ERROR (Status)) {
    *Size   = (UINTN)Info->FileSize;
    *Buffer = AllocatePool (*Size);
    Status  = *Buffer == NULL ? EFI_OUT_OF_RESOURCES : Opened->Read (Opened, Size, *Buffer);
    if (!EFI_ERROR (Status) && (*Size != (UINTN)Info->FileSize)) {
      Status = EFI_DEVICE_ERROR;
    }

    if (EFI_ERROR (Status) && (*Buffer != NULL)) {
      FreePool (*Buffer);
    }
  }

  if (Info != NULL) {
    FreePool (Info);
  }

  Opened->Close (Opened);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
ShimAuthentication (
  IN CONST EFI_SECURITY2_ARCH_PROTOCOL  *This,
  IN CONST EFI_DEVICE_PATH_PROTOCOL     *File  OPTIONAL,
  IN VOID                               *FileBuffer,
  IN UINTN                              FileSize,
  IN BOOLEAN                            BootPolicy
  )
{
  if (ShimAccepts (FileBuffer, FileSize)) {
    return EFI_SUCCESS;
  }

  return mFirmwareAuthentication (This, File, FileBuffer, FileSize, BootPolicy);
}

STATIC
EFI_STATUS
EFIAPI
ShimState (
  IN CONST EFI_SECURITY_ARCH_PROTOCOL  *This,
  IN UINT32                            AuthenticationStatus,
  IN CONST EFI_DEVICE_PATH_PROTOCOL    *File
  )
{
  VOID     *Buffer;
  UINTN    Size;
  BOOLEAN  Accepted;

  if ((File != NULL) && !EFI_ERROR (ReadPath (File, &Buffer, &Size))) {
    Accepted = ShimAccepts (Buffer, Size);
    FreePool (Buffer);
    if (Accepted) {
      return EFI_SUCCESS;
    }
  }

  return mFirmwareState (This, AuthenticationStatus, File);
}

/**
  Before this loader's own LoadImage: when shim started the loader, the firmware's check asks shim first.
**/
VOID
UniXNUShimBegin (
  VOID
  )
{
  if (mDepth++ != 0) {
    return;
  }

  if (!mLooked) {
    mLooked = TRUE;
    if (EFI_ERROR (gBS->LocateProtocol (&mShimLockGuid, NULL, (VOID **)&mShim))) {
      mShim = NULL;
    }

    if (mShim != NULL) {
      if (EFI_ERROR (gBS->LocateProtocol (&gEfiSecurity2ArchProtocolGuid, NULL, (VOID **)&mSecurity2))) {
        mSecurity2 = NULL;
      }

      if (EFI_ERROR (gBS->LocateProtocol (&gEfiSecurityArchProtocolGuid, NULL, (VOID **)&mSecurity))) {
        mSecurity = NULL;
      }

      UniXNULog (
        "shim: started by shim; the firmware's check of a program asks shim first (by its content %d, by its path %d)",
        mSecurity2 != NULL,
        mSecurity != NULL
        );
      if ((mSecurity2 == NULL) && (mSecurity == NULL)) {
        UniXNULog ("shim: this firmware shows neither service: a program signed with the owner's key alone will be refused");
      }
    }
  }

  if (mShim == NULL) {
    return;
  }

  if (mSecurity2 != NULL) {
    mFirmwareAuthentication        = mSecurity2->FileAuthentication;
    mSecurity2->FileAuthentication = ShimAuthentication;
  }

  if (mSecurity != NULL) {
    mFirmwareState                     = mSecurity->FileAuthenticationState;
    mSecurity->FileAuthenticationState = ShimState;
  }
}

/**
  After it: the firmware's check is the firmware's own again.
**/
VOID
UniXNUShimEnd (
  VOID
  )
{
  if ((mDepth == 0) || (--mDepth != 0) || (mShim == NULL)) {
    return;
  }

  if ((mSecurity2 != NULL) && (mSecurity2->FileAuthentication == ShimAuthentication)) {
    mSecurity2->FileAuthentication = mFirmwareAuthentication;
  }

  if ((mSecurity != NULL) && (mSecurity->FileAuthenticationState == ShimState)) {
    mSecurity->FileAuthenticationState = mFirmwareState;
  }
}
