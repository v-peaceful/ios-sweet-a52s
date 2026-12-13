/*
 * BmEspLib.c — see BmEspLib.h.
 */
#include "BmEspLib.h"

#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

EFI_GUID gBmEspSliceGuid = BM_ESP_GUID;

#define BM_ESP_SIGNATURE    SIGNATURE_32 ('B', 'M', 'E', 'S')

/* Samsung stores the GPT partition names in UPPERCASE ("USERDATA", "BOOT", ...),
 * so the name match must be case-insensitive. */
STATIC
BOOLEAN
bm_name_is_userdata (
  IN CONST CHAR16 *Name
  )
{
	CONST CHAR16 *Want = L"userdata";

	for (UINTN Index = 0; ; Index++) {
		CHAR16 A = Name[Index];
		CHAR16 B = Want[Index];

		if (A >= L'A' && A <= L'Z') {
			A = (CHAR16)(A + 0x20);
		}
		if (B >= L'A' && B <= L'Z') {
			B = (CHAR16)(B + 0x20);
		}
		if (A != B) {
			return FALSE;
		}
		if (B == 0) {
			return TRUE;
		}
	}
}

/* ------------------------------------------------------------------ */
/* the log the diagnostic panel shows                                  */
/* ------------------------------------------------------------------ */

STATIC CHAR8 mLog[BM_ESP_LOG_LINES][BM_ESP_LOG_WIDTH];
STATIC UINTN mLogCount;

STATIC
VOID
bm_log (
  IN CONST CHAR8 *Format,
  ...
  )
{
	VA_LIST Marker;

	if (mLogCount == BM_ESP_LOG_LINES) {
		CopyMem (mLog[0], mLog[1], (BM_ESP_LOG_LINES - 1) * BM_ESP_LOG_WIDTH);
		mLogCount--;
	}
	VA_START (Marker, Format);
	AsciiVSPrint (mLog[mLogCount], BM_ESP_LOG_WIDTH, Format, Marker);
	VA_END (Marker);
	/* The same line goes to the persistent log area in userdata, so a crash
	 * does not take the evidence with it. */
	BmEspLogWrite (mLog[mLogCount], AsciiStrLen (mLog[mLogCount]));
	BmEspLogWrite ("\n", 1);
	BmEspLogFlush ();
	mLogCount++;
}

UINTN
BmEspLogCount (
  VOID
  )
{
	return mLogCount;
}

CONST CHAR8 *
BmEspLogLine (
  IN UINTN Index
  )
{
	return (Index < mLogCount) ? mLog[Index] : NULL;
}

/* ------------------------------------------------------------------ */
/* the persistent log area in userdata                                 */
/* ------------------------------------------------------------------ */

STATIC EFI_BLOCK_IO_PROTOCOL *mLogParent;
STATIC UINT64                 mLogBlockSize;
STATIC UINT8                  mLogBlock[4096];
STATIC UINTN                  mLogFill;
STATIC UINT64                 mLogBlocks;	/* whole blocks written so far */

STATIC
VOID
bm_logarea_flush_block (
  VOID
  )
{
	EFI_LBA Lba;

	if (mLogParent == NULL || mLogFill == 0) {
		return;
	}
	if (mLogParent->Media->ReadOnly) {
		mLogFill = 0;
		return;
	}
	ZeroMem (mLogBlock + mLogFill, sizeof (mLogBlock) - mLogFill);
	Lba = (EFI_LBA)(BM_ESP_LOGAREA_OFFSET / mLogBlockSize) + mLogBlocks;
	mLogParent->WriteBlocks (mLogParent, mLogParent->Media->MediaId, Lba,
				 sizeof (mLogBlock), mLogBlock);
	mLogBlocks++;
	if ((mLogBlocks + 1) * sizeof (mLogBlock) > BM_ESP_LOGAREA_SIZE) {
		mLogBlocks = 0;		/* ring */
	}
	mLogFill = 0;
}

