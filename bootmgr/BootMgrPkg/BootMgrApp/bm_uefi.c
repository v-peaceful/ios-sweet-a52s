/*
 * bm_uefi.c — the UEFI side of the boot manager.
 */
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Guid/FileInfo.h>
#include <Protocol/BlockIo.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>

#include "bm_android.h"
#include "bm_menu.h"
#include "bm_uefi.h"
#include "../BootMgrEsp/BmEspLib.h"

/*
 * The panel is the framebuffer the bootloader left behind. SimpleFbDxe (the
 * a52sxq UEFI's graphics driver) finds it by looking up the memory region
 * named "Display Reserved", which the a52sxq memory map puts at 0xE1000000 --
 * the same splash_region the device tree describes. The pixel format is
 * PixelBlueGreenRedReserved8BitPerColor, so a pixel is 0x00RRGGBB in memory;
 * our colours carry an alpha byte that the panel ignores.
 */
#define BM_FB_FALLBACK_BASE   0xE1000000UL
#define BM_FB_FALLBACK_WIDTH  1080
#define BM_FB_FALLBACK_HEIGHT 2400

static UINT64   mStartTicks;

static UINT64
bm_uefi_now_ms (void)
{
	EFI_TIME  Time;

	if (EFI_ERROR (gRT->GetTime (&Time, NULL))) {
		return 0;
	}
	return ((UINT64)Time.Hour * 3600 + (UINT64)Time.Minute * 60 +
		(UINT64)Time.Second) * 1000 + (UINT64)Time.Nanosecond / 1000000;
}

UINT64
bm_uefi_millis(void)
{
	if (mStartTicks == 0) {
		mStartTicks = bm_uefi_now_ms ();
	}
	return bm_uefi_now_ms () - mStartTicks;
}

/* ------------------------------------------------------------------ */
/* files                                                               */
/* ------------------------------------------------------------------ */

/*
 * ASCII path -> the Unicode form the FAT driver wants: a leading backslash and
 * backslash separators. "bootmgr/bootmgr.conf" has to become
 * "\bootmgr\bootmgr.conf", or Open answers EFI_INVALID_PARAMETER.
 */
VOID
bm_uefi_path_to_unicode (
  IN  CONST CHAR8 *Path,
  OUT CHAR16      *Unicode,
  IN  UINTN        Size
  )
{
	UINTN n = 0;
	UINTN Max = (Size / sizeof (CHAR16)) - 1;

	if (Max == 0) {
		return;
	}
	if (Path[0] != '/' && Path[0] != '\\') {
		Unicode[n++] = L'\\';
	}
	for (UINTN i = 0; Path[i] != 0 && n < Max; i++) {
		Unicode[n++] = (Path[i] == '/') ? L'\\' : (CHAR16)Path[i];
	}
	Unicode[n] = 0;
}

static EFI_STATUS
bm_uefi_open (
  IN  BmVolume   *Vol,
  IN  CONST CHAR8 *Path,
  OUT EFI_FILE_PROTOCOL **File
  )
{
	CHAR16  Unicode[256];

	bm_uefi_path_to_unicode (Path, Unicode, sizeof (Unicode));

	/* The FAT driver opens full paths directly. */
	return Vol->Root->Open (Vol->Root, File, Unicode, EFI_FILE_MODE_READ, 0);
}

EFI_STATUS
bm_uefi_read_file (
  IN  BmVolume   *Vol,
  IN  CONST CHAR8 *Path,
  OUT VOID       **Data,
  OUT UINTN      *Size
  )
{
	EFI_STATUS        Status;
	EFI_FILE_PROTOCOL *File;
	UINTN             FileSize = 0;
	UINT8             *Buffer;

	*Data = NULL;
	if (Size != NULL) {
		*Size = 0;
	}

	Status = bm_uefi_open (Vol, Path, &File);
	if (EFI_ERROR (Status)) {
		return Status;
	}

	{
		UINT8         InfoBuf[512];
		UINTN         InfoSize = sizeof (InfoBuf);
		EFI_FILE_INFO *Info = (EFI_FILE_INFO *)InfoBuf;

		Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, InfoBuf);
		if (EFI_ERROR (Status)) {
			File->Close (File);
			return Status;
		}
		FileSize = (UINTN)Info->FileSize;
	}

	/* A bogus size from the driver must never become a heap overflow: the
	 * biggest file the volume carries is the stock boot image (96 MiB), and
	 * FileSize + 1 would wrap to zero for a size of all ones. */
	if (FileSize == 0 || FileSize > BM_MAX_FILE_SIZE) {
		File->Close (File);
		return EFI_VOLUME_CORRUPTED;
	}

	Buffer = AllocateZeroPool (FileSize + 1);
	if (Buffer == NULL) {
		File->Close (File);
		return EFI_OUT_OF_RESOURCES;
	}

	{
		UINTN ToRead = FileSize;

		Status = File->Read (File, &ToRead, Buffer);
		File->Close (File);
		if (EFI_ERROR (Status)) {
			FreePool (Buffer);
			return Status;
		}
		if (ToRead > FileSize) {
			FreePool (Buffer);
			return EFI_VOLUME_CORRUPTED;
		}
		FileSize = ToRead;
	}

	*Data = Buffer;
	if (Size != NULL) {
		*Size = FileSize;
	}
	return EFI_SUCCESS;
}

/* The entry loader's reader: at most `len` bytes of a small text file, or
 * (size_t)-1 when it cannot be read. */
size_t
bm_uefi_read_text (
  IN  VOID       *Ctx,
  IN  CONST char *Path,
  OUT char       *Buf,
  IN  size_t     Len
  )
{
	EFI_STATUS        Status;
	EFI_FILE_PROTOCOL *File;
	UINTN             ToRead = Len;

	Status = bm_uefi_open ((BmVolume *)Ctx, Path, &File);
	if (EFI_ERROR (Status)) {
		return (size_t)-1;
	}
	Status = File->Read (File, &ToRead, Buf);
	File->Close (File);
	if (EFI_ERROR (Status) || ToRead > Len) {
		return (size_t)-1;
	}
	return ToRead;
}

