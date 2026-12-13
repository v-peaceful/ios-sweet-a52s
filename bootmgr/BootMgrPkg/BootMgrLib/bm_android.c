/*
 * bm_android.c — booting a stock Android image from the boot manager.
 */
#include "bm_android.h"

#include "bm_format.h"
#include <string.h>

#include "bm_fdt.h"

#define BM_ANDROID_MAGIC       "ANDROID!"
#define BM_ANDROID_HDR_V3_SIZE 1580
#define BM_FDT_MAX             (2ULL * 1024 * 1024)	/* what arm64 maps of the tree */
#define BM_PAGE                4096ULL

static uint32_t le32 (const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t le64 (const uint8_t *p)
{
	return (uint64_t)le32 (p) | ((uint64_t)le32 (p + 4) << 32);
}

static uint64_t round_up (uint64_t n, uint64_t to)
{
	return (n + to - 1) & ~(to - 1);
}

static int power_of_two (uint32_t n)
{
	return n != 0 && (n & (n - 1)) == 0;
}

static void copy_cmdline (char out[512], const uint8_t *from, size_t len)
{
	size_t n = 0;

	/* Up to the first NUL, which ends the command line. */
	while (n < sizeof (((bm_android_image *)0)->cmdline) - 1 && n < len &&
	       from[n] != 0) {
		out[n] = (char)from[n];
		n++;
	}
	out[n] = 0;
}

int
bm_android_parse (
    const void           *image,
    size_t               len,
    bm_android_image     *out,
    char                 *why,
    size_t               whylen
    )
{
	const uint8_t *buf = image;
	uint64_t kernel_size, ramdisk_size;
	uint64_t kernel_off, ramdisk_off;
	uint64_t page, version;

	if (why && whylen)
		why[0] = 0;
	if (len < 0x1000 || memcmp (buf, BM_ANDROID_MAGIC, 8) != 0) {
		if (why && whylen)
			bm_snprintf (why, whylen, "not an Android boot image");
		return -1;
	}

	version = le32 (buf + 40);
	if (version >= 3) {
		/* Version 3 has no page size: it is always 4096. */
		if (version != 3) {
			if (why && whylen)
				bm_snprintf (why, whylen, "boot image header version %llu, expected 2 or 3",
					  (unsigned long long)version);
			return -1;
		}
		if (le32 (buf + 20) != BM_ANDROID_HDR_V3_SIZE) {
			if (why && whylen)
				bm_snprintf (why, whylen, "boot image header size %u, expected %u",
					  le32 (buf + 20), BM_ANDROID_HDR_V3_SIZE);
			return -1;
		}
		page    = 4096;
		kernel_size  = le32 (buf + 8);
		ramdisk_size = le32 (buf + 12);
		copy_cmdline (out->cmdline, buf + 44, 1536);
	} else {
		/* Versions 1 and 2: the same kernel and ramdisk layout. The
		 * recovery image on this phone is version 2. */
		if (version < 1) {
			if (why && whylen)
				bm_snprintf (why, whylen, "boot image header version %llu, expected 2 or 3",
					  (unsigned long long)version);
			return -1;
		}
		page = le32 (buf + 36);
		if (!power_of_two ((uint32_t)page) || page < 512 || page > 65536) {
			if (why && whylen)
				bm_snprintf (why, whylen, "boot image page size %llu is not valid",
					  (unsigned long long)page);
			return -1;
		}
		kernel_size  = le32 (buf + 8);
		ramdisk_size = le32 (buf + 16);
		copy_cmdline (out->cmdline, buf + 64, 512);
	}

	kernel_off  = page;
	ramdisk_off = kernel_off + round_up (kernel_size, page);
	if (kernel_off + kernel_size > len || ramdisk_off + ramdisk_size > len) {
		if (why && whylen)
			bm_snprintf (why, whylen, "the kernel or the ramdisk runs past the image");
		return -1;
	}

	/* The kernel must be an ARM64 Linux Image. Its header says how far
	 * past a 2 MiB boundary it has to sit, and how much memory it needs
	 * once it runs. */
	if (memcmp (buf + kernel_off + 0x38, "ARM\x64", 4) != 0) {
		if (why && whylen)
			bm_snprintf (why, whylen, "the kernel is not an ARM64 Linux Image");
		return -1;
	}

	out->kernel_off    = kernel_off;
	out->kernel_size   = kernel_size;
	out->ramdisk_off   = ramdisk_off;
	out->ramdisk_size  = ramdisk_size;
	out->header_version = (uint32_t)version;
	out->page_size     = (uint32_t)page;
	out->text_offset   = le64 (buf + kernel_off + 8);
	out->image_size    = le64 (buf + kernel_off + 16);
	return 0;
}

int
bm_android_boot (
    const bm_android_ops *ops,
    void                *ctx,
    const void          *image,
    size_t              image_len,
    const void          *dtb,
    size_t              dtb_len,
    char                *why,
    size_t              whylen
    )
{
	bm_android_image img;
	const uint8_t    *buf = image;
	char              msg[192];
	uint64_t          kernel_base = 0, kernel_pa, ramdisk_pa = 0, dtb_pa = 0;
	uint64_t          kernel_span, kernel_need, ramdisk_span;

	if (!ops || !ops->alloc_aligned || !ops->copy || !ops->zero || !ops->jump) {
		if (why && whylen)
			bm_snprintf (why, whylen, "incomplete platform operations");
		return -1;
	}
	if (bm_android_parse (image, image_len, &img, why, whylen))
		return -1;

	if (img.text_offset > BM_ANDROID_ALIGN) {
		if (why && whylen)
			bm_snprintf (why, whylen, "the kernel's load offset 0x%llx is not valid",
				  (unsigned long long)img.text_offset);
		return -1;
	}
	if (dtb_len == 0 || dtb_len > BM_FDT_MAX) {
		if (why && whylen)
			bm_snprintf (why, whylen, "the device tree is %llu bytes, expected at most 2 MiB",
				  (unsigned long long)dtb_len);
		return -1;
	}

	/*
	 * The kernel is placed text_offset bytes past a 2 MiB boundary, as
	 * its Image header asks. Where that is, is the firmware's choice: on
	 * this phone DRAM starts at 0x80000000, and the fixed low addresses
	 * this loader once asked for were never RAM at all.
	 *
	 * The kernel also needs room for what it grows into (its bss), so
	 * the larger of the file and the in-memory size is reserved, and
	 * the part the file does not fill is cleared.
	 */
	kernel_need = img.kernel_size;
	if (img.image_size > kernel_need && img.image_size < 512ULL * 1024 * 1024)
		kernel_need = img.image_size;
	kernel_span  = round_up (img.text_offset + kernel_need, BM_PAGE);

	bm_snprintf (msg, sizeof (msg),
		  "kernel: %llu bytes at 2 MiB + 0x%llx, header version %u, page %u",
		  (unsigned long long)img.kernel_size,
		  (unsigned long long)img.text_offset, img.header_version,
		  img.page_size);
	ops->log (ctx, msg);

	if (!ops->alloc_aligned (ctx, kernel_span, BM_ANDROID_ALIGN, &kernel_base)) {
		if (why && whylen)
			bm_snprintf (why, whylen, "could not get %llu MiB of memory for the kernel",
				  (unsigned long long)(kernel_span / (1024 * 1024)));
		return -1;
	}
	kernel_pa = kernel_base + img.text_offset;
	ops->zero (ctx, (void *)(uintptr_t)kernel_pa, kernel_span - img.text_offset);
	ops->copy (ctx, (void *)(uintptr_t)kernel_pa, buf + img.kernel_off,
		   img.kernel_size);

	/* The ramdisk needs no particular address. */
	ramdisk_span = round_up (img.ramdisk_size, BM_PAGE);
	if (ramdisk_span != 0) {
		if (!ops->alloc_aligned (ctx, ramdisk_span, BM_PAGE, &ramdisk_pa)) {
			if (why && whylen)
				bm_snprintf (why, whylen, "could not get %llu MiB of memory for the ramdisk",
					  (unsigned long long)(ramdisk_span / (1024 * 1024)));
			return -1;
		}
		ops->zero (ctx, (void *)(uintptr_t)ramdisk_pa, ramdisk_span);
		ops->copy (ctx, (void *)(uintptr_t)ramdisk_pa, buf + img.ramdisk_off,
			   img.ramdisk_size);
	}

	/* The device tree: the one we captured from the running phone, with
	 * /chosen pointing at the ramdisk we just placed. It is patched in
	 * the caller's buffer and then copied out, so that everything this
	 * function writes to memory goes through the platform operations --
	 * writing through the tree's physical address instead would only
	 * work where that address is mapped, which is nowhere but the phone. */
	{
		uint8_t *tree = (uint8_t *)(uintptr_t)dtb;

		/* The magic is stored big-endian in the file (d0 0d fe ed), so
		 * it is compared as bytes: read little-endian it matched no
		 * tree at all. */
		if (memcmp (tree, "\xd0\x0d\xfe\xed", 4) != 0) {
			if (why && whylen)
				bm_snprintf (why, whylen, "the device tree is not a flattened tree");
			return -1;
		}
		if (bm_fdt_set_u64 ((void *)dtb, dtb_len, "/chosen",
				    "linux,initrd-start", ramdisk_pa) != 0 ||
		    bm_fdt_set_u64 ((void *)dtb, dtb_len, "/chosen",
				    "linux,initrd-end",
				    ramdisk_pa + img.ramdisk_size) != 0) {
			if (why && whylen)
				bm_snprintf (why, whylen,
					  "the device tree has no /chosen/linux,initrd-start");
			return -1;
		}
	}
	if (!ops->alloc_aligned (ctx, round_up (dtb_len, BM_PAGE), BM_PAGE, &dtb_pa)) {
		if (why && whylen)
			bm_snprintf (why, whylen, "could not get memory for the device tree");
		return -1;
	}
	ops->copy (ctx, (void *)(uintptr_t)dtb_pa, dtb, dtb_len);

	bm_snprintf (msg, sizeof (msg), "ramdisk 0x%llx (%llu bytes), device tree 0x%llx",
		  (unsigned long long)ramdisk_pa,
		  (unsigned long long)img.ramdisk_size, (unsigned long long)dtb_pa);
	ops->log (ctx, msg);

	/* Everything the kernel reads has to reach memory before the MMU
	 * goes off. */
	if (ops->flush) {
		ops->flush (ctx, kernel_base, kernel_span);
		if (ramdisk_span != 0)
			ops->flush (ctx, ramdisk_pa, ramdisk_span);
		ops->flush (ctx, dtb_pa, round_up (dtb_len, BM_PAGE));
	}

	/* The Linux boot protocol: x0 = the device tree. */
	ops->jump (ctx, kernel_pa, dtb_pa);
	return 0;			/* not reached */
}