EFI_STATUS
BmEspLogWrite (
  IN CONST VOID *Data,
  IN UINTN       Length
  )
{
	CONST UINT8 *Bytes = Data;

	if (mLogParent == NULL || mLogBlockSize == 0 ||
	    (BM_ESP_LOGAREA_OFFSET % mLogBlockSize) != 0) {
		return EFI_NOT_READY;
	}
	while (Length > 0) {
		UINTN Space = sizeof (mLogBlock) - mLogFill;
		UINTN Chunk = (Length < Space) ? Length : Space;

		CopyMem (mLogBlock + mLogFill, Bytes, Chunk);
		mLogFill += Chunk;
		Bytes += Chunk;
		Length -= Chunk;
		if (mLogFill == sizeof (mLogBlock)) {
			bm_logarea_flush_block ();
		}
	}
	return EFI_SUCCESS;
}

VOID
BmEspLogFlush (
  VOID
  )
{
	bm_logarea_flush_block ();
}

/*
 * Attach the persistent log to the userdata partition and continue after
 * whatever an earlier boot -- or the other image, since the driver and the
 * application each have their own copy of this library -- already wrote.
 */
STATIC
VOID
bm_logarea_attach (
  IN EFI_BLOCK_IO_PROTOCOL *Parent
  )
{
	UINT8   Buffer[4096];
	UINT64  Blocks = BM_ESP_LOGAREA_SIZE / sizeof (Buffer);
	UINT64  Index;
	BOOLEAN SawData = FALSE;

	mLogParent = Parent;
	mLogBlockSize = Parent->Media->BlockSize;
	mLogFill = 0;
	mLogBlocks = 0;

	if ((BM_ESP_LOGAREA_OFFSET % mLogBlockSize) != 0) {
		mLogParent = NULL;
		return;
	}

	for (Index = 0; Index < Blocks; Index++) {
		if (EFI_ERROR (Parent->ReadBlocks (Parent, Parent->Media->MediaId,
						   (EFI_LBA)(BM_ESP_LOGAREA_OFFSET /
							     mLogBlockSize) + Index,
						   sizeof (Buffer), Buffer))) {
			break;
		}
		if (IsZeroBuffer (Buffer, sizeof (Buffer))) {
			if (SawData) {
				break;		/* the tail of the log */
			}
			continue;		/* still in the leading hole */
		}
		SawData = TRUE;
		mLogBlocks = Index + 1;
	}
	if (mLogBlocks >= Blocks) {
		mLogBlocks = 0;			/* the area is full: start over */
	}
}

/*
 * Find the userdata partition and attach the persistent log to it. Idempotent,
 * and safe to call before anything else: the log has to work even when a slice
 * is already published (the usual case for the application, whose own copy of
 * this library would otherwise never attach).
 */
VOID
BmEspLogAttach (
  VOID
  )
{
	EFI_STATUS                   Status;
	EFI_HANDLE                  *Handles = NULL;
	UINTN                        Count = 0;
	EFI_PARTITION_INFO_PROTOCOL *Partition;
	EFI_BLOCK_IO_PROTOCOL       *BlockIo;

	if (mLogParent != NULL) {
		return;
	}

	Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPartitionInfoProtocolGuid,
					  NULL, &Count, &Handles);
	if (EFI_ERROR (Status)) {
		return;
	}
	for (UINTN Index = 0; Index < Count; Index++) {
		Status = gBS->HandleProtocol (Handles[Index],
					      &gEfiPartitionInfoProtocolGuid,
					      (VOID **)&Partition);
		if (EFI_ERROR (Status) || Partition->Type != PARTITION_TYPE_GPT) {
			continue;
		}
		if (!bm_name_is_userdata (Partition->Info.Gpt.PartitionName)) {
			continue;
		}
		Status = gBS->HandleProtocol (Handles[Index],
					      &gEfiBlockIoProtocolGuid,
					      (VOID **)&BlockIo);
		if (EFI_ERROR (Status)) {
			continue;
		}
		bm_logarea_attach (BlockIo);
		if (mLogParent != NULL) {
			CHAR8 Marker[64];

			AsciiSPrint (Marker, sizeof (Marker),
				     "=== log attached (blk %lu, tail %lu) ===",
				     mLogBlockSize, mLogBlocks);
			BmEspLogWrite (Marker, AsciiStrLen (Marker));
			BmEspLogWrite ("\n", 1);
			BmEspLogFlush ();
		}
		break;
	}
	FreePool (Handles);
}

