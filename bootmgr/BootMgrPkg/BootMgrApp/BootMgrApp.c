/*
 * BootMgrApp.c — the boot manager application.
 *
 * It finds its FAT volume, reads the configuration, shows the menu and does
 * what the selected entry says:
 *
 *   xnu-payload       load an ios-sweet SWEETXNU payload and boot XNU
 *   android-boot-img  chain-load a stock Android boot image
 *   efi-app           chain-load any .efi from the volume (the UEFI shell)
 *
 * The manager is meant to be the default boot option: it comes up in a couple
 * of seconds, shows the entries and boots the default one when the countdown
 * runs out. That way a PC-driven test always lands in a known operating
 * system, and a broken entry can never brick the bootloader.
 */
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/PartitionInfo.h>

#include "../BootMgrEsp/BmEspLib.h"
#include "bm_android.h"
#include "bm_config.h"
#include "bm_menu.h"
#include "bm_payload.h"
#include "bm_uefi.h"

#define BM_TITLE       "Galaxy A52s - boot manager"
#define BM_ENTRY_DIR   "bootmgr/entries"

/* The device tree the Android entry uses: the live one we captured from the
 * running phone. It lives on the volume next to the boot images. */
#define BM_DTB_FILE    "images/a52s.dtb"

STATIC BmVolume   mVolume;
STATIC BmConfig   mConfig;
STATIC BmMenu     mMenu;
STATIC uint32_t  *mPixels;
STATIC unsigned   mWidth, mHeight, mStride;

/* What the last BmEspScan() attempt did, for the diagnostic panel. */
STATIC BmEspStatus mScanWhy = BmEspNoPartitions;
STATIC UINT64      mScanDetail = 0;

/* Why the configuration could not be loaded, and whether the panel is showing
 * that instead of a menu. The generic status line used to hide both. */
STATIC CHAR8       mCfgWhy[BM_STATUS_MAX] = "not loaded";
STATIC BOOLEAN     mDiagConfig;

/* A step marker: the console (what a photo shows) and the persistent log area
 * in userdata (what survives a crash and can be read from recovery). */
STATIC
VOID
bm_app_mark (
  IN CONST CHAR8 *Format,
  ...
  )
{
	CHAR8   Line[128];
	VA_LIST Marker;

	VA_START (Marker, Format);
	AsciiVSPrint (Line, sizeof (Line), Format, Marker);
	VA_END (Marker);

	Print (L"BM: %a\r\n", Line);
	BmEspLogWrite (Line, AsciiStrLen (Line));
	BmEspLogWrite ("\n", 1);
	BmEspLogFlush ();
}

/* ------------------------------------------------------------------ */

/* The menu must exist before anything is drawn: BmMenu.cfg is a pointer that
 * only bm_menu_init fills in, and a status line can be set long before that
 * (a failed file read, for instance). */
STATIC BOOLEAN mMenuReady;

STATIC
VOID
bm_app_draw (
  VOID
  )
{
	if (mPixels != NULL && mMenuReady) {
		bm_menu_render (&mMenu, mPixels, mWidth, mHeight, mStride);
	}
}

STATIC
VOID
bm_app_status (
  IN CONST CHAR8 *Text
  )
{
	CHAR8   Line[BM_STATUS_MAX + 16];

	AsciiStrCpyS (mMenu.status, sizeof (mMenu.status), Text);
	bm_app_draw ();

	/* The status line is also kept in the log: the reason an entry
	 * failed used to be shown on the screen only, so it was lost unless
	 * someone photographed it (the first iOS attempt, 2026-12-13). */
	AsciiSPrint (Line, sizeof (Line), "status: %a", Text);
	BmEspLogWrite (Line, AsciiStrLen (Line));
	BmEspLogWrite ("\n", 1);
	BmEspLogFlush ();
}

