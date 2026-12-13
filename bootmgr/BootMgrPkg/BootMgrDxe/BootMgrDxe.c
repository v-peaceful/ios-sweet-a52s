/*
 * BootMgrDxe.c — start the boot manager when the system is ready.
 *
 * The upstream a52sxq UEFI package has EDK2's BdsDxe but no platform boot
 * manager, so there is nothing that would boot our application for us. This
 * driver therefore starts it: at ReadyToBoot it finds the boot manager's
 * volume, loads \EFI\BOOTMGR\BootMgrApp.efi from it and starts it.
 *
 * The application shows the menu and boots the selected operating system. When
 * it returns -- because the user picked an entry that only wanted to run
 * something else -- this driver returns too and BdsDxe carries on.
 */
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/FirmwareVolume2.h>
#include <Protocol/SimpleFileSystem.h>

#include "../BootMgrEsp/BmEspLib.h"

#define BM_APP_PATH  L"\\EFI\\BOOTMGR\\BootMgrApp.efi"

/* A step marker: the console and the persistent log area in userdata, so a
 * crash in this driver is visible in `a52s.py bmlog` as well. */
STATIC
VOID
bm_dxe_mark (
  IN CONST CHAR8 *Format,
  ...
  )
{
	CHAR8   Line[128];
	VA_LIST Marker;

	VA_START (Marker, Format);
	AsciiVSPrint (Line, sizeof (Line), Format, Marker);
	VA_END (Marker);

	Print (L"BootMgrDxe: %a\r\n", Line);
	BmEspLogWrite (Line, AsciiStrLen (Line));
	BmEspLogWrite ("\n", 1);
	BmEspLogFlush ();
}

/* The boot manager application is also embedded in this driver's own firmware
 * volume (BootMgrApp.inf FILE_GUID), so it can be started even when no volume
 * holds it. */
#define BM_APP_FV_GUID \
	{ 0x7C3F1A66, 0x9E2D, 0x4C58, { 0xB0, 0xA7, 0x5D, 0x1E, 0x4F, 0x82, 0xC9, 0xB1 } }

STATIC
EFI_STATUS
bm_app_load_from_fv (
  OUT EFI_HANDLE *Image
  )
{
	EFI_STATUS                      Status;
	EFI_HANDLE                     *FvHandles = NULL;
	UINTN                           Count = 0;
	EFI_GUID                        AppGuid = BM_APP_FV_GUID;

	Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiFirmwareVolume2ProtocolGuid,
					  NULL, &Count, &FvHandles);
	if (EFI_ERROR (Status)) {
		Print (L"BootMgrDxe: no FirmwareVolume2 handles (%r)\r\n", Status);
		return Status;
	}
	Print (L"BootMgrDxe: trying %d firmware volumes\r\n", Count);

	for (UINTN Index = 0; Index < Count; Index++) {
		MEDIA_FW_VOL_FILEPATH_DEVICE_PATH  FvFile;
		EFI_DEVICE_PATH_PROTOCOL          *Path;

		ZeroMem (&FvFile, sizeof (FvFile));
		FvFile.Header.Type = MEDIA_DEVICE_PATH;
		FvFile.Header.SubType = MEDIA_PIWG_FW_FILE_DP;
		SetDevicePathNodeLength (&FvFile.Header, sizeof (FvFile));
		CopyGuid (&FvFile.FvFileName, &AppGuid);

		Path = AppendDevicePathNode (DevicePathFromHandle (FvHandles[Index]),
					      &FvFile.Header);
		if (Path == NULL) {
			continue;
		}
		Status = gBS->LoadImage (FALSE, gImageHandle, Path, NULL, 0, Image);
		FreePool (Path);
		if (!EFI_ERROR (Status)) {
			FreePool (FvHandles);
			return EFI_SUCCESS;
		}
		Print (L"BootMgrDxe: FV %d: LoadImage %r\r\n", Index, Status);
	}
	FreePool (FvHandles);
	return EFI_NOT_FOUND;
}

STATIC EFI_EVENT mReadyToBoot;

/* The device path of the application inside a volume, or NULL when the
 * volume does not hold it. */