/* ------------------------------------------------------------------ */
/* the slice                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
	UINT32                    Signature;
	EFI_BLOCK_IO_PROTOCOL     BlockIo;
	EFI_BLOCK_IO_MEDIA        Media;
	EFI_BLOCK_IO_PROTOCOL    *Parent;
	UINT64                    ParentBlockSize;	/* what the parent reports */
	UINT64                    Unit;		/* bytes per parent LBA, as probed */
	EFI_LBA                   BaseLba;		/* the parent LBA of BaseByte */
	UINT64                    BaseByte;		/* byte offset of the FAT volume */
	EFI_HANDLE                Handle;
	EFI_DEVICE_PATH_PROTOCOL *DevicePath;
} BM_ESP_SLICE;

/* Per image: the driver and the application each have their own copy. */
STATIC BM_ESP_SLICE *mSlice;

CONST CHAR8 *
BmEspStatusName (
  IN BmEspStatus Status
  )
{
	switch (Status) {
	case BmEspOk:               return "ok";
	case BmEspAlreadyPublished: return "already-published";
	case BmEspNoPartitions:     return "no-partitions";
	case BmEspNoUserdata:       return "no-userdata";
	case BmEspNoBlockIo:        return "no-blockio";
	case BmEspReadFailed:       return "read-failed";
	case BmEspNoMagic:          return "no-magic";
	case BmEspBadHeader:        return "bad-header";
	case BmEspFatReadFailed:    return "fat-read-failed";
	case BmEspNotSweetFat:      return "not-sweet-fat";
	case BmEspPublishFailed:    return "publish-failed";
	}
	return "?";
}

/* ------------------------------------------------------------------ */
/* the slice's block I/O                                               */
/* ------------------------------------------------------------------ */

STATIC
EFI_STATUS
EFIAPI
SliceReset (
  IN EFI_BLOCK_IO_PROTOCOL *This,
  IN BOOLEAN                ExtendedVerification
  )
{
	(void)This;
	(void)ExtendedVerification;
	return EFI_SUCCESS;
}

/*
 * The slice pretends to have 512-byte sectors and the parent's LBA unit is
 * whatever the probe found, so a request is translated through the linear
 * mapping the probe established: BaseByte (in partition bytes) <-> BaseLba.
 * Reads are aligned to the block size the parent reports, because the driver
 * may require that.
 */
STATIC
EFI_STATUS
EFIAPI
SliceRead (
  IN  EFI_BLOCK_IO_PROTOCOL *This,
  IN  UINT32                MediaId,
  IN  EFI_LBA               Lba,
  IN  UINTN                 BufferSize,
  OUT VOID                  *Buffer
  )
{
	BM_ESP_SLICE *Slice;
	UINT64        ByteOffset;
	UINT64        Aligned;
	UINTN         Skip;
	UINTN         ReadBytes;
	EFI_LBA       ParentLba;
	UINT8        *Tmp;
	EFI_STATUS    Status;

	Slice = CR (This, BM_ESP_SLICE, BlockIo, BM_ESP_SIGNATURE);
	if (MediaId != Slice->Media.MediaId) {
		return EFI_MEDIA_CHANGED;
	}
	if (BufferSize == 0) {
		return EFI_SUCCESS;
	}
	if (Buffer == NULL) {
		return EFI_INVALID_PARAMETER;
	}
	if ((BufferSize % Slice->Media.BlockSize) != 0) {
		return EFI_BAD_BUFFER_SIZE;
	}
	{
		UINTN Blocks = BufferSize / Slice->Media.BlockSize;

		if (Lba > Slice->Media.LastBlock ||
		    Blocks > Slice->Media.LastBlock - Lba + 1) {
			return EFI_INVALID_PARAMETER;
		}
	}

	ByteOffset = Slice->BaseByte + (UINT64)Lba * Slice->Media.BlockSize;
	Aligned = (ByteOffset / Slice->ParentBlockSize) * Slice->ParentBlockSize;
	if (Aligned < Slice->BaseByte) {
		Aligned = Slice->BaseByte;
	}
	Skip = (UINTN)(ByteOffset - Aligned);
	ReadBytes = (UINTN)((((Skip + BufferSize) + Slice->ParentBlockSize - 1) /
			     Slice->ParentBlockSize) * Slice->ParentBlockSize);
	ParentLba = Slice->BaseLba +
		    (EFI_LBA)((Aligned - Slice->BaseByte) / Slice->Unit);

	Tmp = AllocatePool (ReadBytes);
	if (Tmp == NULL) {
		return EFI_OUT_OF_RESOURCES;
	}
	Status = Slice->Parent->ReadBlocks (Slice->Parent,
					    Slice->Parent->Media->MediaId,
					    ParentLba, ReadBytes, Tmp);
	if (!EFI_ERROR (Status)) {
		CopyMem (Buffer, Tmp + Skip, BufferSize);
	}
	FreePool (Tmp);
	return Status;
}

