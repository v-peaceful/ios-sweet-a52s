/*
 * BmEspLib.h — find and publish the boot manager's FAT volume inside userdata.
 *
 * The volume lives in the `userdata` partition:
 *
 *   userdata + 0x000000  the SWEETESP header (4 KiB, then padding)
 *   userdata + 0x100000  the FAT32 volume itself (512-byte sectors)
 *
 *   offset  size  field
 *   0       8     magic "SWEETESP"
 *   8       4     version (1)
 *   12      4     reserved
 *   16      8     offset of the FAT volume, from the start of userdata
 *   24      8     size of the FAT volume, in bytes
 *
 * `userdata` is a plain GPT partition, so nothing in UEFI would mount a FAT
 * volume inside it. This library publishes the slice as a block device of its
 * own; the FAT driver then mounts it like any other volume. The slice is read
 * only: the boot manager never writes to the phone.
 *
 * The slice is presented with 512-byte sectors -- the FAT volume's own sector
 * size -- even though userdata has 4096-byte blocks, because the FAT driver
 * issues 512-byte reads and rejects (or mis-computes) anything else. The
 * parent's LBA unit is probed rather than trusted: the UFS driver on this phone
 * reports BlockSize 4096 while its LBAs are 512 bytes apart, so a read at "LBA
 * 256" lands at 0x20000 instead of 0x100000. The FAT boot sector is looked for
 * with both units and the one that shows a SWEETESP FAT32 boot sector wins.
 *
 * Both BootMgrEsp (the driver, which tries as soon as the storage protocols
 * appear) and BootMgrApp (which retries at ReadyToBoot time, when the driver
 * may have missed the partition) use this library.
 */
#ifndef BM_ESP_LIB_H
#define BM_ESP_LIB_H

#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/PartitionInfo.h>

#define BM_ESP_MAGIC        "SWEETESP"
#define BM_ESP_VERSION      1
#define BM_ESP_HEADER_SIZE  4096
#define BM_ESP_LABEL        "SWEETESP    "
#define BM_ESP_SECTOR_SIZE  512

/* The messages of the last scan, for the diagnostic panel: the UEFI console
 * scrolls away and a phone video cannot resolve it, the panel can. */
#define BM_ESP_LOG_LINES    14
#define BM_ESP_LOG_WIDTH    56

/*
 * The persistent log: a 1 MiB ring written straight to the userdata partition,
 * past the FAT volume, so it survives a crash and needs no file system. Read it
 * from recovery with `python plan/tools/a52s.py log` (a plain `dd` of
 * userdata + 0x20000000). It sits inside userdata, which this project already
 * treats as disposable (the iOS root goes there).
 */
#define BM_ESP_LOGAREA_OFFSET  0x20000000ULL
#define BM_ESP_LOGAREA_SIZE    (1024 * 1024)

#define BM_ESP_GUID \
  { 0x9a2f6c11, 0x4d3e, 0x4a55, { 0x9b, 0x31, 0x0c, 0x7e, 0x55, 0x11, 0xa2, 0x09 } }

extern EFI_GUID gBmEspSliceGuid;

/* Why the last scan did not publish a volume. */
typedef enum {
	BmEspOk = 0,
	BmEspAlreadyPublished,	/* a slice is already installed */
	BmEspNoPartitions,	/* no PartitionInfo handles at all */
	BmEspNoUserdata,	/* no GPT partition called userdata */
	BmEspNoBlockIo,		/* the userdata handle has no BlockIo */
	BmEspReadFailed,	/* reading LBA 0 of userdata failed */
	BmEspNoMagic,		/* LBA 0 does not start with "SWEETESP" */
	BmEspBadHeader,		/* version/offset/size out of range */
	BmEspFatReadFailed,	/* the FAT boot sector could not be read */
	BmEspNotSweetFat,	/* the boot sector is not a FAT32 SWEETESP one */
	BmEspPublishFailed	/* installing the slice's protocols failed */
} BmEspStatus;

/*
 * Scan every GPT partition for the header and publish the FAT slice.
 * Returns EFI_SUCCESS when this call published a slice, EFI_ALREADY_STARTED
 * when one already exists, otherwise the failure that stopped it. `Why` and
 * `Detail` (an EFI_STATUS, or the first eight bytes of LBA 0 for BmEspNoMagic)
 * describe the outcome for the diagnostic panel.
 */
EFI_STATUS
BmEspScan (
  OUT BmEspStatus *Why,
  OUT UINT64      *Detail
  );

/* TRUE when a slice published by any image is installed. */
BOOLEAN
BmEspFindSlice (
  VOID
  );

/* The messages of the last BmEspScan(), oldest first (a full buffer drops the
 * oldest line). BmEspLogLine returns NULL past the end. */
UINTN
BmEspLogCount (
  VOID
  );

CONST CHAR8 *
BmEspLogLine (
  IN UINTN Index
  );

/*
 * Append to the persistent log area in userdata. Silently does nothing until a
 * scan has found the userdata partition (the parent block device is not known
 * before that) and when the media is write protected. BmEspLogFlush writes the
 * partially filled block, so nothing is lost when the next step crashes.
 */
EFI_STATUS
BmEspLogWrite (
  IN CONST VOID *Data,
  IN UINTN       Length
  );

VOID
BmEspLogFlush (
  VOID
  );

/* Find the userdata partition and attach the persistent log to it. Idempotent;
 * call it as early as possible so the first steps of an image are recorded
 * (the application must call it itself: its own copy of this library would
 * otherwise only attach inside a scan that may never run). */
VOID
BmEspLogAttach (
  VOID
  );

/* A short ASCII name for the status, for the diagnostic panel. */
CONST CHAR8 *
BmEspStatusName (
  IN BmEspStatus Status
  );

#endif /* BM_ESP_LIB_H */