/*
 * Read the part of a boot image the loader needs: the header, the kernel
 * and the ramdisk. The stock image is a whole 96 MiB partition of which
 * about 50 MiB are used, and reading all of it needs a 96 MiB block of
 * free memory for no reason. `Why` gets the reason when this fails.
 */
EFI_STATUS
bm_uefi_read_boot_image (
  IN  BmVolume     *Vol,
  IN  CONST CHAR8  *Path,
  OUT VOID         **Data,
  OUT UINTN        *Size,
  OUT CHAR8        *Why,
  IN  UINTN        WhyLen
  )
{
	EFI_STATUS        Status;
	EFI_FILE_PROTOCOL *File = NULL;
	UINT8             *Buffer = NULL;
	UINTN             FileSize = 0;
	UINTN             Probe;
	UINTN             ToRead;
	UINT32            Version, Page;
	bm_android_image  Image;

	*Data = NULL;
	*Size = 0;
	Status = bm_uefi_open (Vol, Path, &File);
	if (EFI_ERROR (Status)) {
		AsciiSPrint (Why, WhyLen, "cannot open %a (%r)", Path, Status);
		return Status;
	}

	{
		UINT8         InfoBuf[512];
		UINTN         InfoSize = sizeof (InfoBuf);
		EFI_FILE_INFO *Info = (EFI_FILE_INFO *)InfoBuf;

		Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, InfoBuf);
		if (!EFI_ERROR (Status)) {
			FileSize = (UINTN)Info->FileSize;
		}
	}
	if (EFI_ERROR (Status) || FileSize == 0 || FileSize > BM_MAX_FILE_SIZE) {
		Status = EFI_VOLUME_CORRUPTED;
		goto fail;
	}

	/* The header page and the start of the kernel (its own header sits
	 * 0x38 bytes into the image): page size first, then that much. */
	Probe = 64;
	Buffer = AllocatePool (Probe);
	if (Buffer == NULL) {
		Status = EFI_OUT_OF_RESOURCES;
		goto fail;
	}
	ToRead = Probe;
	Status = File->Read (File, &ToRead, Buffer);
	if (EFI_ERROR (Status)) {
		goto fail;
	}
	Version = (UINT32)Buffer[40] | ((UINT32)Buffer[41] << 8) |
		  ((UINT32)Buffer[42] << 16) | ((UINT32)Buffer[43] << 24);
	if (Version >= 3) {
		Page = 4096;
	} else {
		Page = (UINT32)Buffer[36] | ((UINT32)Buffer[37] << 8) |
		       ((UINT32)Buffer[38] << 16) | ((UINT32)Buffer[39] << 24);
		if (Page < 512 || Page > 65536 || (Page & (Page - 1)) != 0) {
			Status = EFI_VOLUME_CORRUPTED;
			goto fail;
		}
	}
	FreePool (Buffer);
	Buffer = NULL;

	Probe = Page + 64;
	Buffer = AllocatePool (Probe);
	if (Buffer == NULL) {
		Status = EFI_OUT_OF_RESOURCES;
		goto fail;
	}
	Status = File->SetPosition (File, 0);
	if (!EFI_ERROR (Status)) {
		ToRead = Probe;
		Status = File->Read (File, &ToRead, Buffer);
	}
	if (EFI_ERROR (Status)) {
		goto fail;
	}
	/* `len` is the file's size: the checks are about where the kernel
	 * and the ramdisk end, not about this short buffer. */
	if (bm_android_parse (Buffer, FileSize, &Image, Why, WhyLen) != 0) {
		Status = EFI_LOAD_ERROR;
		goto fail;
	}
	FreePool (Buffer);
	Buffer = NULL;

	ToRead = (UINTN)(Image.ramdisk_off + Image.ramdisk_size);
	Buffer = AllocatePool (ToRead);
	if (Buffer == NULL) {
		Status = EFI_OUT_OF_RESOURCES;
		goto fail;
	}
	Status = File->SetPosition (File, 0);
	if (!EFI_ERROR (Status)) {
		Status = File->Read (File, &ToRead, Buffer);
	}
	if (!EFI_ERROR (Status) && ToRead != (UINTN)(Image.ramdisk_off + Image.ramdisk_size)) {
		Status = EFI_VOLUME_CORRUPTED;
	}
	if (EFI_ERROR (Status)) {
		goto fail;
	}

	File->Close (File);
	*Data = Buffer;
	*Size = ToRead;
	return EFI_SUCCESS;

fail:
	if (Buffer != NULL) {
		FreePool (Buffer);
	}
	File->Close (File);
	if (Why != NULL && WhyLen > 0 && Why[0] == 0) {
		AsciiSPrint (Why, WhyLen, "cannot read %a (%r)", Path, Status);
	}
	return Status;
}

EFI_STATUS
bm_uefi_write_file (
  IN  BmVolume   *Vol,
  IN  CONST CHAR8 *Path,
  IN  CONST VOID *Data,
  IN  UINTN      Size
  )
{
	EFI_STATUS        Status;
	EFI_FILE_PROTOCOL *File;
	UINTN             Written = Size;
	CHAR16            Unicode[256];
	UINTN             i, n = 0;

	for (i = 0; Path[i] != 0 && n < 255; i++)
		Unicode[n++] = (CHAR16)Path[i];
	Unicode[n] = 0;

	Status = Vol->Root->Open (Vol->Root, &File, Unicode,
				  EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE |
				  EFI_FILE_MODE_CREATE, 0);
	if (EFI_ERROR (Status)) {
		return Status;
	}

	/* Append: seek to the end of whatever is there. */
	File->SetPosition (File, 0xFFFFFFFFFFFFFFFFULL);
	Status = File->Write (File, &Written, (VOID *)Data);
	File->Close (File);
	return Status;
}