STATIC
EFI_STATUS
EFIAPI
SliceWrite (
  IN EFI_BLOCK_IO_PROTOCOL *This,
  IN UINT32                MediaId,
  IN EFI_LBA               Lba,
  IN UINTN                 BufferSize,
  IN VOID                  *Buffer
  )
{
	(void)This;
	(void)MediaId;
	(void)Lba;
	(void)BufferSize;
	(void)Buffer;
	return EFI_WRITE_PROTECTED;
}

STATIC
EFI_STATUS
EFIAPI
SliceFlush (
  IN EFI_BLOCK_IO_PROTOCOL *This
  )
{
	(void)This;
	return EFI_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* finding an already published slice                                  */
/* ------------------------------------------------------------------ */

BOOLEAN
BmEspFindSlice (
  VOID
  )
{
	EFI_STATUS               Status;
	EFI_HANDLE              *Handles = NULL;
	UINTN                    Count = 0;
	BOOLEAN                  Found = FALSE;

	Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid,
					  NULL, &Count, &Handles);
	if (EFI_ERROR (Status)) {
		return FALSE;
	}

	for (UINTN Index = 0; Index < Count && !Found; Index++) {
		EFI_DEVICE_PATH_PROTOCOL *Path = NULL;

		Status = gBS->HandleProtocol (Handles[Index],
					      &gEfiDevicePathProtocolGuid,
					      (VOID **)&Path);
		if (EFI_ERROR (Status) || Path == NULL) {
			continue;
		}
		for (EFI_DEVICE_PATH_PROTOCOL *Node = Path;
		     !IsDevicePathEnd (Node);
		     Node = NextDevicePathNode (Node)) {
			if (Node->Type != MEDIA_DEVICE_PATH ||
			    Node->SubType != MEDIA_VENDOR_DP) {
				continue;
			}
			if (CompareGuid (&((VENDOR_DEVICE_PATH *)Node)->Guid,
					 &gBmEspSliceGuid)) {
				Found = TRUE;
				break;
			}
		}
	}

	FreePool (Handles);
	return Found;
}

/* ------------------------------------------------------------------ */
/* probing for the FAT boot sector                                     */
/* ------------------------------------------------------------------ */

STATIC
BOOLEAN
bm_is_sweet_fat (
  IN CONST UINT8 *Sector
  )
{
	return Sector[510] == 0x55 && Sector[511] == 0xAA &&
	       CompareMem (Sector + 71, BM_ESP_LABEL, 11) == 0 &&
	       CompareMem (Sector + 82, "FAT32   ", 8) == 0;
}

typedef struct {
	EFI_STATUS Status;
	BOOLEAN    Valid;	/* a SWEETESP FAT32 boot sector at offset 0 */
	BOOLEAN    Shifted;	/* one at another offset inside the buffer */
	INTN       FoundAt;
	UINT16     Sig;
	CHAR8      Label[12];
	UINT8      First8[8];
} BM_PROBE;

