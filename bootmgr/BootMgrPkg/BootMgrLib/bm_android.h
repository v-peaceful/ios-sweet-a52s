/*
 * bm_android.h — booting a stock Android image from the boot manager.
 *
 * The Android entry chain-loads a boot image that is kept on the boot
 * manager's FAT volume. Two header versions are in use on this phone:
 *
 *   version 3 (the stock boot image)
 *     +8   kernel_size
 *     +12  ramdisk_size
 *     +20  header_size (1580)
 *     +40  header_version (3)
 *     +44  cmdline[1536]
 *     +0x1000  the kernel: an ARM64 Linux Image
 *
 *   version 2 (the recovery image, TWRP)
 *     +8   kernel_size
 *     +16  ramdisk_size
 *     +36  page_size
 *     +40  header_version (2)
 *     +<page>  the kernel, then the ramdisk on the next page boundary
 *
 * The kernel is an ARM64 Linux Image, whose own header (bytes 8..15) says
 * how far from a 2 MiB boundary it must be loaded (`text_offset`).
 *
 * The device tree is not in the stock boot image: Android 13 and later keep
 * the device trees in dtbo and vendor_boot. We therefore ship the live device
 * tree we captured from the running phone (backup/a52s-backup/a52s.dtb) and
 * patch its /chosen with the ramdisk address before handing over.
 */
#ifndef BM_ANDROID_H
#define BM_ANDROID_H

#include <stddef.h>
#include <stdint.h>

/* The ARM64 Linux boot protocol: the kernel goes text_offset bytes past a
 * 2 MiB boundary. */
#define BM_ANDROID_ALIGN  (2ULL * 1024 * 1024)

/* The parts of a stock boot image the loader needs. */
typedef struct {
	uint64_t kernel_off;		/* offset of the kernel in the image */
	uint64_t kernel_size;
	uint64_t ramdisk_off;		/* offset of the ramdisk in the image */
	uint64_t ramdisk_size;
	uint64_t text_offset;		/* from the kernel's Image header */
	uint64_t image_size;		/* the kernel's size in memory, bss included */
	uint32_t header_version;
	uint32_t page_size;
	char     cmdline[512];
} bm_android_image;

/* Parse a stock boot image. Returns 0 on success. `len` is the size of the
 * whole image; only its first page plus 64 bytes have to be readable. */
int bm_android_parse (const void *image, size_t len, bm_android_image *out,
		       char *why, size_t whylen);

/*
 * The platform operations the Android hand-off needs. `alloc_aligned` gives
 * `size` bytes of RAM aligned to `align` (the firmware chooses where) and
 * answers 0 when it cannot; `jump` takes the kernel entry address and the
 * device tree address.
 */
typedef struct {
	int  (*alloc_aligned)(void *ctx, uint64_t size, uint64_t align,
			      uint64_t *addr);
	void (*copy)(void *ctx, void *dst, const void *src, uint64_t n);
	void (*zero)(void *ctx, void *dst, uint64_t n);
	void (*flush)(void *ctx, uint64_t addr, uint64_t size);
	void (*jump)(void *ctx, uint64_t entry_pa, uint64_t dtb_pa);
	void (*log)(void *ctx, const char *msg);
} bm_android_ops;

/*
 * Load a stock Android boot image and hand over to its kernel.
 *
 * `image` is the boot image, `dtb` is the device tree to use: its ramdisk
 * pointers are overwritten in that buffer and the tree is then copied to
 * where the kernel gets it. Returns 0 on success; on success it does not
 * return.
 */
int bm_android_boot (const bm_android_ops *ops, void *ctx,
		     const void *image, size_t image_len,
		     const void *dtb, size_t dtb_len,
		     char *why, size_t whylen);

#endif /* BM_ANDROID_H */