STATIC
EFI_STATUS
bm_app_load_config (
  VOID
  )
{
	EFI_STATUS  Status;
	VOID       *Data = NULL;
	UINTN       Size = 0;
	CHAR8       Err[128];
	CHAR8       Names[BM_MAX_ENTRIES][BM_NAME_MAX];
	UINTN       Count = 0;

	ZeroMem (&mConfig, sizeof (mConfig));
	ZeroMem (Names, sizeof (Names));

	Status = bm_uefi_read_file (&mVolume, "bootmgr/bootmgr.conf", &Data, &Size);
	if (EFI_ERROR (Status)) {
		AsciiSPrint (Err, sizeof (Err), "no bootmgr.conf (%r)", Status);
		AsciiStrCpyS (mCfgWhy, sizeof (mCfgWhy), Err);
		bm_uefi_log_line (&mVolume, "BootMgrApp: %a", Err);
		bm_app_status (Err);
		return Status;
	}
	bm_config_parse_global (Data, Size, &mConfig, Err, sizeof (Err));
	FreePool (Data);

	Status = bm_uefi_list_dir (&mVolume, BM_ENTRY_DIR, Names, BM_MAX_ENTRIES,
				   &Count);
	if (EFI_ERROR (Status)) {
		AsciiSPrint (Err, sizeof (Err), "no entries directory (%r)", Status);
		AsciiStrCpyS (mCfgWhy, sizeof (mCfgWhy), Err);
		bm_uefi_log_line (&mVolume, "BootMgrApp: %a", Err);
		bm_app_status (Err);
		return Status;
	}
	bm_uefi_log_line (&mVolume, "BootMgrApp: %a lists %d entries", BM_ENTRY_DIR,
			  Count);
	/* The names the driver actually answered with: a short name here is the
	 * whole reason a menu can come up empty. */
	for (UINTN Index = 0; Index < Count && Index < 8; Index++) {
		bm_uefi_log_line (&mVolume, "BootMgrApp: name[%d] = %a", Index,
				  Names[Index]);
	}

	/* The loader is the portable one, so the path it builds and the way it
	 * reads each file are exercised by the host test. */
	ZeroMem (Err, sizeof (Err));
	{
		int Added = bm_config_load_entries (&mConfig, BM_ENTRY_DIR, Names, Count,
						    bm_uefi_read_text, &mVolume, Err,
						    sizeof (Err));

		bm_uefi_log_line (&mVolume, "BootMgrApp: %d entries loaded", Added);
	}

	if (mConfig.count == 0) {
		if (Err[0] == 0) {
			AsciiSPrint (mCfgWhy, sizeof (mCfgWhy), "%a: %d names, 0 parsed",
				     BM_ENTRY_DIR, Count);
		} else {
			/* Which file, and why: "0 parsed" on its own sent us
			 * looking in the wrong place once already. */
			AsciiStrCpyS (mCfgWhy, sizeof (mCfgWhy), Err);
		}
		bm_uefi_log_line (&mVolume, "BootMgrApp: %a", mCfgWhy);
	} else {
		AsciiSPrint (mCfgWhy, sizeof (mCfgWhy), "ok, %d entries", mConfig.count);
	}

	bm_config_finalise (&mConfig);
	return EFI_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* the entries                                                         */
/* ------------------------------------------------------------------ */

STATIC
EFI_STATUS
bm_app_run_xnu (
  IN BmEntry *Entry
  )
{
	EFI_STATUS      Status;
	VOID           *Data = NULL;
	UINTN           Size = 0;
	CHAR8           Path[BM_PATH_MAX];
	bm_xnu_plan     Plan;
	CHAR8           Why[160];

	AsciiSPrint (Path, sizeof (Path), "%a", Entry->image);
	Status = bm_uefi_read_file (&mVolume, Path, &Data, &Size);
	if (EFI_ERROR (Status)) {
		AsciiSPrint (Why, sizeof (Why), "cannot read %a (%r)", Path, Status);
		bm_app_status (Why);
		return Status;
	}

	bm_app_status ("booting XNU...");

	/* The command line in the entry replaces the one in the payload -- but
	 * only once the file is known to be a payload: writing into a short or
	 * foreign file would corrupt the heap. */
	if (Size < sizeof (bm_payload) ||
	    CompareMem (((bm_payload *)Data)->magic, BM_PAYLOAD_MAGIC, 8) != 0) {
		AsciiSPrint (Why, sizeof (Why), "%a is not a SWEETXNU payload", Path);
		bm_app_status (Why);
		FreePool (Data);
		return EFI_LOAD_ERROR;
	}

	/* The command line in the entry replaces the one in the payload. */
	{
		bm_payload *Payload = (bm_payload *)Data;

		if (Entry->cmdline[0] != 0) {
			AsciiStrCpyS (Payload->cmdline, sizeof (Payload->cmdline),
				      Entry->cmdline);
			Payload->cmdline[sizeof (Payload->cmdline) - 1] = 0;
		}
	}

	Status = bm_xnu_boot (&bm_uefi_ops, &mVolume, Data, Size, &Plan,
			      Why, sizeof (Why));
	if (Status == 0) {
		return EFI_SUCCESS;	/* not reached */
	}

	FreePool (Data);
	bm_app_status (Why);
	return Status;
}

STATIC
EFI_STATUS
bm_app_run_android (
  IN BmEntry *Entry
  )
{
	EFI_STATUS  Status;
	VOID       *Image = NULL;
	VOID       *Dtb = NULL;
	UINTN       ImageSize = 0, DtbSize = 0;
	CHAR8       Path[BM_PATH_MAX];
	CHAR8       Why[160];

	AsciiSPrint (Path, sizeof (Path), "%a", Entry->image);
	Why[0] = 0;
	Status = bm_uefi_read_boot_image (&mVolume, Path, &Image, &ImageSize, Why,
					  sizeof (Why));
	if (EFI_ERROR (Status)) {
		bm_app_status (Why);
		return Status;
	}

	Status = bm_uefi_read_file (&mVolume, BM_DTB_FILE, &Dtb, &DtbSize);
	if (EFI_ERROR (Status)) {
		FreePool (Image);
		AsciiSPrint (Why, sizeof (Why), "cannot read " BM_DTB_FILE " (%r)",
			     Status);
		bm_app_status (Why);
		return Status;
	}

	bm_app_status ("booting Android...");

	Status = bm_android_boot (&bm_uefi_android_ops, &mVolume, Image, ImageSize,
				 Dtb, DtbSize, Why, sizeof (Why));

	FreePool (Image);
	FreePool (Dtb);
	if (Status == 0) {
		return EFI_SUCCESS;	/* not reached */
	}
	bm_app_status (Why);
	return Status;
}

STATIC
EFI_STATUS
bm_app_run_efi (
  IN BmEntry *Entry
  )
{
	EFI_STATUS         Status;
	EFI_HANDLE         Image = NULL;
	EFI_DEVICE_PATH   *DevicePath;
	CHAR16             Path[BM_PATH_MAX];
	CHAR8              Why[160];

	bm_uefi_path_to_unicode (Entry->image, Path, sizeof (Path));

	/* Chain-load the .efi from our own volume (the UEFI shell, etc.). */
	DevicePath = FileDevicePath (mVolume.Handle, Path);
	if (DevicePath == NULL) {
		bm_app_status ("efi-app: out of memory");
		return EFI_OUT_OF_RESOURCES;
	}

	bm_app_status ("loading the application...");

	Status = gBS->LoadImage (FALSE, gImageHandle, DevicePath, NULL, 0, &Image);
	FreePool (DevicePath);
	if (EFI_ERROR (Status)) {
		AsciiSPrint (Why, sizeof (Why), "cannot load %a (%r)", Entry->image,
			     Status);
		bm_app_status (Why);
		return Status;
	}

	/* If it returns, report why and stay in the menu. */
	Status = gBS->StartImage (Image, NULL, NULL);
	AsciiSPrint (Why, sizeof (Why), "%a returned (%r)", Entry->image, Status);
	bm_app_status (Why);
	return Status;
}

/* Diagnostics shown on the panel when no boot manager volume is found:
 * synthesize the partition scan as menu entries so a photo of the screen
 * tells us exactly what the firmware saw. */
STATIC
VOID
bm_app_diag (
  VOID
  )
{
	EFI_HANDLE  *Handles = NULL;
	UINTN        Count = 0;
	CHAR8        Line[BM_NAME_MAX];

	mConfig.count = 0;

	gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid,
				 NULL, &Count, &Handles);
	if (Handles != NULL) {
		FreePool (Handles);
	}
	AsciiSPrint (Line, sizeof (Line), "SFS volumes: %d", Count);
	AsciiStrCpyS (mConfig.entries[mConfig.count].name,
		      sizeof (mConfig.entries[mConfig.count].name), Line);
	mConfig.count++;

	/* Was the slice published at all, and what did the last scan say? */
	AsciiSPrint (Line, sizeof (Line), "slice: %a", BmEspFindSlice () ? "published" : "none");
	AsciiStrCpyS (mConfig.entries[mConfig.count].name,
		      sizeof (mConfig.entries[mConfig.count].name), Line);
	mConfig.count++;
	AsciiSPrint (Line, sizeof (Line), "scan: %a 0x%lx", BmEspStatusName (mScanWhy),
		     mScanDetail);
	AsciiStrCpyS (mConfig.entries[mConfig.count].name,
		      sizeof (mConfig.entries[mConfig.count].name), Line);
	mConfig.count++;

	/* What the scan actually saw, newest lines first: the UEFI console
	 * scrolls away and a phone video cannot resolve it, the panel can.
	 * Eight rows are kept for the log so the partition list below still
	 * fits the 16 entries the menu draws. */
	{
		UINTN Total = BmEspLogCount ();
		UINTN First = (Total > 8) ? Total - 8 : 0;

		for (UINTN Index = First; Index < Total && mConfig.count < BM_MAX_ENTRIES - 3;
		     Index++) {
			CONST CHAR8 *Text = BmEspLogLine (Index);

			if (Text == NULL) {
				break;
			}
			AsciiStrCpyS (mConfig.entries[mConfig.count].name,
				      sizeof (mConfig.entries[mConfig.count].name), Text);
			mConfig.count++;
		}
	}

	Handles = NULL;
	Count = 0;
	if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol,
						  &gEfiPartitionInfoProtocolGuid,
						  NULL, &Count, &Handles))) {
		AsciiSPrint (Line, sizeof (Line), "GPT partitions: %d", Count);
		AsciiStrCpyS (mConfig.entries[mConfig.count].name,
			      sizeof (mConfig.entries[mConfig.count].name), Line);
		mConfig.count++;

		/* First pass: the userdata line, so it is never cut off by the
		 * 16-entry cap. */
		for (UINTN Index = 0; Index < Count && mConfig.count < BM_MAX_ENTRIES; Index++) {
			EFI_PARTITION_INFO_PROTOCOL *Part;
			EFI_BLOCK_IO_PROTOCOL       *BlockIo;
			UINT8                        Header[4096];	/* BlockSize multiple */
			UINTN                        j;

			if (EFI_ERROR (gBS->HandleProtocol (Handles[Index],
							    &gEfiPartitionInfoProtocolGuid,
							    (VOID **)&Part)) ||
			    Part->Type != PARTITION_TYPE_GPT) {
				continue;
			}
			{
				CONST CHAR16 *Want = L"userdata";
				BOOLEAN Match = TRUE;
				for (j = 0; ; j++) {
					CHAR16 A = Part->Info.Gpt.PartitionName[j];
					CHAR16 B = Want[j];
					if (A >= L'A' && A <= L'Z') A = (CHAR16)(A + 0x20);
					if (B >= L'A' && B <= L'Z') B = (CHAR16)(B + 0x20);
					if (A != B) { Match = FALSE; break; }
					if (B == 0) break;
				}
				if (!Match) {
					continue;
				}
			}
			AsciiSPrint (Line, sizeof (Line), "part: userdata");
			if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index],
							     &gEfiBlockIoProtocolGuid,
							     (VOID **)&BlockIo))) {
				AsciiSPrint (Line + AsciiStrLen (Line),
					    sizeof (Line) - AsciiStrLen (Line),
					    " blk=%d %a", BlockIo->Media->BlockSize,
					    BlockIo->Media->LogicalPartition ? "logical" : "whole");
				{
					EFI_STATUS R = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId,
									    0, sizeof (Header), Header);
					if (EFI_ERROR (R)) {
						AsciiSPrint (Line + AsciiStrLen (Line),
							    sizeof (Line) - AsciiStrLen (Line),
							    " read-err %r", R);
					} else if (CompareMem (Header, "SWEETESP", 8) == 0) {
						AsciiStrCatS (Line, sizeof (Line), " [SWEETESP]");
					} else {
						AsciiSPrint (Line + AsciiStrLen (Line),
							    sizeof (Line) - AsciiStrLen (Line),
							    " %02x%02x%02x%02x%02x%02x%02x%02x",
							    Header[0], Header[1], Header[2], Header[3],
							    Header[4], Header[5], Header[6], Header[7]);
					}
				}
			}
			AsciiStrCpyS (mConfig.entries[mConfig.count].name,
				      sizeof (mConfig.entries[mConfig.count].name), Line);
			mConfig.count++;
		}
		for (UINTN Index = 0; Index < Count && mConfig.count < BM_MAX_ENTRIES - 1; Index++) {
			EFI_PARTITION_INFO_PROTOCOL *Part;
			EFI_BLOCK_IO_PROTOCOL       *BlockIo;
			UINT8                        Header[512];

			if (EFI_ERROR (gBS->HandleProtocol (Handles[Index],
							    &gEfiPartitionInfoProtocolGuid,
							    (VOID **)&Part)) ||
			    Part->Type != PARTITION_TYPE_GPT) {
				continue;
			}
			AsciiSPrint (Line, sizeof (Line), "part: ");
			UINTN j = 6;
			for (UINTN k = 0; k < 36 && Part->Info.Gpt.PartitionName[k] != 0 && j < sizeof (Line) - 1; k++) {
				Line[j++] = (CHAR8)Part->Info.Gpt.PartitionName[k];
			}
			Line[j] = 0;

			if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index],
							     &gEfiBlockIoProtocolGuid,
							     (VOID **)&BlockIo)) &&
			    !EFI_ERROR (BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId,
							     0, sizeof (Header), Header)) &&
			    CompareMem (Header, "SWEETESP", 8) == 0) {
				AsciiStrCatS (Line, sizeof (Line), "  [SWEETESP]");
			}
			AsciiStrCpyS (mConfig.entries[mConfig.count].name,
				      sizeof (mConfig.entries[mConfig.count].name), Line);
			mConfig.count++;
		}
		if (Handles != NULL) {
			FreePool (Handles);
		}
	}
}