STATIC
VOID
bm_probe (
  IN  EFI_BLOCK_IO_PROTOCOL *Parent,
  IN  EFI_LBA                Lba,
  OUT BM_PROBE              *Out
  )
{
	UINT8 *Buf;

	ZeroMem (Out, sizeof (*Out));
	Out->FoundAt = -1;

	Buf = AllocateZeroPool (BM_ESP_HEADER_SIZE);
	if (Buf == NULL) {
		Out->Status = EFI_OUT_OF_RESOURCES;
		return;
	}
	Out->Status = Parent->ReadBlocks (Parent, Parent->Media->MediaId, Lba,
					  BM_ESP_HEADER_SIZE, Buf);
	if (EFI_ERROR (Out->Status)) {
		FreePool (Buf);
		return;
	}

	Out->Sig = (UINT16)((Buf[510] << 8) | Buf[511]);
	CopyMem (Out->Label, Buf + 71, 11);
	Out->Label[11] = 0;
	CopyMem (Out->First8, Buf, 8);

	if (bm_is_sweet_fat (Buf)) {
		Out->Valid = TRUE;
		Out->FoundAt = 0;
		FreePool (Buf);
		return;
	}
	/* A driver that returns data at a shifted offset would still show the
	 * boot sector somewhere in the buffer: report where. */
	for (UINTN Offset = 1; Offset + 512 <= BM_ESP_HEADER_SIZE; Offset++) {
		if (bm_is_sweet_fat (Buf + Offset)) {
			Out->Shifted = TRUE;
			Out->FoundAt = (INTN)Offset;
			break;
		}
	}
	FreePool (Buf);
}

/* ------------------------------------------------------------------ */
/* publishing                                                          */
/* ------------------------------------------------------------------ */

