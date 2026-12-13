/*
 * BootMgrEsp.c — expose the boot manager's FAT volume to UEFI.
 *
 * The mechanism (the SWEETESP header, the slice, the 512-byte sector
 * translation) lives in BmEspLib.c, which BootMgrApp compiles as well so it can
 * retry when this driver missed the partition. See BmEspLib.h.
 */
#include "BmEspLib.h"

#include <Guid/EventGroup.h>
#include <Library/DebugLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

STATIC
VOID
EFIAPI
OnProtocolNotify (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
	BmEspStatus Why = BmEspNoPartitions;
	UINT64      Detail = 0;

	(void)Event;
	(void)Context;
	BmEspScan (&Why, &Detail);
}

STATIC
VOID
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
	BmEspStatus Why = BmEspNoPartitions;
	UINT64      Detail = 0;

	(void)Event;
	(void)Context;
	/* Last chance: some drivers install their protocols late. */
	BmEspScan (&Why, &Detail);
}

EFI_STATUS
EFIAPI
BootMgrEspEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
	EFI_EVENT   Event;

	(void)ImageHandle;
	(void)SystemTable;

	DEBUG ((DEBUG_INFO, "BootMgrEsp: waiting for the storage protocols\n"));

	/* The slice is found through PartitionInfo, but the two protocols can
	 * be installed in any order, so watch both -- and re-scan once more at
	 * ReadyToBoot in case everything was installed before this driver ran. */
	Event = EfiCreateProtocolNotifyEvent (&gEfiBlockIoProtocolGuid, TPL_CALLBACK,
					     OnProtocolNotify, NULL, NULL);
	if (Event == NULL) {
		return EFI_OUT_OF_RESOURCES;
	}
	Event = EfiCreateProtocolNotifyEvent (&gEfiPartitionInfoProtocolGuid, TPL_CALLBACK,
					     OnProtocolNotify, NULL, NULL);
	if (Event == NULL) {
		return EFI_OUT_OF_RESOURCES;
	}
	gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnReadyToBoot,
			    NULL, &gEfiEventReadyToBootGuid, &Event);
	/* Scan once right away as well. */
	OnProtocolNotify (NULL, NULL);
	return EFI_SUCCESS;
}