/* ------------------------------------------------------------------ */
/* finding the volume                                                  */
/* ------------------------------------------------------------------ */

EFI_STATUS
bm_uefi_find_volume (
  OUT BmVolume *Vol
  )
{
	EFI_STATUS                    Status;
	EFI_HANDLE                    *Handles = NULL;
	UINTN                         Count = 0;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *FileSystem;
	EFI_FILE_PROTOCOL             *Root;

	Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid,
					  NULL, &Count, &Handles);
	if (EFI_ERROR (Status)) {
		CHAR8 Line[64];

		AsciiSPrint (Line, sizeof (Line), "find_volume: no SFS handles (%r)\n", Status);
		BmEspLogWrite (Line, AsciiStrLen (Line));
		BmEspLogFlush ();
		return Status;
	}
	{
		CHAR8 Line[64];

		AsciiSPrint (Line, sizeof (Line), "find_volume: %d SFS handles\n", Count);
		BmEspLogWrite (Line, AsciiStrLen (Line));
		BmEspLogFlush ();
	}

	for (UINTN Index = 0; Index < Count; Index++) {
		CHAR8 Line[64];

		Status = gBS->HandleProtocol (Handles[Index],
					      &gEfiSimpleFileSystemProtocolGuid,
					      (VOID **)&FileSystem);
		if (EFI_ERROR (Status)) {
			continue;
		}
		AsciiSPrint (Line, sizeof (Line), "sfs[%d]: OpenVolume\n", Index);
		BmEspLogWrite (Line, AsciiStrLen (Line));
		BmEspLogFlush ();
		Status = FileSystem->OpenVolume (FileSystem, &Root);
		AsciiSPrint (Line, sizeof (Line), "sfs[%d]: OpenVolume -> %r\n", Index, Status);
		BmEspLogWrite (Line, AsciiStrLen (Line));
		BmEspLogFlush ();
		if (EFI_ERROR (Status)) {
			continue;
		}
		/* Look for the configuration directory: the volume that has it
		 * is the boot manager's volume. */
		{
			EFI_FILE_PROTOCOL *Dir = NULL;

			AsciiSPrint (Line, sizeof (Line), "sfs[%d]: open \\bootmgr\n", Index);
			BmEspLogWrite (Line, AsciiStrLen (Line));
			BmEspLogFlush ();
			Status = Root->Open (Root, &Dir, L"\\bootmgr", EFI_FILE_MODE_READ, 0);
			AsciiSPrint (Line, sizeof (Line), "sfs[%d]: open -> %r\n", Index, Status);
			BmEspLogWrite (Line, AsciiStrLen (Line));
			BmEspLogFlush ();
			if (!EFI_ERROR (Status)) {
				Dir->Close (Dir);
				Vol->Handle = Handles[Index];
				Vol->FileSystem = FileSystem;
				Vol->Root = Root;
				FreePool (Handles);
				return EFI_SUCCESS;
			}
		}
		Root->Close (Root);
	}

	FreePool (Handles);
	return EFI_NOT_FOUND;
}

/* ------------------------------------------------------------------ */
/* listing a directory                                                 */
/* ------------------------------------------------------------------ */

/*
 * List the names in a directory. EFI_FILE_INFO has a variable length file
 * name, so the buffer has to be big enough for the longest one and the
 * structure has to be aligned.
 */