STATIC
EFI_STATUS
bm_esp_publish (
  IN  EFI_HANDLE             PartitionHandle,
  IN  EFI_BLOCK_IO_PROTOCOL *Parent,
  IN  UINT64                 FatOffset,
  IN  UINT64                 FatSize,
  OUT BmEspStatus           *Why,
  OUT UINT64                *Detail
  )
{
	EFI_STATUS           Status;
	EFI_BLOCK_IO_MEDIA  *Media;
	EFI_BLOCK_IO_MEDIA   Copy;
	UINT8               *Header = NULL;
	UINT64               SectorSize;
	UINT64               FatBytes;
	UINT64               ParentBlockSize;
	UINT64               Units[8];
	UINTN                UnitCount = 0;
	UINT64               Unit = 0;
	EFI_LBA              BaseLba = 0;
	BOOLEAN              FatFound = FALSE;
	BM_PROBE             Probe;

	Media = Parent->Media;
	if (!Media->MediaPresent || !Media->LogicalPartition ||
	    Media->BlockSize == 0 ||
	    (Media->BlockSize % BM_ESP_SECTOR_SIZE) != 0) {
		*Why = BmEspNotSweetFat;
		*Detail = (UINT64)EFI_UNSUPPORTED;
		bm_log ("media not usable (present %d logical %d blk %d)",
			Media->MediaPresent, Media->LogicalPartition, Media->BlockSize);
		return EFI_UNSUPPORTED;
	}
	ParentBlockSize = Media->BlockSize;

	if (FatOffset % BM_ESP_SECTOR_SIZE != 0 ||
	    FatSize % BM_ESP_SECTOR_SIZE != 0 || FatSize == 0) {
		*Why = BmEspBadHeader;
		*Detail = FatOffset;
		bm_log ("bad header off %lx size %lx", FatOffset, FatSize);
		return EFI_VOLUME_CORRUPTED;
	}

	/*
	 * Find the FAT boot sector. The block size the parent reports is not
	 * necessarily its LBA unit (on this phone userdata reports 4096 while a
	 * read at "LBA 256" does not land at 0x100000), so every plausible unit
	 * is tried, then a window around the two most likely LBAs. Whatever
	 * answers with a SWEETESP FAT32 boot sector defines the mapping the
	 * slice uses; every probe is logged for the diagnostic panel.
	 */
	Units[UnitCount++] = ParentBlockSize;
	for (UINT64 Candidate = 512; Candidate <= 16384; Candidate *= 2) {
		if (Candidate != ParentBlockSize) {
			Units[UnitCount++] = Candidate;
		}
	}

	for (UINTN Index = 0; Index < UnitCount && !FatFound; Index++) {
		EFI_LBA Lba;

		if (FatOffset % Units[Index] != 0) {
			continue;
		}
		Lba = (EFI_LBA)(FatOffset / Units[Index]);
		bm_probe (Parent, Lba, &Probe);
		bm_log ("u%lu lba %lx %r sig %04x %02x%02x%02x%02x",
			Units[Index], (UINT64)Lba, Probe.Status, Probe.Sig,
			Probe.First8[0], Probe.First8[1], Probe.First8[2], Probe.First8[3]);
		if (Probe.Shifted) {
			bm_log ("  boot sector at +%d in that buffer", Probe.FoundAt);
		}
		if (Probe.Valid) {
			Unit = Units[Index];
			BaseLba = Lba;
			FatFound = TRUE;
		}
	}

	if (!FatFound) {
		UINT64 Bases[2];
		UINT64 BaseUnits[2];

		Bases[0] = FatOffset / BM_ESP_SECTOR_SIZE;
		BaseUnits[0] = BM_ESP_SECTOR_SIZE;
		Bases[1] = FatOffset / ParentBlockSize;
		BaseUnits[1] = ParentBlockSize;

		for (UINTN B = 0; B < 2 && !FatFound; B++) {
			for (INTN Delta = -24; Delta <= 24 && !FatFound; Delta++) {
				INT64 Lba = (INT64)Bases[B] + Delta;

				if (Lba < 0) {
					continue;
				}
				bm_probe (Parent, (EFI_LBA)Lba, &Probe);
				if (!Probe.Valid && !Probe.Shifted) {
					continue;
				}
				bm_log ("hit lba %lx u%lu %+d %a at %d",
					(UINT64)Lba, BaseUnits[B], Delta,
					Probe.Valid ? "strict" : "shifted", Probe.FoundAt);
				if (Probe.Valid) {
					Unit = BaseUnits[B];
					BaseLba = (EFI_LBA)Lba;
					FatFound = TRUE;
				}
			}
		}
	}

	if (!FatFound) {
		*Why = BmEspNotSweetFat;
		*Detail = 0;
		return EFI_VOLUME_CORRUPTED;
	}

	/* Read the boot sector once more through the mapping we settled on. */
	Header = AllocateZeroPool (BM_ESP_HEADER_SIZE);
	if (Header == NULL) {
		*Why = BmEspPublishFailed;
		*Detail = (UINT64)EFI_OUT_OF_RESOURCES;
		return EFI_OUT_OF_RESOURCES;
	}
	Status = Parent->ReadBlocks (Parent, Media->MediaId, BaseLba,
				     BM_ESP_HEADER_SIZE, Header);
	if (EFI_ERROR (Status)) {
		*Why = BmEspFatReadFailed;
		*Detail = (UINT64)Status;
		bm_log ("boot sector re-read %r", Status);
		FreePool (Header);
		return Status;
	}

	/* The BPB is little-endian: bytes 11..12 are the bytes per sector
	 * (0x0200 = 512) and bytes 32..35 the 32-bit total sector count. */
	SectorSize = (UINT16)((Header[12] << 8) | Header[11]);
	FatBytes = (UINT64)(Header[32] | (Header[33] << 8) | (Header[34] << 16) |
			     ((UINT32)Header[35] << 24)) * SectorSize;
	FreePool (Header);
	if (SectorSize != BM_ESP_SECTOR_SIZE || FatBytes == 0) {
		*Why = BmEspNotSweetFat;
		*Detail = SectorSize;
		bm_log ("boot sector sector size %lu, %lu bytes", SectorSize, FatBytes);
		return EFI_VOLUME_CORRUPTED;
	}

	mSlice = AllocateZeroPool (sizeof (*mSlice));
	if (mSlice == NULL) {
		*Why = BmEspPublishFailed;
		*Detail = (UINT64)EFI_OUT_OF_RESOURCES;
		return EFI_OUT_OF_RESOURCES;
	}

	mSlice->Signature = BM_ESP_SIGNATURE;
	mSlice->Parent = Parent;
	mSlice->ParentBlockSize = ParentBlockSize;
	mSlice->Unit = Unit;
	mSlice->BaseLba = BaseLba;
	mSlice->BaseByte = FatOffset;
	CopyMem (&Copy, Media, sizeof (Copy));
	/* Present the slice as a logical partition with the FAT volume's own
	 * 512-byte sectors: some prebuilt FAT drivers only mount media with
	 * LogicalPartition set, and whole-disk handles (FALSE) are left to
	 * PartitionDxe, which must not rescan our slice. */
	Copy.LogicalPartition = TRUE;
	Copy.ReadOnly = TRUE;
	Copy.BlockSize = BM_ESP_SECTOR_SIZE;
	Copy.LastBlock = (EFI_LBA)(FatBytes / BM_ESP_SECTOR_SIZE - 1);
	CopyMem (&mSlice->Media, &Copy, sizeof (Copy));

	mSlice->BlockIo.Revision = EFI_BLOCK_IO_PROTOCOL_REVISION;
	mSlice->BlockIo.Media = &mSlice->Media;
	mSlice->BlockIo.Reset = SliceReset;
	mSlice->BlockIo.ReadBlocks = SliceRead;
	mSlice->BlockIo.WriteBlocks = SliceWrite;
	mSlice->BlockIo.FlushBlocks = SliceFlush;

	{
		EFI_DEVICE_PATH_PROTOCOL *Path;
		VENDOR_DEVICE_PATH        Node;

		ZeroMem (&Node, sizeof (Node));
		Node.Header.Type = MEDIA_DEVICE_PATH;
		Node.Header.SubType = MEDIA_VENDOR_DP;
		SetDevicePathNodeLength (&Node.Header, sizeof (Node));
		CopyGuid (&Node.Guid, &gBmEspSliceGuid);

		Path = AppendDevicePathNode (DevicePathFromHandle (PartitionHandle),
					     &Node.Header);
		if (Path == NULL) {
			FreePool (mSlice);
			mSlice = NULL;
			*Why = BmEspPublishFailed;
			*Detail = (UINT64)EFI_OUT_OF_RESOURCES;
			return EFI_OUT_OF_RESOURCES;
		}
		mSlice->DevicePath = Path;
	}

	Status = gBS->InstallMultipleProtocolInterfaces (
			&mSlice->Handle,
			&gEfiDevicePathProtocolGuid, mSlice->DevicePath,
			&gEfiBlockIoProtocolGuid, &mSlice->BlockIo,
			NULL);
	if (EFI_ERROR (Status)) {
		FreePool (mSlice->DevicePath);
		FreePool (mSlice);
		mSlice = NULL;
		*Why = BmEspPublishFailed;
		*Detail = (UINT64)Status;
		bm_log ("install protocols %r", Status);
		return Status;
	}

	*Why = BmEspOk;
	*Detail = FatBytes;
	bm_log ("published %lu bytes, unit %lu base lba %lx",
		FatBytes, Unit, (UINT64)BaseLba);
	return EFI_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* the scan                                                            */
/* ------------------------------------------------------------------ */

EFI_STATUS
BmEspScan (
  OUT BmEspStatus *Why,
  OUT UINT64      *Detail
  )
{
	EFI_STATUS                   Status;
	EFI_HANDLE                  *Handles = NULL;
	UINTN                        Count = 0;
	EFI_PARTITION_INFO_PROTOCOL *Partition;
	EFI_BLOCK_IO_PROTOCOL       *BlockIo;
	UINT8                       *Header = NULL;

	*Why = BmEspNoPartitions;
	*Detail = 0;
	mLogCount = 0;

	/* The log has to work even when the scan stops right away because the
	 * other image already published the slice. */
	BmEspLogAttach ();

	if (mSlice != NULL || BmEspFindSlice ()) {
		*Why = BmEspAlreadyPublished;
		bm_log ("a slice is already installed");
		return EFI_ALREADY_STARTED;
	}

	Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPartitionInfoProtocolGuid,
					  NULL, &Count, &Handles);
	if (EFI_ERROR (Status)) {
		bm_log ("no PartitionInfo handles (%r)", Status);
		return Status;
	}
	bm_log ("scan %d partitions", Count);

	for (UINTN Index = 0; Index < Count; Index++) {
		UINT32 Version;
		UINT64 Offset = 0, Size = 0;

		Status = gBS->HandleProtocol (Handles[Index],
					      &gEfiPartitionInfoProtocolGuid,
					      (VOID **)&Partition);
		if (EFI_ERROR (Status) || Partition->Type != PARTITION_TYPE_GPT) {
			continue;
		}
		if (!bm_name_is_userdata (Partition->Info.Gpt.PartitionName)) {
			continue;
		}

		*Why = BmEspNoBlockIo;
		Status = gBS->HandleProtocol (Handles[Index],
					      &gEfiBlockIoProtocolGuid,
					      (VOID **)&BlockIo);
		if (EFI_ERROR (Status)) {
			*Detail = (UINT64)Status;
			bm_log ("userdata has no BlockIo (%r)", Status);
			continue;
		}
		bm_log ("userdata lba %lx..%lx blk %d %a",
			Partition->Info.Gpt.StartingLBA, Partition->Info.Gpt.EndingLBA,
			BlockIo->Media->BlockSize,
			BlockIo->Media->LogicalPartition ? "logical" : "whole");

		Header = AllocateZeroPool (BM_ESP_HEADER_SIZE);
		if (Header == NULL) {
			*Why = BmEspReadFailed;
			*Detail = (UINT64)EFI_OUT_OF_RESOURCES;
			break;
		}
		Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, 0,
					       BM_ESP_HEADER_SIZE, Header);
		if (EFI_ERROR (Status)) {
			*Why = BmEspReadFailed;
			*Detail = (UINT64)Status;
			bm_log ("lba0 read %r", Status);
			FreePool (Header);
			Header = NULL;
			continue;
		}
		bm_log ("lba0 ok %02x%02x%02x%02x%02x%02x%02x%02x",
			Header[0], Header[1], Header[2], Header[3],
			Header[4], Header[5], Header[6], Header[7]);
		if (CompareMem (Header, BM_ESP_MAGIC, 8) != 0) {
			*Why = BmEspNoMagic;
			*Detail = ((UINT64)Header[0] << 56) | ((UINT64)Header[1] << 48) |
				  ((UINT64)Header[2] << 40) | ((UINT64)Header[3] << 32) |
				  ((UINT64)Header[4] << 24) | ((UINT64)Header[5] << 16) |
				  ((UINT64)Header[6] << 8) | Header[7];
			FreePool (Header);
			Header = NULL;
			continue;
		}

		Version = (UINT32)Header[8] | ((UINT32)Header[9] << 8) |
			  ((UINT32)Header[10] << 16) | ((UINT32)Header[11] << 24);
		CopyMem (&Offset, Header + 16, 8);
		CopyMem (&Size, Header + 24, 8);
		FreePool (Header);
		Header = NULL;
		bm_log ("hdr v%u off %lx size %lx", Version, Offset, Size);

		if (Version != BM_ESP_VERSION || Size == 0) {
			*Why = BmEspBadHeader;
			*Detail = Version;
			continue;
		}

		Status = bm_esp_publish (Handles[Index], BlockIo, Offset, Size,
					 Why, Detail);
		if (!EFI_ERROR (Status)) {
			FreePool (Handles);
			return EFI_SUCCESS;
		}
		bm_log ("publish failed: %a", BmEspStatusName (*Why));
	}

	if (*Why == BmEspNoPartitions) {
		*Why = BmEspNoUserdata;
		bm_log ("no userdata partition");
	}
	FreePool (Handles);
	return EFI_NOT_FOUND;
}
