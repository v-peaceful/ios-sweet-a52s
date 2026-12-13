/*
 * bm_payload.h — the ios-sweet "SWEETXNU" payload and the XNU hand-off.
 *
 * This is a portable port of uefi-selector/shim/loader.c. The bare-metal shim
 * finds the payload in the ABL ramdisk and jumps to it with the MMU off; the
 * boot manager finds the same payload in a file on its FAT volume and jumps to
 * it from UEFI. The arithmetic and the boot_args layout are identical, so both
 * paths are driven by this one file.
 *
 * The payload format (written by plan/tools/mkpayload.py):
 *
 *   offset  size  field
 *   0x000   8     magic "SWEETXNU"
 *   0x008   4     version (1)
 *   0x00c   4     segment count
 *   0x010   8     virt_base        kernel VA that maps to phys_base
 *   0x018   8     entry_va         LC_UNIXTHREAD pc
 *   0x020   8     adt_off         offset of the ADT inside the payload
 *   0x028   8     adt_size
 *   0x030   8     kernel_end      first VA past the kernel image
 *   0x038   8     phys_base       kernel-managed RAM
 *   0x040   8     mem_size
 *   0x048   608   cmdline
 *   0x2a8   ...   segment table: {vmaddr, vmsize, file_off, file_size}
 *
 * The boot_args structure is pexpert/pexpert/arm64/boot.h revision 2, version 2
 * as XNU 8796 (iOS 16) expects it: 736 bytes with a 608-byte CommandLine.
 * Do NOT use Darwin 23's layout (0x480 bytes, 1024-byte CommandLine) — that
 * is iOS 17 and it is a different ABI.
 */
#ifndef BM_PAYLOAD_H
#define BM_PAYLOAD_H

#include <stddef.h>
#include <stdint.h>

#define BM_PAYLOAD_MAGIC       "SWEETXNU"
#define BM_PAYLOAD_VERSION     1
#define BM_BOOT_LINE_LENGTH    608
#define BM_PAGE_16K            0x4000UL

/* pexpert/pexpert/arm64/boot.h, Revision/Version 2 */
typedef struct {
	uint64_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth;
} bm_boot_video;

typedef struct {
	uint16_t  Revision, Version;
	uint64_t  virtBase, physBase, memSize, topOfKernelData;
	bm_boot_video Video;
	uint32_t  machineType;
	uint64_t  deviceTreeP;
	uint32_t  deviceTreeLength;
	char      CommandLine[BM_BOOT_LINE_LENGTH];
	uint64_t  bootFlags, memSizeActual;
} bm_boot_args;

typedef struct {
	uint64_t vmaddr, vmsize, file_off, file_size;
} bm_payload_seg;

typedef struct {
	char             magic[8];
	uint32_t         version, nsegs;
	uint64_t         virt_base, entry_va, adt_off, adt_size, kernel_end;
	uint64_t         phys_base, mem_size;
	char             cmdline[BM_BOOT_LINE_LENGTH];
	bm_payload_seg   segs[];
} bm_payload;

/* The framebuffer the kernel is told about. The A52s panel is 1080x2400 and
 * the bootloader leaves it mapped at 0xE1000000 (splash_region). */
#define BM_FB_BASE            0xE1000000UL
#define BM_FB_WIDTH           1080
#define BM_FB_HEIGHT          2400
#define BM_FB_STRIDE          (BM_FB_WIDTH * 4)
#define BM_FB_DEPTH           32

/*
 * The platform operations the hand-off needs. Everything the portable code
 * does goes through this table, so the same code runs under UEFI and on the
 * host (where the operations are stubs that only record what would happen).
 */
typedef struct {
	/* Allocate `size` bytes at physical address `addr`. Returns 0 on
	 * failure. `addr` is a physical address; the caller wants a fixed
	 * address because the kernel's virtual mapping depends on it. */
	int  (*alloc_at)(void *ctx, uint64_t addr, uint64_t size);
	void (*copy)(void *ctx, void *dst, const void *src, uint64_t n);
	void (*zero)(void *ctx, void *dst, uint64_t n);
	/* Write back the data cache lines of [addr, addr+size) and invalidate
	 * the instruction cache. Called once, just before the hand-off, so the
	 * kernel sees what was written. May be NULL. */
	void (*flush)(void *ctx, uint64_t addr, uint64_t size);
	/* Hand control to the kernel. Does not return. */
	void (*jump)(void *ctx, uint64_t entry_pa, uint64_t boot_args_pa);
	void (*log)(void *ctx, const char *msg);
} bm_ops;

/* What the hand-off computed, for the log and for the host test. */
typedef struct {
	uint64_t pa_of_va_base;
	uint64_t adt_pa;
	uint64_t boot_args_pa;
	uint64_t top_of_kernel_data;
	uint64_t entry_pa;
	uint64_t window_base;
	uint64_t window_size;
	uint32_t nsegs;
} bm_xnu_plan;

/*
 * Validate a payload buffer. Returns 0 when it is a well-formed SWEETXNU
 * payload of the right version, -1 otherwise. `why` receives a short reason.
 */
int bm_payload_check(const void *data, size_t len, char *why, size_t whylen);

/*
 * Lay the payload out in memory and hand off to XNU.
 *
 * `data`/`len` is the payload image; it is read from but not modified. The
 * kernel window is allocated at the payload's own phys_base, so the caller
 * does not choose the address — the payload does, exactly as the bare-metal
 * shim does.
 *
 * Returns 0 on success. When the hand-off fails (bad payload, allocation
 * refused) it returns -1 and fills `why`; when it succeeds it never returns.
 */
int bm_xnu_boot(const bm_ops *ops, void *ctx, const void *data, size_t len,
		 bm_xnu_plan *plan, char *why, size_t whylen);

#endif /* BM_PAYLOAD_H */