EFI_STATUS
bm_uefi_list_dir (
  IN  BmVolume   *Vol,
  IN  CONST CHAR8 *Dir,
  OUT CHAR8      (*Names)[BM_NAME_MAX],
  IN  UINTN      Max,
  OUT UINTN      *Count
  )
{
	EFI_STATUS        Status;
	EFI_FILE_PROTOCOL *Directory;
	CHAR16            Unicode[256];

	*Count = 0;

	bm_uefi_path_to_unicode (Dir, Unicode, sizeof (Unicode));

	Status = Vol->Root->Open (Vol->Root, &Directory, Unicode, EFI_FILE_MODE_READ, 0);
	if (EFI_ERROR (Status)) {
		return Status;
	}

	for (;;) {
		UINT8         Buffer[1024];
		EFI_FILE_INFO *Info = (EFI_FILE_INFO *)Buffer;
		UINTN         Size = sizeof (Buffer);
		UINTN         Header = OFFSET_OF (EFI_FILE_INFO, FileName);

		Status = Directory->Read (Directory, &Size, Buffer);
		if (EFI_ERROR (Status) || Size == 0) {
			break;			/* end of the directory */
		}
		/* The lower bound is the fixed part plus one character, NOT
		 * sizeof (EFI_FILE_INFO): the driver sizes each record to its
		 * name, and the first entry of every directory is ".", whose
		 * record is 80 + StrSize (L".") = 84 bytes -- less than the 88
		 * that sizeof (EFI_FILE_INFO) pads to. Bailing out there made
		 * every directory look empty. */
		if (Size < Header + sizeof (CHAR16)) {
			break;			/* not even a header and one character */
		}
		{
			UINTN Available = (Size - Header) / sizeof (CHAR16);
			UINTN Chars = 0;
			UINTN j;

			while (Chars < Available && Info->FileName[Chars] != 0) {
				Chars++;
			}
			/* Chars == Available means the driver returned the name
			 * without its NUL: keep the characters that are inside the
			 * bytes we were given rather than discarding the entry. */
			if (Chars == 0 || Chars >= BM_NAME_MAX) {
				continue;
			}
			if (*Count >= Max) {
				break;
			}

			for (j = 0; j < Chars && j < BM_NAME_MAX - 1; j++)
				Names[*Count][j] = (CHAR8)Info->FileName[j];
			Names[*Count][j] = 0;
			(*Count)++;
		}
	}

	Directory->Close (Directory);
	return EFI_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* the panel                                                           */
/* ------------------------------------------------------------------ */

EFI_STATUS
bm_uefi_framebuffer (
  OUT uint32_t **Pixels,
  OUT unsigned  *Width,
  OUT unsigned  *Height,
  OUT unsigned  *Stride
  )
{
	EFI_STATUS                    Status;
	EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop;
	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info;

	*Pixels = NULL;

	Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL,
				      (VOID **)&Gop);
	if (EFI_ERROR (Status)) {
		return Status;
	}

	Info = Gop->Mode->Info;
	if (Gop->Mode->FrameBufferBase == 0 || Info == NULL) {
		return EFI_NOT_FOUND;
	}

	*Pixels  = (uint32_t *)(UINTN)Gop->Mode->FrameBufferBase;
	*Width   = Info->HorizontalResolution ? Info->HorizontalResolution
					       : BM_FB_FALLBACK_WIDTH;
	*Height  = Info->VerticalResolution ? Info->VerticalResolution
					    : BM_FB_FALLBACK_HEIGHT;
	*Stride  = *Width;
	return EFI_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* keys                                                                */
/* ------------------------------------------------------------------ */

/*
 * Where the keys come from. The firmware's button driver on this phone
 * (Qualcomm's ButtonsDxe) offers only the extended keyboard protocol, and
 * the plain console (gST->ConIn) collects from drivers with the plain one --
 * which here is the serial port. So reading the console alone meant that no
 * button did anything.
 *
 * The keys are therefore taken from three places:
 *
 *   1. a notification registered with each extended keyboard driver for the
 *      keys a phone can have (how the firmware's own menu learns of volume
 *      up),
 *   2. each such driver's ReadKeyStrokeEx, which also tells us about keys we
 *      did not think of,
 *   3. the plain console.
 *
 * The console splitter repeats every key of the drivers behind it, so the
 * drivers themselves are used and the splitter is left out. A press may be
 * reported by both the notification and the read; that is one press, and is
 * answered once.
 */
#define BM_KEY_DEVICES  8
#define BM_KEY_REPEAT_MS  120

STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *mKeyDevices[BM_KEY_DEVICES];
STATIC UINTN                  mKeyDeviceCount;
/* What the search for the drivers saw, for the log. */
STATIC UINTN                  mKeyFound;       /* handles with the extended protocol */
STATIC UINTN                  mKeySkipped;     /* of those, the console's own handle */
STATIC UINTN                  mKeyRegistered;  /* key notifications the drivers accepted */
STATIC EFI_KEY_DATA           mNotifiedKey;
STATIC volatile BOOLEAN      mNotified;
STATIC EFI_INPUT_KEY         mLastKey;
STATIC UINT64                 mLastKeyMs;
STATIC BOOLEAN                mHaveLastKey;

/* The key of the last press, for the panel and the log. */
STATIC EFI_INPUT_KEY         mSeenKey;
STATIC CONST CHAR8            *mSeenVia;
STATIC BOOLEAN                mHaveSeen;

STATIC
EFI_STATUS
EFIAPI
bm_uefi_key_notify (
  IN EFI_KEY_DATA *KeyData
  )
{
	if (!mNotified) {
		/* The first press is the one that is kept. */
		CopyMem ((VOID *)&mNotifiedKey, (VOID *)KeyData, sizeof (mNotifiedKey));
		mNotified = TRUE;
	}
	return EFI_SUCCESS;
}

/* Every key a phone might report, for the notifications: the scan codes the
 * firmware knows, each with no character, and the characters that mean
 * "yes" with no scan code. */
STATIC
CONST EFI_KEY_DATA
bm_uefi_key_candidates (
  IN UINTN  Index
  )
{
	STATIC CONST UINT16 Scans[] = {
		SCAN_UP, SCAN_DOWN, SCAN_RIGHT, SCAN_LEFT,
		SCAN_HOME, SCAN_END, SCAN_PAGE_UP, SCAN_PAGE_DOWN,
		SCAN_INSERT, SCAN_DELETE, SCAN_ESC, SCAN_PAUSE,
		SCAN_F1, SCAN_F2, SCAN_F3, SCAN_F4, SCAN_F5, SCAN_F6,
		SCAN_F7, SCAN_F8, SCAN_F9, SCAN_F10, SCAN_F11, SCAN_F12,
	};
	STATIC CONST CHAR16 Chars[] = {
		L'\r', L'\n', L'\t', 0x1B, L' ', L'y', L'Y', L'\b',
	};
	EFI_KEY_DATA Data;

	ZeroMem (&Data, sizeof (Data));
	if (Index < ARRAY_SIZE (Scans)) {
		Data.Key.ScanCode = Scans[Index];
	} else if (Index - ARRAY_SIZE (Scans) < ARRAY_SIZE (Chars)) {
		Data.Key.UnicodeChar = Chars[Index - ARRAY_SIZE (Scans)];
	}
	return Data;
}

#define BM_KEY_CANDIDATES  (32)

/* The keys the notifications are registered for. A driver may keep the
 * address it is given, so these live as long as the firmware. */
STATIC EFI_KEY_DATA mKeyCandidates[BM_KEY_CANDIDATES];

STATIC
int
bm_uefi_key_to_menu (
  IN UINT16  ScanCode,
  IN CHAR16  Character,
  IN int     *Key
  )
{
	switch (ScanCode) {
	case SCAN_UP:
	case SCAN_LEFT:
		*Key = BM_KEY_UP;
		return 1;
	case SCAN_DOWN:
	case SCAN_RIGHT:
		*Key = BM_KEY_DOWN;
		return 1;
	case SCAN_ESC:
		*Key = BM_KEY_ESC;
		return 1;
	default:
		break;
	}

	switch (Character) {
	case L'\r':
	case L'\n':
		*Key = BM_KEY_ENTER;
		return 1;
	default:
		return 0;
	}
}

/* Find the keyboard drivers. Called once, before the menu is shown. */
VOID
bm_uefi_init_keys (
  VOID
  )
{
	EFI_HANDLE  *Handles = NULL;
	UINTN        Count = 0;
	EFI_STATUS   Status;

	for (UINTN Candidate = 0; Candidate < BM_KEY_CANDIDATES; Candidate++) {
		mKeyCandidates[Candidate] = bm_uefi_key_candidates (Candidate);
	}
	mKeyDeviceCount = 0;
	mKeyFound       = 0;
	mKeySkipped     = 0;
	mKeyRegistered  = 0;
	mNotified       = FALSE;
	mHaveLastKey    = FALSE;
	mHaveSeen       = FALSE;

	Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInputExProtocolGuid,
					  NULL, &Count, &Handles);
	if (EFI_ERROR (Status)) {
		return;
	}
	for (UINTN Index = 0; Index < Count && mKeyDeviceCount < BM_KEY_DEVICES; Index++) {
		EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *Ex     = NULL;

		Status = gBS->HandleProtocol (Handles[Index],
					      &gEfiSimpleTextInputExProtocolGuid, (VOID **)&Ex);
		if (EFI_ERROR (Status) || Ex == NULL) {
			continue;
		}
		mKeyFound++;
		/* Only the console itself is left out. An earlier version left
		 * out every handle that also has the plain SimpleTextIn
		 * protocol, taking it for the console splitter; but the
		 * phone's button driver offers BOTH protocols on one handle
		 * (read from ButtonsDxe.patched.efi: it refers to
		 * gEfiSimpleTextInProtocolGuid as well as to
		 * gEfiSimpleTextInputExProtocolGuid), so the menu found
		 * "key drivers: 0" and no button did anything. The console
		 * splitter is recognised by its handle instead. */
		if (Handles[Index] == gST->ConsoleInHandle) {
			mKeySkipped++;
			continue;
		}
		Ex->Reset (Ex, FALSE);
		/* A driver may refuse a key it has no button for. */
		for (UINTN Candidate = 0; Candidate < BM_KEY_CANDIDATES; Candidate++) {
			EFI_KEY_DATA *Data = &mKeyCandidates[Candidate];
			VOID         *Notify = NULL;

			if (Data->Key.ScanCode == SCAN_NULL && Data->Key.UnicodeChar == 0) {
				continue;
			}
			if (!EFI_ERROR (Ex->RegisterKeyNotify (Ex, Data, bm_uefi_key_notify,
							       &Notify))) {
				mKeyRegistered++;
			}
		}
		mKeyDevices[mKeyDeviceCount++] = Ex;
	}
	FreePool (Handles);
}