/* The last lines of the log as panel rows, newest last. A phone camera can
 * resolve the panel; it cannot resolve the scrolling UEFI console. */
STATIC
VOID
bm_app_diag_log_lines (
  VOID
  )
{
	UINTN Total = BmEspLogCount ();
	UINTN First = (Total > 8) ? Total - 8 : 0;

	for (UINTN Index = First; Index < Total && mConfig.count < BM_MAX_ENTRIES;
	     Index++) {
		CONST CHAR8 *Text = BmEspLogLine (Index);

		if (Text == NULL) {
			break;
		}
		AsciiStrCpyS (mConfig.entries[mConfig.count].name,
			      sizeof (mConfig.entries[mConfig.count].name), Text);
		mConfig.count++;
	}
}

/* The panel when the volume WAS found but the configuration was not usable:
 * the reason and the log tail. Without this the generic status line hides the
 * only thing worth knowing. */
STATIC
VOID
bm_app_diag_config (
  VOID
  )
{
	CHAR8 Line[BM_NAME_MAX];

	mConfig.count = 0;

	AsciiSPrint (Line, sizeof (Line), "cfg: %a", mCfgWhy);
	AsciiStrCpyS (mConfig.entries[mConfig.count].name,
		      sizeof (mConfig.entries[mConfig.count].name), Line);
	mConfig.count++;

	bm_app_diag_log_lines ();
}

