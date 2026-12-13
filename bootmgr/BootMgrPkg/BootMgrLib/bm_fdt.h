/*
 * bm_fdt.h — in-place editing of a flattened device tree.
 *
 * The Android entry has to tell the kernel where its ramdisk is. The device
 * tree we ship already carries /chosen/linux,initrd-start and
 * /chosen/linux,initrd-end as 64-bit cells, so the values can simply be
 * overwritten in place: the tree's size does not change and nothing has to be
 * rebuilt or re-signed.
 *
 * The tree we use is the live one we captured from the running phone
 * (backup/a52s-backup/a52s.dtb), which is exactly the tree the device booted
 * with, overlays applied.
 */
#ifndef BM_FDT_H
#define BM_FDT_H

#include <stddef.h>
#include <stdint.h>

#define BM_FDT_MAGIC 0xD00DFEEDU

/* Find the value of `prop` in the node at `path` ("/chosen"). Returns the
 * offset of the value inside the tree, or -1 when it is not there. When
 * `size` is not NULL it receives the value's length in bytes. */
long bm_fdt_find (const void *fdt, size_t len, const char *path,
		   const char *prop, unsigned *size);

/* Overwrite a 64-bit property. The property must already be 8 bytes wide;
 * returns 0 on success, -1 when it is missing or has the wrong size. */
int bm_fdt_set_u64 (void *fdt, size_t len, const char *path, const char *prop,
		    uint64_t value);

/* Overwrite a string property (NUL terminated). The existing property must be
 * at least as long as the value; the rest is padded with NULs. */
int bm_fdt_set_string (void *fdt, size_t len, const char *path, const char *prop,
		       const char *value);

#endif /* BM_FDT_H */