/*
 * Wait for a key. Returns 1 when a key the menu knows arrived (in `key`), 2
 * when some other key arrived (bm_uefi_last_key_text says which), 0 when
 * nothing arrived. The wait is one poll: the caller calls again.
 */
int
bm_uefi_poll_key (
  OUT int    *Key,
  IN  UINTN  TimeoutMs
  )
{
	EFI_STATUS     Status;
	EFI_KEY_DATA   Data;
	EFI_INPUT_KEY  Plain;
	EFI_INPUT_KEY  This;
	CONST CHAR8    *Via;

	(void)TimeoutMs;
	for (;;) {
		if (mNotified) {
			mNotified     = FALSE;
			This          = mNotifiedKey.Key;
			Via           = "notify";
		} else {
			Status = EFI_NOT_READY;
			for (UINTN Index = 0; Index < mKeyDeviceCount; Index++) {
				Status = mKeyDevices[Index]->ReadKeyStrokeEx (mKeyDevices[Index],
									      &Data);
				if (!EFI_ERROR (Status)) {
					break;
				}
			}
			if (!EFI_ERROR (Status)) {
				This = Data.Key;
				Via  = "extended";
			} else {
				if (gST->ConIn == NULL) {
					return 0;
				}
				Status = gST->ConIn->ReadKeyStroke (gST->ConIn, &Plain);
				if (EFI_ERROR (Status)) {
					return 0;
				}
				This.ScanCode    = Plain.ScanCode;
				This.UnicodeChar = Plain.UnicodeChar;
				Via              = "console";
			}
		}

		/* The same key this soon after the last one is that press, told
		 * twice (a notification and a queued read, say). */
		if (mHaveLastKey &&
		    This.ScanCode == mLastKey.ScanCode &&
		    This.UnicodeChar == mLastKey.UnicodeChar &&
		    bm_uefi_millis () - mLastKeyMs < BM_KEY_REPEAT_MS) {
			continue;
		}
		mLastKey    = This;
		mLastKeyMs  = bm_uefi_millis ();
		mHaveLastKey = TRUE;
		mSeenKey    = This;
		mSeenVia    = Via;
		mHaveSeen   = TRUE;

		{
			CHAR8 Line[64];

			AsciiSPrint (Line, sizeof (Line), "key %04x/%04x (%a) -> %a",
				     (UINT32)This.ScanCode, (UINT32)This.UnicodeChar, Via,
				     bm_uefi_key_to_menu (This.ScanCode, This.UnicodeChar, Key) ?
				     bm_menu_key_name (*Key) : "no function");
			Print (L"BootMgr: %a\r\n", Line);
			BmEspLogWrite (Line, AsciiStrLen (Line));
			BmEspLogWrite ("\n", 1);
			BmEspLogFlush ();
		}
		return bm_uefi_key_to_menu (This.ScanCode, This.UnicodeChar, Key) ? 1 : 2;
	}
}

/* How many keyboard drivers were found. */
UINTN
bm_uefi_key_devices (
  VOID
  )
{
	return mKeyDeviceCount;
}

