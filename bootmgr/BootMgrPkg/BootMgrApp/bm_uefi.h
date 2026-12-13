/*
 * bm_uefi.h — the UEFI side of the boot manager.
 *
 * Everything the portable core needs from the platform lives here: reading
 * files from the boot manager's FAT volume, drawing on the panel, reading
 * keys, writing the log, and the operations the XNU hand-off uses.
 */
#ifndef BM_UEFI_H
#define BM_UEFI_H

#include <Uefi.h>

#include "bm_android.h"
#include "bm_config.h"
#include "bm_payload.h"

/* The largest file the boot manager will read from the volume: the stock boot
 * image is 96 MiB, everything else is far smaller. A size beyond this means the
 * driver returned garbage, and reading it would overflow the heap. */
#define BM_MAX_FILE_SIZE  (128 * 1024 * 1024)

/* The boot manager's own FAT volume: the one holding bootmgr/bootmgr.conf. */
typedef struct {
	EFI_HANDLE                      Handle;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *FileSystem;
	EFI_FILE_PROTOCOL               *Root;
} BmVolume;

/* Find the volume that holds bootmgr/bootmgr.conf. Returns EFI_SUCCESS and
 * fills `vol` when it is found. */
EFI_STATUS bm_uefi_find_volume(BmVolume *vol);

/* ASCII path -> the Unicode form the FAT driver wants (leading backslash,
 * backslash separators). */
void bm_uefi_path_to_unicode(const char *path, CHAR16 *unicode, UINTN size);

/* Read a whole file from the volume. The caller frees the buffer with
 * FreePool. */
EFI_STATUS bm_uefi_read_file(BmVolume *vol, const char *path, void **data,
			      UINTN *size);

/* Write a whole file to the volume (used for the log). */
EFI_STATUS bm_uefi_write_file(BmVolume *vol, const char *path,
			       const void *data, UINTN size);

/* List the names in a directory of the volume. */
EFI_STATUS bm_uefi_list_dir(BmVolume *vol, const char *dir,
			     CHAR8 (*names)[BM_NAME_MAX], UINTN max, UINTN *count);

/* The entry loader's reader (bm_config_read_fn): at most `len` bytes of a
 * small text file, or (size_t)-1 when it cannot be read. */
size_t bm_uefi_read_text(void *ctx, const char *path, char *buf, size_t len);

/* Read a boot image for the Android entry: only its header, kernel and
 * ramdisk, not the padding up to the partition size. */
EFI_STATUS bm_uefi_read_boot_image(BmVolume *vol, const char *path, void **data,
				   UINTN *size, CHAR8 *why, UINTN whylen);

/* The panel. Returns the framebuffer base and its size, or an error when the
 * graphics protocol is not there. */
EFI_STATUS bm_uefi_framebuffer(uint32_t **pixels, unsigned *width,
				unsigned *height, unsigned *stride);

/* Find the keyboard drivers (the firmware's button driver among them).
 * Call once before the menu is shown. */
VOID bm_uefi_init_keys(VOID);

/* How many keyboard drivers bm_uefi_init_keys found. */
UINTN bm_uefi_key_devices(VOID);
/* Handles with the extended keyboard protocol, how many of them were the
 * console's own, and how many key notifications the drivers accepted. */
VOID bm_uefi_key_counts(UINTN *Found, UINTN *Skipped, UINTN *Registered);

/* One poll for a key. Returns 1 when a key the menu knows arrived (in
 * `key`), 2 when some other key arrived, 0 when nothing arrived. */
int bm_uefi_poll_key(int *key, UINTN timeout_ms);

/* Describes the last key that arrived, e.g. "key 0001/0000 (notify)". */
VOID bm_uefi_last_key_text(CHAR8 *text, UINTN size);

/* Milliseconds since the boot manager started. */
UINT64 bm_uefi_millis(void);

/* Append a line to the log on the volume. */
/* The log callback the portable core calls (bm_ops.log): a single line. */
void bm_uefi_log(void *ctx, const char *msg);
/* Formatted logging to bootmgr.log on the volume + the debug console. */
void bm_uefi_log_line(BmVolume *vol, const char *fmt, ...);

/* The platform operations for the XNU hand-off. */
extern CONST bm_ops bm_uefi_ops;

/* The same primitives, but the hand-off follows the Linux boot protocol:
 * x0 is the device tree. */
extern CONST bm_android_ops bm_uefi_android_ops;

#endif /* BM_UEFI_H */