/* ------------------------------------------------------------------ */
/* the entry point                                                     */
/* ------------------------------------------------------------------ */

EFI_STATUS
EFIAPI
BootMgrAppEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
	EFI_STATUS  Status;
	int         Key = 0;
	int         Got = 0;
	UINT64      LastTick = 0;
	int         HaveKey = 0;

	(void)ImageHandle;
	(void)SystemTable;

	/* Record everything from the first instruction on: the persistent log
	 * area in userdata survives a crash, the console does not. */
	BmEspLogAttach ();
	bm_app_mark ("app entry");

	Status = bm_uefi_framebuffer (&mPixels, &mWidth, &mHeight, &mStride);
	if (EFI_ERROR (Status)) {
		/* No panel: keep going anyway, the menu keys still work and the
		 * default entry still boots. What must never happen is returning
		 * to the firmware (see below). */
		Print (L"BootMgr: no graphics protocol (%r)\r\n", Status);
		mPixels = NULL;
	}
	bm_app_mark ("framebuffer -> %r", Status);

	/* The buttons, before the menu is shown. */
	bm_uefi_init_keys ();
	{
		UINTN Found = 0, Skipped = 0, Registered = 0;

		bm_uefi_key_counts (&Found, &Skipped, &Registered);
		bm_app_mark ("key drivers: %d (%d handles with the extended keyboard "
			     "protocol, %d of them the console, %d key notifications "
			     "accepted)", (INTN)bm_uefi_key_devices (), (INTN)Found,
			     (INTN)Skipped, (INTN)Registered);
	}

	/* The manager never returns to the firmware. If it did, BdsDxe would
	 * find no boot option, print "No Operating System Found!", shut down
	 * and the phone would reboot in a loop. Every failure -- no volume,
	 * no configuration, a missing image, a hand-off that came back --
	 * lands back in the menu with the reason in the status line. */
	for (;;) {
		int Chosen = -1;

		mMenuReady = FALSE;
		bm_app_mark ("find_volume");
		Status = bm_uefi_find_volume (&mVolume);
		bm_uefi_log_line (&mVolume, "BootMgrApp: find_volume -> %r", Status);
		if (EFI_ERROR (Status)) {
			/* The driver may have missed the partition, or the FAT
			 * driver may still be mounting the slice it published.
			 * Retry here: publish it ourselves when nobody did, then
			 * give the FAT driver a moment to mount it. */
			UINTN Attempt;

			mScanWhy = BmEspNoPartitions;
			mScanDetail = 0;
			bm_app_mark ("no volume yet: scanning");
			BmEspScan (&mScanWhy, &mScanDetail);
			bm_app_mark ("scan -> %a", BmEspStatusName (mScanWhy));
			for (Attempt = 0; Attempt < 30 && EFI_ERROR (Status); Attempt++) {
				gBS->Stall (100 * 1000);	/* 100 ms */
				Status = bm_uefi_find_volume (&mVolume);
			}
			bm_app_mark ("find_volume after scan -> %r", Status);
		}
		if (EFI_ERROR (Status)) {
			ZeroMem (&mConfig, sizeof (mConfig));
			ZeroMem (&mVolume, sizeof (mVolume));
			mDiagConfig = FALSE;
			bm_app_diag ();	/* shown on the panel instead of the menu */
		} else {
			bm_app_mark ("load_config");
			Status = bm_app_load_config ();
			bm_uefi_log_line (&mVolume, "BootMgrApp: load_config -> %r, %d entries",
					  Status, mConfig.count);
			mDiagConfig = FALSE;
			if (EFI_ERROR (Status) || mConfig.count == 0) {
				/* Keep the reason on the panel: the generic
				 * status line below would hide it. */
				ZeroMem (&mConfig, sizeof (mConfig));
				bm_app_diag_config ();
				mDiagConfig = TRUE;
			}
		}

		bm_app_mark ("menu_init");
		bm_menu_init (&mMenu, &mConfig, BM_TITLE);
		mMenuReady = TRUE;
		if (mConfig.count == 0) {
			bm_app_status ("no boot manager volume/configuration - retrying");
		} else if (mDiagConfig) {
			bm_app_status (mCfgWhy);
		}
		/* In diagnostic mode (or without a valid default entry) never
		 * auto-boot anything. */
		if (bm_config_default_index (&mConfig) < 0) {
			mMenu.countdown = -1;
		}
		bm_app_mark ("draw");
		bm_app_draw ();

		LastTick = 0;
		HaveKey = 0;
		for (;;) {
			UINT64 Now = bm_uefi_millis ();

			if (HaveKey) {
				HaveKey = 0;
				if (bm_menu_key (&mMenu, Key)) {
					Chosen = mMenu.selected;
					break;
				}
				bm_app_draw ();
			}

			/* The countdown ticks once a second. */
			if (mMenu.countdown >= 0 && Now - LastTick >= 1000) {
				LastTick = Now;
				mMenu.countdown--;
				if (mMenu.countdown < 0) {
					Chosen = bm_config_default_index (&mConfig);
					if (Chosen < 0 || Chosen >= mConfig.count) {
						/* Nothing bootable: wait for the user
						 * instead of falling through. */
						mMenu.countdown = -1;
						bm_app_draw ();
						continue;
					}
					break;
				}
				bm_app_draw ();
			}

			/* Every key is shown on the status line, with its code, so a
			 * photo of the panel says what each button sends. */
			Got = bm_uefi_poll_key (&Key, 100);
			if (Got != 0) {
				CHAR8   Line[BM_STATUS_MAX];
				CHAR8   Text[64];

				bm_uefi_last_key_text (Text, sizeof (Text));
				if (Got == 1) {
				/* Two volume keys pressed together confirm, for a phone
					 * with no key left to do that. */
					Key = bm_menu_keys_together (Key, bm_uefi_millis ());
					AsciiSPrint (Line, sizeof (Line), "%a -> %a", Text,
						     bm_menu_key_name (Key));
					HaveKey = 1;
				} else {
					AsciiStrCpyS (Line, sizeof (Line), Text);
				}
				bm_app_status (Line);
			}
		}

		if (Chosen < 0 || Chosen >= mConfig.count) {
			continue;	/* defensive; the loop above guards this */
		}

		{
			BmEntry *Entry = &mConfig.entries[Chosen];

			AsciiSPrint (mMenu.status, sizeof (mMenu.status), "booting %a...", Entry->name);
			bm_app_draw ();

			switch (Entry->type) {
			case BM_TYPE_XNU_PAYLOAD:
				bm_app_run_xnu (Entry);	/* does not return on success */
				break;
			case BM_TYPE_ANDROID_BOOT_IMG:
				bm_app_run_android (Entry);
				break;
			case BM_TYPE_EFI_APP:
				bm_app_run_efi (Entry);
				break;
			default:
				bm_app_status ("unknown entry type");
				break;
			}
			/* The run_* helpers leave the failure reason in the status
			 * line. Wait for the user, then show the menu again. */
			mMenu.countdown = -1;
		}
	}
	/* Not reached. */
}