/* What the search for the drivers saw, for the log. */
VOID
bm_uefi_key_counts (
  OUT UINTN  *Found,
  OUT UINTN  *Skipped,
  OUT UINTN  *Registered
  )
{
	if (Found) {
		*Found = mKeyFound;
	}
	if (Skipped) {
		*Skipped = mKeySkipped;
	}
	if (Registered) {
		*Registered = mKeyRegistered;
	}
}

/* Describes the last key that arrived, for the status line. */
VOID
bm_uefi_last_key_text (
  OUT CHAR8  *Text,
  IN  UINTN  Size
  )
{
	if (!mHaveSeen) {
		AsciiSPrint (Text, Size, "no key seen yet");
		return;
	}
	AsciiSPrint (Text, Size, "key %04x/%04x (%a)",
		     (UINT32)mSeenKey.ScanCode, (UINT32)mSeenKey.UnicodeChar, mSeenVia);
}

/* ------------------------------------------------------------------ */
/* the platform operations for the XNU hand-off                         */
/* ------------------------------------------------------------------ */

VOID EFIAPI
BmEnter (
  IN UINT64 FirstArgPa,
  IN UINT64 EntryPa,
  IN UINT64 FlushBase,
  IN UINT64 FlushSize
  );

VOID EFIAPI
BmFlush (
  IN UINT64 Base,
  IN UINT64 Size
  );

VOID EFIAPI
BmElState (
  OUT UINT64 *El,
  OUT UINT64 *HcrEl2,
  OUT UINT64 *CnthctlEl2,
  OUT UINT64 *Sctlr
  );

/* One line of the hand-off, on the panel and in the persistent log. */
static VOID
bm_uefi_note (
  IN CONST CHAR8 *Line
  )
{
	DEBUG ((DEBUG_INFO, "BootMgr: %a\n", Line));
	Print (L"BootMgr: %a\r\n", Line);
	BmEspLogWrite (Line, AsciiStrLen (Line));
	BmEspLogWrite ("\n", 1);
	BmEspLogFlush ();
}

STATIC CONST CHAR8 * CONST  mMemoryTypeNames[] = {
  "reserved", "loader code", "loader data", "boot code", "boot data",
  "runtime code", "runtime data", "conventional", "device",
  "persistent", "unusable", "ACPI reclaim", "ACPI NVS", "MMIO",
  "MMIO port space", "PAL code"
};

/*
 * What the firmware's memory map says about the kernel window.
 *
 * The firmware hands memory out from the top of RAM downwards
 * (MdeModulePkg Core/Dxe/Mem/Page.c, CoreFindFreePagesI: "the best match"
 * is the highest free range that fits), and the upper DDR bank is the
 * highest RAM this phone has. So everything the firmware, its drivers and
 * this application have allocated sits at the TOP of that bank, right
 * above the window the kernel asks for. The window can only be claimed
 * while that leaves enough room, and this says how much there is.
 *
 * Read-only: the map is copied with a normal boot service. Returns the
 * number of bytes in use inside [Addr, Addr + Size); UsedType receives
 * the type with the most bytes in it and FreeAbove the conventional memory
 * that lies above the window. MAX_UINT64 means the map could not be read.
 */
static UINT64
bm_uefi_window_use (
  IN  UINT64  Addr,
  IN  UINT64  Size,
  OUT UINT32  *UsedType,
  OUT UINT64  *LowestUsed,
  OUT UINT64  *FreeAbove
  )
{
	UINTN                   MapSize  = 0;
	UINTN                   MapKey   = 0;
	UINTN                   DescSize = 0;
	UINT32                  DescVersion = 0;
	EFI_MEMORY_DESCRIPTOR   *Map     = NULL;
	UINT64                  Used     = 0;
	UINT64                  ByType[16];

	SetMem (ByType, sizeof (ByType), 0);
	*UsedType    = 0;
	*LowestUsed  = MAX_UINT64;
	*FreeAbove   = 0;

	gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSize, &DescVersion);
	MapSize += 2 * DescSize + sizeof (EFI_MEMORY_DESCRIPTOR);
	Map = AllocatePool (MapSize);
	if (Map == NULL) {
		return MAX_UINT64;
	}
	if (EFI_ERROR (gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize,
					  &DescVersion))) {
		FreePool (Map);
		return MAX_UINT64;
	}

	for (UINTN Offset = 0; Offset < MapSize; Offset += DescSize) {
		EFI_MEMORY_DESCRIPTOR *Desc;
		UINT64                Start, End, From, To;

		Desc  = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
		Start = Desc->PhysicalStart;
		End   = Start + EFI_PAGES_TO_SIZE (Desc->NumberOfPages);

		/* Conventional memory above the window is the room left over. */
		if (Start >= Addr + Size && Desc->Type == EfiConventionalMemory) {
			*FreeAbove += End - Start;
			continue;
		}
		if (Desc->Type == EfiConventionalMemory) {
			continue;
		}
		From = Start > Addr ? Start : Addr;
		To   = End < Addr + Size ? End : Addr + Size;
		if (To <= From) {
			continue;
		}
		Used += To - From;
		if (From < *LowestUsed) {
			*LowestUsed = From;
		}
		if (Desc->Type < ARRAY_SIZE (ByType)) {
			ByType[Desc->Type] += To - From;
		}
	}
	FreePool (Map);

	for (UINTN Type = 1; Type < ARRAY_SIZE (ByType); Type++) {
		if (ByType[Type] > ByType[*UsedType]) {
			*UsedType = (UINT32)Type;
		}
	}
	return Used;
}

static BOOLEAN  mWindowHeld = FALSE;
static UINT64  mWindowAddr;
static UINT64  mWindowSize;

/*
 * Give a kernel window back. A hand-off that fails after the window was
 * claimed (or a kernel that panics and returns to nothing) must not leave
 * the pages marked as taken, or the next attempt would find the window
 * "in use" by the attempt before. Never called once the kernel has been
 * entered: the firmware is gone by then.
 */