STATIC
EFI_DEVICE_PATH_PROTOCOL *
bm_app_device_path (
  IN EFI_HANDLE Handle
  )
{
	EFI_STATUS                   Status;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *FileSystem;
	EFI_FILE_PROTOCOL           *Root;
	EFI_FILE_PROTOCOL           *File;

	Status = gBS->HandleProtocol (Handle, &gEfiSimpleFileSystemProtocolGuid,
				      (VOID **)&FileSystem);
	if (EFI_ERROR (Status)) {
		return NULL;
	}

	Status = FileSystem->OpenVolume (FileSystem, &Root);
	if (EFI_ERROR (Status)) {
		return NULL;
	}

	Status = Root->Open (Root, &File, BM_APP_PATH, EFI_FILE_MODE_READ, 0);
	if (EFI_ERROR (Status)) {
		Root->Close (Root);
		return NULL;
	}
	/* Close the file before the volume it belongs to: closing the root
	 * first leaves `File` pointing into a freed volume, and the next call
	 * through it jumps into whatever now lives there. */
	File->Close (File);
	Root->Close (Root);

	return FileDevicePath (Handle, BM_APP_PATH);
}

STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
	EFI_STATUS                    Status;
	EFI_HANDLE                   *Handles = NULL;
	UINTN                        Count = 0;
	EFI_DEVICE_PATH_PROTOCOL     *Path = NULL;
	EFI_HANDLE                   Image = NULL;

	(void)Event;
	(void)Context;

	BmEspLogAttach ();
	bm_dxe_mark ("ready to boot");

	Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid,
					  NULL, &Count, &Handles);
	if (EFI_ERROR (Status)) {
		bm_dxe_mark ("no SFS handles (%r)", Status);
		return;
	}
	bm_dxe_mark ("%d SFS volumes", Count);

	for (UINTN Index = 0; Index < Count; Index++) {
		Path = bm_app_device_path (Handles[Index]);
		if (Path != NULL) {
			bm_dxe_mark ("app found on volume %d", Index);
			break;
		}
	}

	if (Path == NULL) {
		DEBUG ((DEBUG_WARN, "BootMgrDxe: the boot manager is not on any volume (%d volumes)\n", Count));
		Print (L"BootMgrDxe: no \\EFI\\BOOTMGR\\BootMgrApp.efi on %d volumes, "
		       L"trying the firmware volumes\r\n", Count);
		bm_dxe_mark ("app not on any volume, trying the FVs");
		FreePool (Handles);
		Status = bm_app_load_from_fv (&Image);
		if (EFI_ERROR (Status)) {
			Print (L"BootMgrDxe: no firmware-volume copy either (%r)\r\n", Status);
			bm_dxe_mark ("no FV copy either (%r)", Status);
			return;
		}
		Print (L"BootMgrDxe: loaded the boot manager from the firmware volume\r\n");
		bm_dxe_mark ("loaded from FV");
		goto StartApp;
	}

	Status = gBS->LoadImage (FALSE, gImageHandle, Path, NULL, 0, &Image);
	if (EFI_ERROR (Status)) {
		DEBUG ((DEBUG_WARN, "BootMgrDxe: cannot load the boot manager (%r)\n", Status));
		Print (L"BootMgrDxe: LoadImage failed (%r)\r\n", Status);
		bm_dxe_mark ("LoadImage failed (%r)", Status);
		FreePool (Path);
		FreePool (Handles);
		return;
	}
	bm_dxe_mark ("LoadImage ok");

StartApp:

	/* The application is expected to stay in its menu forever; if it ever
	 * returns, start it again rather than letting BdsDxe run -- with no
	 * boot options BdsDxe prints "No Operating System Found!", shuts down
	 * and the phone reboots in a loop. */
	for (;;) {
		DEBUG ((DEBUG_INFO, "BootMgrDxe: starting the boot manager\n"));
		Print (L"BootMgrDxe: starting the boot manager\r\n");
		bm_dxe_mark ("StartImage");
		Status = gBS->StartImage (Image, NULL, NULL);
		bm_dxe_mark ("StartImage returned (%r)", Status);
		if (EFI_ERROR (Status)) {
			DEBUG ((DEBUG_WARN, "BootMgrDxe: the boot manager returned (%r)\n", Status));
		}
		gBS->Stall (1000000);
	}

	gBS->UnloadImage (Image);
	FreePool (Path);
	FreePool (Handles);
}

EFI_STATUS
EFIAPI
BootMgrDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
	(void)ImageHandle;
	(void)SystemTable;

	return EfiCreateEventReadyToBootEx (TPL_CALLBACK, OnReadyToBoot, NULL,
					   &mReadyToBoot);
}