static VOID
bm_uefi_window_release (
  VOID
  )
{
	if (mWindowHeld) {
		EFI_PHYSICAL_ADDRESS Address = (EFI_PHYSICAL_ADDRESS)mWindowAddr;

		gBS->FreePages (Address,
				(UINTN)((mWindowSize + EFI_PAGE_SIZE - 1) / EFI_PAGE_SIZE));
		mWindowHeld = FALSE;
	}
}

static int
bm_uefi_alloc_at (
  IN VOID    *Ctx,
  IN uint64_t Addr,
  IN uint64_t Size
  )
{
	EFI_STATUS            Status;
	EFI_PHYSICAL_ADDRESS  Address = (EFI_PHYSICAL_ADDRESS)Addr;
	UINTN                 Pages;
	CHAR8                 Line[160];
	UINT32                UsedType;
	UINT64                LowestUsed, FreeAbove, Used;

	(void)Ctx;
	Pages = (Size + EFI_PAGE_SIZE - 1) / EFI_PAGE_SIZE;
	bm_uefi_window_release ();
	Status = gBS->AllocatePages (AllocateAddress, EfiLoaderData, Pages, &Address);
	Used = bm_uefi_window_use (Addr, Size, &UsedType, &LowestUsed, &FreeAbove);
	if (EFI_ERROR (Status)) {
		/* Name the reason: the window is taken unless every page of it is
		 * free, and the firmware allocates downwards from the top of RAM. */
		if (Used == MAX_UINT64) {
			AsciiSPrint (Line, sizeof (Line),
				     "window 0x%lx + 0x%lx refused (%r); no memory map",
				     Addr, Size, Status);
		} else {
			AsciiSPrint (Line, sizeof (Line),
				     "window 0x%lx + 0x%lx refused (%r): %u MiB in use from 0x%lx, mostly %a",
				     Addr, Size, Status, (UINT32)(Used >> 20), LowestUsed,
				     UsedType < ARRAY_SIZE (mMemoryTypeNames) ?
				     mMemoryTypeNames[UsedType] : "type");
		}
		bm_uefi_note (Line);
		DEBUG ((DEBUG_ERROR, "BootMgr: %a\n", Line));
		return 0;
	}
	AsciiSPrint (Line, sizeof (Line),
		     "window 0x%lx + 0x%lx allocated; %u MiB free above it",
		     Addr, Size, Used == MAX_UINT64 ? 0 : (UINT32)(FreeAbove >> 20));
	bm_uefi_note (Line);
	mWindowHeld = TRUE;
	mWindowAddr = Addr;
	mWindowSize = Size;

	/*
	 * Make sure this is real, mapped RAM. The allocator only keeps books;
	 * it never touches the pages, and before the kernel nothing on this
	 * phone had ever used the upper bank. The note above is written first
	 * so that a fault here shows in the log as "allocated" without "ok".
	 */
	{
		volatile UINT64  *First = (volatile UINT64 *)(UINTN)Addr;
		volatile UINT64  *Last =
			(volatile UINT64 *)(UINTN)(Addr + Size - EFI_PAGE_SIZE);
		const UINT64     Pattern = 0x53574545544E5577ULL;   /* "SWEETNUw" */
		UINT64           SaveFirst = *First;
		UINT64           SaveLast  = *Last;

		*First = Pattern ^ Addr;
		*Last  = Pattern ^ (Addr + Size);
		MemoryFence ();
		if (*First != (Pattern ^ Addr) || *Last != (Pattern ^ (Addr + Size))) {
			*First = SaveFirst;
			*Last  = SaveLast;
			AsciiSPrint (Line, sizeof (Line), "window RAM check FAILED at 0x%lx", Addr);
			bm_uefi_note (Line);
			bm_uefi_window_release ();
			return 0;
		}
		*First = SaveFirst;
		*Last  = SaveLast;
	}
	bm_uefi_note ("window RAM check ok");
	return 1;
}

static void
bm_uefi_copy (
  IN VOID         *Ctx,
  IN void         *Dst,
  IN CONST void   *Src,
  IN uint64_t      N
  )
{
	(void)Ctx;
	CopyMem (Dst, Src, (UINTN)N);
}

/*
 * Memory for a kernel the firmware chooses itself. The Android entry used
 * to ask for fixed addresses (0x08000000, 0x09000000) that are not RAM on
 * this phone -- its DRAM starts at 0x80000000 -- so the request could never
 * succeed. Now the firmware hands out pages from wherever it has them, and
 * the kernel's alignment is made inside what it gave us.
 */
static int
bm_uefi_alloc_aligned (
  IN VOID      *Ctx,
  IN uint64_t  Size,
  IN uint64_t  Align,
  OUT uint64_t *Addr
  )
{
	EFI_STATUS           Status;
	EFI_PHYSICAL_ADDRESS Address = 0;
	UINTN                Pages;

	(void)Ctx;
	if (Align == 0) {
		Align = EFI_PAGE_SIZE;
	}
	Pages = (UINTN)((Size + Align - 1 + EFI_PAGE_SIZE - 1) / EFI_PAGE_SIZE);
	Status = gBS->AllocatePages (AllocateAnyPages, EfiLoaderData, Pages, &Address);
	if (EFI_ERROR (Status)) {
		return 0;
	}
	*Addr = ((uint64_t)Address + Align - 1) & ~(Align - 1);
	return 1;
}

static void
bm_uefi_zero (
  IN VOID    *Ctx,
  IN void    *Dst,
  IN uint64_t N
  )
{
	(void)Ctx;
	SetMem (Dst, (UINTN)N, 0);
}

static void
bm_uefi_flush (
  IN VOID     *Ctx,
  IN uint64_t Addr,
  IN uint64_t Size
  )
{
	(void)Ctx;
	BmFlush (Addr, Size);
}

/*
 * End the firmware and jump. The first argument is the boot_args (for XNU)
 * or the device tree (for Linux); both go in x0, the entry in x1.
 */
static void
bm_uefi_jump_to (
  IN uint64_t FirstArg,
  IN uint64_t Entry,
  IN uint64_t FlushBase,
  IN uint64_t FlushSize
  )
{
	UINTN   MapSize = 0;
	UINTN   MapKey = 0;
	UINTN   DescSize = 0;
	UINT32  DescVersion = 0;
	VOID   *Map = NULL;
	BOOLEAN FirmwareStopped = FALSE;
	UINT64  El = 0, HcrEl2 = 0, CnthctlEl2 = 0, Sctlr = 0;
	CHAR8   Line[160];

	/* The privilege level the kernel is entered at, written before
	 * anything else: a kernel that faults on a register it may not
	 * touch at that level is otherwise a guess. Anything but 1 or 2 is
	 * not a level and is reported as such, never as a level. */
	BmElState (&El, &HcrEl2, &CnthctlEl2, &Sctlr);
	if (El != 1 && El != 2) {
		AsciiSPrint (Line, sizeof (Line),
			"hand-off: the exception level could not be read (0x%lx)", El);
	} else if (El == 2) {
		AsciiSPrint (Line, sizeof (Line),
			"hand-off at EL2: HCR_EL2 0x%lx CNTHCTL_EL2 0x%lx SCTLR_EL2 0x%lx",
			HcrEl2, CnthctlEl2, Sctlr);
	} else {
		AsciiSPrint (Line, sizeof (Line),
			"hand-off at EL%x: SCTLR 0x%lx (MMU %a)",
			(UINTN)El, Sctlr, (Sctlr & 1) ? "on" : "off");
	}
	bm_uefi_note (Line);

	/* End the firmware: from here on only the kernel runs. Getting the
	 * memory map and leaving may need a second try -- that is the
	 * documented protocol -- but once ExitBootServices has succeeded no
	 * boot service may be called again, not even FreePool on the map. */
	for (UINTN Attempt = 0; Attempt < 3 && !FirmwareStopped; Attempt++) {
		if (Map != NULL) {
			FreePool (Map);
			Map = NULL;
		}
		MapSize = 0;
		gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSize, &DescVersion);
		MapSize += 2 * DescSize + sizeof (EFI_MEMORY_DESCRIPTOR);
		Map = AllocatePool (MapSize);
		if (Map == NULL) {
			break;
		}
		if (EFI_ERROR (gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize,
						  &DescVersion))) {
			continue;
		}
		FirmwareStopped = !EFI_ERROR (gBS->ExitBootServices (gImageHandle, MapKey));
	}
	(void)Map;

	BmEnter (FirstArg, Entry, FlushBase, FlushSize);
	/* Not reached. */
	for (;;) {
		CpuDeadLoop ();
	}
}

static void
bm_uefi_jump (
  IN VOID     *Ctx,
  IN uint64_t EntryPa,
  IN uint64_t BootArgsPa
  )
{
	(void)Ctx;
	bm_uefi_jump_to (BootArgsPa, EntryPa, 0, 0);
}

/* The Linux boot protocol: x0 = the device tree, the rest zero. */
static void
bm_uefi_jump_linux (
  IN VOID     *Ctx,
  IN uint64_t EntryPa,
  IN uint64_t DtbPa
  )
{
	(void)Ctx;
	bm_uefi_jump_to (DtbPa, EntryPa, 0, 0);
}

static void
bm_uefi_log (
  IN VOID        *Ctx,
  IN CONST CHAR8 *Msg
  )
{
	(void)Ctx;
	DEBUG ((DEBUG_INFO, "BootMgr: %a\n", Msg));
	/* The hand-off's own steps, on the panel's console and in the
	 * persistent log: they are the last thing written before the kernel
	 * takes over, and so the first thing to read when it does not. */
	Print (L"BootMgr: %a\r\n", Msg);
	BmEspLogWrite (Msg, AsciiStrLen (Msg));
	BmEspLogWrite ("\n", 1);
	BmEspLogFlush ();
}

CONST bm_ops bm_uefi_ops = {
	bm_uefi_alloc_at,
	bm_uefi_copy,
	bm_uefi_zero,
	bm_uefi_flush,
	bm_uefi_jump,
	bm_uefi_log,
};

/* The same primitives, but the hand-off follows the Linux boot protocol:
 * x0 is the device tree rather than the boot_args. */
CONST bm_android_ops bm_uefi_android_ops = {
	bm_uefi_alloc_aligned,
	bm_uefi_copy,
	bm_uefi_zero,
	bm_uefi_flush,
	bm_uefi_jump_linux,
	bm_uefi_log,
};

/* ------------------------------------------------------------------ */
/* the log on the volume                                                */
/* ------------------------------------------------------------------ */

void
bm_uefi_log_line (
  IN BmVolume    *Vol,
  IN CONST CHAR8 *Fmt,
  ...
  )
{
	CHAR8  Line[256];
	VA_LIST Args;
	int    Length;

	VA_START (Args, Fmt);
	AsciiVSPrint (Line, sizeof (Line), Fmt, Args);
	VA_END (Args);
	Length = (int)AsciiStrLen ((CONST CHAR8 *)Line);
	if (Length < 0) {
		return;
	}
	if (Length >= (int)sizeof (Line)) {
		Length = sizeof (Line) - 1;
	}
	Line[Length] = 0;

	DEBUG ((DEBUG_INFO, "BootMgr: %a\n", Line));
	Print (L"BootMgr: %a\r\n", Line);
	/* The volume is published read-only on purpose -- the boot manager never
	 * writes to the phone -- and asking the FAT driver to create a file on
	 * read-only media is exactly the kind of request that leaves it in a
	 * broken state. The console and the persistent log area in userdata
	 * carry the log instead. */
	BmEspLogWrite (Line, (UINTN)Length);
	BmEspLogWrite ("\n", 1);
	BmEspLogFlush ();
	(void)Vol;
}
