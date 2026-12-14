/*
 * host_test.c ? check the boot manager's portable core on the PC.
 *
 * The boot manager's menu, configuration parser and XNU hand-off arithmetic
 * do not depend on UEFI, so they can be exercised on the host. This test:
 *
 *   1. parses a sample configuration and checks the parsed model,
 *   2. renders the menu to a PPM image so it can be looked at,
 *   3. builds a synthetic SWEETXNU payload and runs the hand-off against
 *      stub platform operations, checking every address the kernel would be
 *      given.
 *
 * Build and run:  host/build.ps1
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../BootMgrPkg/BootMgrLib/bm_android.h"
#include "../BootMgrPkg/BootMgrLib/bm_config.h"
#include "../BootMgrPkg/BootMgrLib/bm_fdt.h"
#include "../BootMgrPkg/BootMgrLib/bm_format.h"
#include "../BootMgrPkg/BootMgrLib/bm_menu.h"
#include "../BootMgrPkg/BootMgrLib/bm_payload.h"

static int failures;

#define CHECK(cond, ...)						\
	do {								\
		if (!(cond)) {						\
			failures++;					\
			printf("FAIL: ");				\
			printf(__VA_ARGS__);				\
			printf("  (%s:%d)\n", __FILE__, __LINE__);	\
		}							\
	} while (0)

/* ------------------------------------------------------------------ */
/* 0. the formatter                                                    */
/* ------------------------------------------------------------------ */

/*
 * The core formats with bm_snprintf on the PC and in the firmware alike.
 * It has to agree with the C library here, because what the tests see is
 * what the phone prints: the title, the reasons, the addresses. In the
 * firmware the core used EDK2's formatter instead, which reads "%s" as a
 * Unicode string -- and so printed every second character of the title.
 */
#define SAME(...)								\
	do {									\
		char got[256], want[256], short_got[9], short_want[256];	\
		int n, m;							\
										\
		bm_snprintf(got, sizeof(got), __VA_ARGS__);			\
		snprintf(want, sizeof(want), __VA_ARGS__);			\
		CHECK(strcmp(got, want) == 0,					\
		      "bm_snprintf gives '%s' where the C library gives '%s'",	\
		      got, want);						\
		/* Truncation and the length it reports. */			\
		n = bm_snprintf(short_got, sizeof(short_got), __VA_ARGS__);	\
		m = snprintf(short_want, sizeof(short_want), __VA_ARGS__);	\
		CHECK(n == m && strncmp(short_got, short_want,			\
					sizeof(short_got) - 1) == 0,		\
		      "truncated: %d against %d characters", n, m);		\
	} while (0)

/* A NULL string the compiler cannot see coming. */
static const char *volatile no_string = NULL;

static void test_format(void)
{
	unsigned long long big = 0xABCDEF0123456789ULL;
	long long neg = -1234567890123LL;
	long l = 123456789L;
	unsigned long ul = 4000000000UL;

	/* The formats the portable core uses, and then the rest of what
	 * the formatter promises. */
	SAME("plain text, no conversion");
	SAME("100%% sure");
	SAME("%s", "entry");
	SAME("%s/%s", "bootmgr/entries", "android.conf");
	SAME("%s/%s: %s", "bootmgr/entries", "gone.conf", "cannot read");
	SAME("%s%s", "xnu-payload", "");
	SAME("%s%s", "android-boot-img", "  *");
	SAME("unknown type '%s'", "windows-11");
	SAME("Galaxy A52s - boot manager");
	SAME("%d entries loaded", 3);
	SAME("Booting in %d s", 8);
	SAME("%d %d %d", 0, -1, 2147483647);
	SAME("%u, expected %u", 2u, 3u);
	SAME("boot image header version %llu, expected 2 or 3", 0ULL);
	SAME("0x%llx", big);
	SAME("allocating %llu MiB at 0x%llx", 3968ULL, 0x100000000ULL);
	SAME("kernel: %llu bytes at 2 MiB + 0x%llx, header version %u, page %u",
	     42641920ULL, 0x80000ULL, 2u, 4096u);
	SAME("the device tree is %llu bytes, expected at most 2 MiB", 660917ULL);
	SAME("payload version %u, expected %u", 2u, 1u);
	SAME("%ld %lu %lld %llu", l, ul, neg, big);
	SAME("%5d|%-5d|%05d|%+d|% d", 42, 42, 42, 42, 42);
	SAME("%8.5d|%.5d|%.0d|%+.0d", 42, 42, 0, 0);
	SAME("%5s|%-5s|", "ab", "ab");
	SAME("%.3s|%5.2s|", "abcdef", "abcdef");
	SAME("%x %X %08x %08X", 305419896u, 305419896u, 305419896u, 305419896u);
	SAME("%c%c%c", 65, 'b', 67);
	SAME("%*d|%.*s|%-*d", 6, 42, 2, "abc", 6, 42);
	SAME("%-8s%s", "id", "value");
	{
		int least = -2147483647 - 1;

		SAME("negative %d %d", least, least + 1);
	}
	SAME("size 0 reports %d", 5);
	/* The Windows C library has no %zu or %hd, so these are checked against
	 * what C says rather than against it. */
	{
		char text[64];

		/* Not a literal: the compiler would check it with the rules of
		 * the Windows library, which has no %zu or %hd. */
		const char *fmt = "%zu %hd %hhu %s";

		bm_snprintf(text, sizeof(text), fmt, (size_t)12, (short)-300,
			     (unsigned char)300, no_string);
		/* (unsigned char)300 is 44. */
		CHECK(strcmp(text, "12 -300 44 (null)") == 0, "'%s'", text);
	}
	{
		char none[1] = { 'x' };
		int n = bm_snprintf(none, 0, "%s %d", "counted", 7);

		CHECK(n == 9 && none[0] == 'x', "size 0 wrote something (%d)", n);
	}
}

/* ------------------------------------------------------------------ */
/* 1. configuration                                                    */
/* ------------------------------------------------------------------ */

static const char *kGlobalConf =
	"# boot manager settings\n"
	"default = ios-sweet\n"
	"timeout = 5\n"
	"esp = SWEETESP\n";

static const char *kEntryConf =
	"# the iOS entry\n"
	"name = iOS 16 (ios-sweet)\n"
	"type = xnu-payload\n"
	"image = /images/ios-sweet.payload\n"
	"cmdline = debug=0xc cpus=8 rd=ufsroot0 ufsrw=1 rootrw=1 sweetfb_noconsole=1\n"
	"default = true\n";

static const char *kAndroidConf =
	"name = Android (stock)\n"
	"type = android-boot-img\n"
	"image = /images/boot-stock.img\n"
	"timeout = 3\n";

static void test_config(void)
{
	BmConfig cfg;
	BmEntry entry;
	char err[128];

	memset(&cfg, 0, sizeof(cfg));
	cfg.timeout = -1;
	CHECK(bm_config_parse_global(kGlobalConf, strlen(kGlobalConf), &cfg,
				     err, sizeof(err)) == 0,
	      "global config: %s", err);
	CHECK(cfg.timeout == 5, "global timeout is %d, expected 5", cfg.timeout);
	CHECK(!strcmp(cfg.default_name, "ios-sweet"),
	      "global default is '%s'", cfg.default_name);
	CHECK(!strcmp(cfg.esp_label, "SWEETESP"), "esp label is '%s'", cfg.esp_label);

	memset(&entry, 0, sizeof(entry));
	CHECK(bm_config_parse_text(kEntryConf, strlen(kEntryConf), &entry, 1,
				   err, sizeof(err)) == 0,
	      "entry config: %s", err);
	CHECK(!strcmp(entry.name, "iOS 16 (ios-sweet)"), "entry name '%s'", entry.name);
	CHECK(entry.type == BM_TYPE_XNU_PAYLOAD, "entry type %d", entry.type);
	CHECK(!strcmp(entry.image, "/images/ios-sweet.payload"), "entry image '%s'",
	      entry.image);
	CHECK(strstr(entry.cmdline, "cpus=8") != NULL, "entry cmdline '%s'",
	      entry.cmdline);
	CHECK(entry.is_default == 1, "entry default flag is %d", entry.is_default);
	CHECK(entry.timeout == -1, "entry timeout is %d, expected -1 (inherit)",
	      entry.timeout);

	memset(&entry, 0, sizeof(entry));
	CHECK(bm_config_parse_text(kAndroidConf, strlen(kAndroidConf), &entry, 1,
				   err, sizeof(err)) == 0, "android config: %s", err);
	CHECK(entry.type == BM_TYPE_ANDROID_BOOT_IMG, "android type %d", entry.type);
	CHECK(entry.timeout == 3, "android timeout is %d", entry.timeout);

	/* A malformed line must be reported, not ignored. */
	{
		static const char *bad = "name = x\nthis is not a pair\n";
		memset(&entry, 0, sizeof(entry));
		CHECK(bm_config_parse_text(bad, strlen(bad), &entry, 1, err,
					   sizeof(err)) != 0,
		      "a malformed line was accepted");
	}

	/* An unknown type must be reported. */
	{
		static const char *bad = "name = x\ntype = windows-11\n";
		memset(&entry, 0, sizeof(entry));
		CHECK(bm_config_parse_text(bad, strlen(bad), &entry, 1, err,
					   sizeof(err)) != 0,
		      "an unknown type was accepted");
	}
}

/* ------------------------------------------------------------------ */
/* 2. the menu                                                         */
/* ------------------------------------------------------------------ */

static void build_sample_config(BmConfig *cfg)
{
	static const char *entries[3] = {
		"name = iOS 16 (ios-sweet)\ntype = xnu-payload\n"
			"image = /images/ios-sweet.payload\ndefault = true\n",
		"name = Android (stock)\ntype = android-boot-img\n"
			"image = /images/boot-stock.img\n",
		"name = EFI Shell\ntype = efi-app\nimage = /EFI/BOOT/BOOTX64.EFI\n",
	};
	char err[128];

	memset(cfg, 0, sizeof(*cfg));
	cfg->timeout = 5;
	cfg->count = 3;
	for (int i = 0; i < 3; i++)
		bm_config_parse_text(entries[i], strlen(entries[i]),
				     &cfg->entries[i], 1, err, sizeof(err));
	bm_config_finalise(cfg);
}

static void write_ppm(const char *path, const uint32_t *px, unsigned w, unsigned h)
{
	FILE *f = fopen(path, "wb");

	if (!f) {
		printf("FAIL: cannot write %s\n", path);
		failures++;
		return;
	}
	fprintf(f, "P6\n%u %u\n255\n", w, h);
	for (unsigned y = 0; y < h; y++) {
		for (unsigned x = 0; x < w; x++) {
			uint32_t c = px[y * w + x];
			unsigned char rgb[3];

			rgb[0] = (c >> 16) & 0xff;
			rgb[1] = (c >> 8) & 0xff;
			rgb[2] = c & 0xff;
			fwrite(rgb, 1, 3, f);
		}
	}
	fclose(f);
	printf("wrote %s (%ux%u)\n", path, w, h);
}

static void test_menu(void)
{
	BmConfig cfg;
	BmMenu menu;
	uint32_t *px;
	const unsigned W = 1080, H = 2400;

	build_sample_config(&cfg);
	CHECK(bm_config_default_index(&cfg) == 0,
	      "the default entry is %d, expected 0", bm_config_default_index(&cfg));

	bm_menu_init(&menu, &cfg, "Galaxy A52s - boot manager");
	CHECK(menu.selected == 0, "the menu starts on entry %d", menu.selected);
	CHECK(menu.countdown == 5, "the countdown is %d", menu.countdown);

	/* Down wraps to the next entry and cancels the countdown. */
	CHECK(bm_menu_key(&menu, BM_KEY_DOWN) == 0, "a key press confirmed an entry");
	CHECK(menu.selected == 1, "after down the selection is %d", menu.selected);
	CHECK(menu.countdown == -1, "the countdown was not cancelled");
	bm_menu_key(&menu, BM_KEY_DOWN);
	bm_menu_key(&menu, BM_KEY_DOWN);
	CHECK(menu.selected == 0, "down did not wrap, selection is %d", menu.selected);
	bm_menu_key(&menu, BM_KEY_UP);
	CHECK(menu.selected == 2, "up did not wrap, selection is %d", menu.selected);
	CHECK(bm_menu_key(&menu, BM_KEY_ENTER) == 1, "enter did not confirm");

	/* A phone with only volume keys has none left to confirm with: the two
	 * of them pressed together do it, and nothing else does. */
	CHECK(bm_menu_keys_together(BM_KEY_UP, 1000) == BM_KEY_UP, "the first key confirmed");
	CHECK(bm_menu_keys_together(BM_KEY_UP, 1100) == BM_KEY_UP, "the same key twice confirmed");
	CHECK(bm_menu_keys_together(BM_KEY_DOWN, 1300) == BM_KEY_ENTER, "up then down did not confirm");
	CHECK(bm_menu_keys_together(BM_KEY_DOWN, 2000) == BM_KEY_DOWN, "the first key confirmed");
	CHECK(bm_menu_keys_together(BM_KEY_UP, 2300) == BM_KEY_ENTER, "down then up did not confirm");
	CHECK(bm_menu_keys_together(BM_KEY_ENTER, 2600) == BM_KEY_ENTER, "a confirm key was changed");
	CHECK(bm_menu_keys_together(BM_KEY_UP, 5000) == BM_KEY_UP, "a lone key confirmed");
	CHECK(bm_menu_keys_together(BM_KEY_DOWN, 6000) == BM_KEY_DOWN, "keys a second apart confirmed");
	CHECK(!strcmp(bm_menu_key_name(BM_KEY_UP), "up") &&
	       !strcmp(bm_menu_key_name(BM_KEY_ENTER), "confirm") &&
	       !strcmp(bm_menu_key_name(12345), "no function"), "a key has no name");

	px = calloc((size_t)W * H, sizeof(uint32_t));
	CHECK(px != NULL, "out of memory");
	if (!px)
		return;

	bm_menu_init(&menu, &cfg, "Galaxy A52s - boot manager");
	bm_menu_render(&menu, px, W, H, W);
	write_ppm("bootmgr-menu.ppm", px, W, H);

	/* The title must have put some non-background pixels near the top. */
	{
		int painted = 0;
		for (unsigned y = 0; y < 140; y++)
			for (unsigned x = 0; x < W; x++)
				if (px[y * W + x] != BM_COLOUR_PANEL &&
				    px[y * W + x] != BM_COLOUR_BG)
					painted++;
		CHECK(painted > 500, "the title bar has only %d lit pixels", painted);
	}
	free(px);
}

/* ------------------------------------------------------------------ */
/* 3. the XNU hand-off                                                 */
/* ------------------------------------------------------------------ */

typedef struct {
	uint8_t  *window;
	uint64_t  window_base, window_size;
	char      log[4096];
	size_t    log_len;
	int       jumped;
	uint64_t  entry_pa, ba_pa;
} host_ctx;

/*
 * The host stands in for the machine: a "physical" address is the window base
 * plus an offset into the buffer we allocated for it. Without this the test
 * would write to 0x100000000 for real.
 */
static void *host_ptr(host_ctx *c, uint64_t addr)
{
	uint64_t off;

	if (!c->window)
		return NULL;
	off = addr - c->window_base;
	if (addr < c->window_base || off > c->window_size)
		return NULL;
	return c->window + off;
}

static int host_alloc_at(void *vctx, uint64_t addr, uint64_t size)
{
	host_ctx *c = vctx;

	if (addr != c->window_base) {
		snprintf(c->log + c->log_len, sizeof(c->log) - c->log_len,
			 "alloc_at: wrong address 0x%llx\n", (unsigned long long)addr);
		return 0;
	}
	free(c->window);
	c->window = calloc(1, (size_t)size);
	return c->window != NULL;
}

static void host_copy(void *vctx, void *dst, const void *src, uint64_t n)
{
	host_ctx *c = vctx;
	void *p = host_ptr(c, (uint64_t)(uintptr_t)dst);

	if (!p) {
		printf("FAIL: copy to 0x%llx is outside the window\n",
		       (unsigned long long)(uintptr_t)dst);
		failures++;
		return;
	}
	memcpy(p, src, (size_t)n);
}

static void host_zero(void *vctx, void *dst, uint64_t n)
{
	host_ctx *c = vctx;
	void *p = host_ptr(c, (uint64_t)(uintptr_t)dst);

	if (!p) {
		printf("FAIL: zero at 0x%llx is outside the window\n",
		       (unsigned long long)(uintptr_t)dst);
		failures++;
		return;
	}
	memset(p, 0, (size_t)n);
}

static void host_jump(void *vctx, uint64_t entry_pa, uint64_t ba_pa)
{
	host_ctx *c = vctx;

	c->jumped = 1;
	c->entry_pa = entry_pa;
	c->ba_pa = ba_pa;
}

static void host_log(void *vctx, const char *msg)
{
	host_ctx *c = vctx;

	snprintf(c->log + c->log_len, sizeof(c->log) - c->log_len, "%s\n", msg);
}

static void test_payload(void)
{
	/* A synthetic payload: one segment, a 64-byte ADT, a command line.
	 * The addresses are the real ones of the A52s kernel (what
	 * plan/tools/mkpayload.py writes): the virtual base is near the top of
	 * the address space and the physical base at 1 GiB. With equal
	 * bases, as this test once had, a check that compares the physical
	 * base with the virtual one passes here and rejects every real
	 * payload on the phone (build #67: "phys_base is below virt_base"). */
	const uint64_t virt_base = 0xfffffe0006000000ULL;
	const uint64_t phys_base = 0x0000000100000000ULL;
	const uint64_t mem_size  = 0x01000000ULL;	/* 16 MiB is enough to test */
	const uint64_t entry_va  = virt_base + 0x4000ULL;
	const uint64_t kernel_end = virt_base + 0x10000ULL;
	const uint64_t adt_off = 0x400;
	const uint64_t adt_size = 64;

	size_t payload_size = 0x1000;
	uint8_t *payload = calloc(1, payload_size);
	bm_payload *p = (bm_payload *)(void *)payload;
	host_ctx ctx;
	bm_ops ops;
	bm_xnu_plan plan;
	char why[160];
	const uint64_t pa_of_va_base = phys_base - virt_base;

	CHECK(payload != NULL, "out of memory");
	if (!payload)
		return;

	memset(&ctx, 0, sizeof(ctx));
	ctx.window_base = phys_base;
	ctx.window_size = mem_size;

	memcpy(p->magic, BM_PAYLOAD_MAGIC, 8);
	p->version = 1;
	p->nsegs = 1;
	p->virt_base = virt_base;
	p->entry_va = entry_va;
	p->adt_off = adt_off;
	p->adt_size = adt_size;
	p->kernel_end = kernel_end;
	p->phys_base = phys_base;
	p->mem_size = mem_size;
	snprintf(p->cmdline, sizeof(p->cmdline), "debug=0xc cpus=1 rd=ufsroot0");

	p->segs[0].vmaddr = virt_base;
	p->segs[0].vmsize = 0x10000;
	p->segs[0].file_off = 0x800;
	p->segs[0].file_size = 0x100;
	memset(payload + 0x800, 0xAB, 0x100);

	memset(&ops, 0, sizeof(ops));
	ops.alloc_at = host_alloc_at;
	ops.copy = host_copy;
	ops.zero = host_zero;
	ops.jump = host_jump;
	ops.log = host_log;

	/* A payload that is too short must be rejected. */
	CHECK(bm_payload_check(payload, 16, why, sizeof(why)) != 0,
	      "a truncated payload was accepted");
	/* A payload with the wrong magic must be rejected. */
	{
		uint8_t saved[8];
		memcpy(saved, p->magic, 8);
		memcpy(p->magic, "NOTAPAYL", 8);
		CHECK(bm_payload_check(payload, payload_size, why, sizeof(why)) != 0,
		      "a payload with the wrong magic was accepted");
		memcpy(p->magic, saved, 8);
	}

	CHECK(bm_xnu_boot(&ops, &ctx, payload, payload_size, &plan, why,
			  sizeof(why)) == 0, "the hand-off failed: %s", why);
	CHECK(ctx.jumped, "the hand-off did not jump");
	CHECK(plan.pa_of_va_base == pa_of_va_base, "pa offset is 0x%llx",
	      (unsigned long long)plan.pa_of_va_base);
	CHECK(plan.entry_pa == entry_va + pa_of_va_base, "entry pa is 0x%llx",
	      (unsigned long long)plan.entry_pa);
	CHECK(plan.adt_pa == kernel_end + pa_of_va_base, "ADT pa is 0x%llx",
	      (unsigned long long)plan.adt_pa);
	CHECK(plan.boot_args_pa == ((plan.adt_pa + adt_size + BM_PAGE_16K - 1) &
				     ~(uint64_t)(BM_PAGE_16K - 1)),
	      "boot_args pa is 0x%llx", (unsigned long long)plan.boot_args_pa);
	CHECK((plan.boot_args_pa & (BM_PAGE_16K - 1)) == 0,
	      "boot_args is not 16K aligned");
	CHECK(plan.top_of_kernel_data == plan.boot_args_pa + BM_PAGE_16K,
	      "top of kernel data is 0x%llx",
	      (unsigned long long)plan.top_of_kernel_data);

	/* The kernel image must have been copied to the right place. */
	CHECK(ctx.window != NULL, "the window was not allocated");
	if (ctx.window) {
		const bm_boot_args *b =
			(const bm_boot_args *)(const void *)(ctx.window +
				(size_t)(plan.boot_args_pa - phys_base));

		CHECK(b->Revision == 2 && b->Version == 2,
		      "boot_args revision %u version %u", b->Revision, b->Version);
		CHECK(b->physBase == phys_base, "boot_args physBase 0x%llx",
		      (unsigned long long)b->physBase);
		CHECK(b->memSize == mem_size, "boot_args memSize 0x%llx",
		      (unsigned long long)b->memSize);
		CHECK(b->topOfKernelData == plan.top_of_kernel_data,
		      "boot_args topOfKernelData 0x%llx",
		      (unsigned long long)b->topOfKernelData);
		CHECK(b->Video.v_baseAddr == BM_FB_BASE, "boot_args framebuffer 0x%llx",
		      (unsigned long long)b->Video.v_baseAddr);
		CHECK(b->Video.v_width == BM_FB_WIDTH && b->Video.v_height == BM_FB_HEIGHT,
		      "boot_args framebuffer is %llux%llu",
		      (unsigned long long)b->Video.v_width,
		      (unsigned long long)b->Video.v_height);
		CHECK(b->Video.v_rowBytes == BM_FB_STRIDE, "boot_args rowBytes %llu",
		      (unsigned long long)b->Video.v_rowBytes);
		CHECK(b->Video.v_depth == BM_FB_DEPTH, "boot_args depth %llu",
		      (unsigned long long)b->Video.v_depth);
		CHECK(b->deviceTreeP == plan.adt_pa - pa_of_va_base,
		      "boot_args deviceTreeP 0x%llx",
		      (unsigned long long)b->deviceTreeP);
		CHECK(b->deviceTreeLength == adt_size,
		      "boot_args deviceTreeLength %u", b->deviceTreeLength);
		CHECK(!strcmp(b->CommandLine, "debug=0xc cpus=1 rd=ufsroot0"),
		      "boot_args command line '%s'", b->CommandLine);
		CHECK(b->memSizeActual == mem_size, "boot_args memSizeActual 0x%llx",
		      (unsigned long long)b->memSizeActual);

		/* The kernel segment must be at the window base. */
		CHECK(ctx.window[0] == 0xAB && ctx.window[0xff] == 0xAB,
		      "the kernel segment was not copied");
		/* The ADT must be just behind the kernel image. */
		CHECK(ctx.window[(size_t)(plan.adt_pa - phys_base)] == 0x00,
		      "the ADT was not copied");
	}
	printf("hand-off log:\n%s", ctx.log);

	free(ctx.window);
	free(payload);
}

/* ------------------------------------------------------------------ */
/* 4. the device tree, against the real one from the phone             */
/* ------------------------------------------------------------------ */

static void *read_file (const char *path, size_t *size)
{
	FILE  *f = fopen (path, "rb");
	void  *data;
	long   len;

	if (!f) {
		return NULL;
	}
	fseek (f, 0, SEEK_END);
	len = ftell (f);
	fseek (f, 0, SEEK_SET);
	data = malloc ((size_t)len + 1);
	if (data && fread (data, 1, (size_t)len, f) != (size_t)len) {
		free (data);
		data = NULL;
	}
	fclose (f);
	if (data) {
		*size = (size_t)len;
	}
	return data;
}

static void test_fdt (const char *dtb_path)
{
	void   *dtb;
	size_t  len = 0;
	unsigned size = 0;
	long    off;

	dtb = read_file (dtb_path, &len);
	CHECK (dtb != NULL, "cannot read %s", dtb_path);
	if (!dtb) {
		return;
	}

	/* The tree the phone booted with must have the ramdisk pointers the
	 * Android entry has to patch. */
	off = bm_fdt_find (dtb, len, "/chosen", "linux,initrd-start", &size);
	CHECK (off >= 0, "/chosen/linux,initrd-start is missing from %s", dtb_path);
	CHECK (size == 8, "linux,initrd-start is %u bytes, expected 8", size);

	off = bm_fdt_find (dtb, len, "/chosen", "linux,initrd-end", &size);
	CHECK (off >= 0, "/chosen/linux,initrd-end is missing");
	CHECK (size == 8, "linux,initrd-end is %u bytes, expected 8", size);

	/* Patch them and read them back. */
	CHECK (bm_fdt_set_u64 (dtb, len, "/chosen", "linux,initrd-start",
			       0x1122334455667788ULL) == 0,
	       "the ramdisk start could not be patched");
	CHECK (bm_fdt_set_u64 (dtb, len, "/chosen", "linux,initrd-end",
			       0x99AABBCCDDEEFF00ULL) == 0,
	       "the ramdisk end could not be patched");

	off = bm_fdt_find (dtb, len, "/chosen", "linux,initrd-start", &size);
	CHECK (off >= 0, "the property disappeared");
	{
		uint64_t value = 0;

		for (int i = 0; i < 8; i++) {
			value = (value << 8) | ((uint8_t *)dtb)[off + i];
		}
		CHECK (value == 0x1122334455667788ULL,
		       "the patched value is 0x%llx",
		       (unsigned long long)value);
	}

	/* A property that does not exist must be reported, not invented. */
	CHECK (bm_fdt_set_u64 (dtb, len, "/chosen", "linux,not-here", 1) != 0,
	       "a missing property was patched");

	free (dtb);
}

/* ------------------------------------------------------------------ */
/* 5. the Android boot image, against the real one from the phone      */
/* ------------------------------------------------------------------ */

static void test_android (const char *boot_path)
{
	void             *image;
	size_t            len = 0;
	bm_android_image  img;
	char              why[160];

	image = read_file (boot_path, &len);
	CHECK (image != NULL, "cannot read %s", boot_path);
	if (!image) {
		return;
	}

	CHECK (bm_android_parse (image, len, &img, why, sizeof (why)) == 0,
	       "the stock boot image did not parse: %s", why);
	printf("  kernel      %llu bytes at 0x%llx\n",
	       (unsigned long long)img.kernel_size,
	       (unsigned long long)img.kernel_off);
	printf("  ramdisk     %llu bytes at 0x%llx\n",
	       (unsigned long long)img.ramdisk_size,
	       (unsigned long long)img.ramdisk_off);
	printf("  cmdline     %.80s\n", img.cmdline);

	CHECK (img.header_version == 3, "header version %u", img.header_version);
	CHECK (img.kernel_size > 0, "the kernel size is zero");
	CHECK (img.ramdisk_size > 0, "the ramdisk size is zero");
	CHECK (img.ramdisk_off > img.kernel_off, "the ramdisk is before the kernel");

	free (image);
}

/* The entry loader, with the reader standing in for the volume. */
struct served {
	const char *path;	/* NULL ends the table; a NULL text marks an unreadable file */
	const char *text;
};

static size_t serve (void *ctx, const char *path, char *buf, size_t len)
{
	const struct served *files = ctx;
	size_t n;

	for (; files->path; files++) {
		if (strcmp (files->path, path))
			continue;
		if (files->text == NULL)
			return (size_t)-1;
		n = strlen (files->text);
		if (n > len)
			n = len;
		memcpy (buf, files->text, n);
		return n;
	}
	return (size_t)-1;
}

static size_t read_from_disk (void *ctx, const char *path, char *buf, size_t len)
{
	char full[600];
	FILE *f;
	size_t n;

	/* On the volume the files in esp/ live under /bootmgr. */
	if (!strncmp (path, "bootmgr/", 8))
		path += 8;
	snprintf (full, sizeof (full), "%s/%s", (const char *)ctx, path);
	f = fopen (full, "rb");
	if (!f)
		return (size_t)-1;
	n = fread (buf, 1, len, f);
	fclose (f);
	return n;
}

static void test_entry_loader (const char *esp_dir)
{
	/* What a directory read answers with: the dot entries, the files, and
	 * something that is not an entry. */
	char names[8][BM_NAME_MAX];
	size_t count;
	BmConfig cfg;
	char why[BM_STATUS_MAX];
	char err[128];
	int added;
	static const struct served files[] = {
		{ "bootmgr/entries/android.conf",
		  "id = android\r\nname = Android (stock)\r\ntype = android-boot-img\r\n"
		  "image = /images/boot-stock.img\r\n" },
		/* No id: the file name is used. */
		{ "bootmgr/entries/TWRP.CONF", "name = TWRP (recovery)\ntype = android-boot-img\n" },
		/* A broken file is skipped, and so is one without a type. */
		{ "bootmgr/entries/broken.conf", "name = x\nthis is not a pair\n" },
		{ "bootmgr/entries/notype.conf", "name = x\nimage = /x\n" },
		{ "bootmgr/entries/gone.conf", NULL },
		{ NULL, NULL }
	};

	memset (&cfg, 0, sizeof (cfg));
	memset (names, 0, sizeof (names));
	strcpy (names[0], ".");
	strcpy (names[1], "..");
	strcpy (names[2], "android.conf");
	strcpy (names[3], "TWRP.CONF");
	strcpy (names[4], "readme.txt");
	strcpy (names[5], "broken.conf");
	strcpy (names[6], "notype.conf");
	strcpy (names[7], "gone.conf");
	count = 8;

	/* The reader is asked for the directory and the file name as they
	 * are, joined with one slash -- the path the phone built was once
	 * something else entirely. */
	added = bm_config_load_entries (&cfg, "bootmgr/entries", names, count,
					serve, (void *)files, why, sizeof (why));
	CHECK (added == 2 && cfg.count == 2, "%d entries loaded, expected 2 (%s)",
	       added, why);
	CHECK (!strcmp (cfg.entries[0].id, "android"), "entry 0 id '%s'",
	       cfg.entries[0].id);
	CHECK (!strcmp (cfg.entries[0].name, "Android (stock)"), "entry 0 name '%s'",
	       cfg.entries[0].name);
	CHECK (!strcmp (cfg.entries[0].image, "/images/boot-stock.img"),
	       "entry 0 image '%s'", cfg.entries[0].image);
	CHECK (cfg.entries[0].type == BM_TYPE_ANDROID_BOOT_IMG, "entry 0 type %d",
	       cfg.entries[0].type);
	CHECK (!strcmp (cfg.entries[1].id, "TWRP"), "entry 1 id '%s' (from TWRP.CONF)",
	       cfg.entries[1].id);
	CHECK (!strcmp (cfg.entries[1].name, "TWRP (recovery)"), "entry 1 name '%s'",
	       cfg.entries[1].name);

	/* When nothing loads, the reason says which file and why. */
	memset (&cfg, 0, sizeof (cfg));
	strcpy (names[2], "gone.conf");
	strcpy (names[3], "broken.conf");
	why[0] = 0;
	added = bm_config_load_entries (&cfg, "bootmgr/entries", names, count,
					serve, (void *)files, why, sizeof (why));
	CHECK (added == 0 && cfg.count == 0, "%d entries loaded from broken files",
	       added);
	CHECK (strstr (why, "bootmgr/entries/gone.conf") != NULL &&
	       strstr (why, "cannot read") != NULL, "the reason is '%s'", why);

	/* A listing with no .conf file at all. */
	memset (&cfg, 0, sizeof (cfg));
	strcpy (names[2], "readme2.txt");
	strcpy (names[3], "notes");
	strcpy (names[5], "NOTES.TXT");
	strcpy (names[6], "images");
	strcpy (names[7], "bootmgr.conf.bak");
	why[0] = 0;
	added = bm_config_load_entries (&cfg, "bootmgr/entries", names, count,
					serve, (void *)files, why, sizeof (why));
	CHECK (added == 0 && strstr (why, "no .conf files") != NULL,
	       "the reason is '%s'", why);

	/* The files that ship on the volume, read from disk as they are. */
	memset (&cfg, 0, sizeof (cfg));
	memset (names, 0, sizeof (names));
	strcpy (names[0], ".");
	strcpy (names[1], "..");
	strcpy (names[2], "android.conf");
	strcpy (names[3], "ios.conf");
	strcpy (names[4], "twrp.conf");
	count = 5;
	added = bm_config_load_entries (&cfg, "bootmgr/entries", names, count,
					read_from_disk, (void *)esp_dir, why,
					sizeof (why));
	CHECK (added == 3 && cfg.count == 3,
	       "%d shipped entries loaded, expected 3 (%s)", added, why);
	if (cfg.count != 3)
		return;
	CHECK (!strcmp (cfg.entries[0].id, "android") &&
	       !strcmp (cfg.entries[1].id, "ios-sweet") &&
	       !strcmp (cfg.entries[2].id, "twrp"),
	       "the shipped ids are '%s', '%s', '%s'", cfg.entries[0].id,
	       cfg.entries[1].id, cfg.entries[2].id);
	CHECK (cfg.entries[0].type == BM_TYPE_ANDROID_BOOT_IMG &&
	       cfg.entries[1].type == BM_TYPE_XNU_PAYLOAD &&
	       cfg.entries[2].type == BM_TYPE_ANDROID_BOOT_IMG,
	       "the shipped types are %d, %d, %d", cfg.entries[0].type,
	       cfg.entries[1].type, cfg.entries[2].type);
	CHECK (!strcmp (cfg.entries[1].image, "/images/ios-sweet.payload"),
	       "the iOS image is '%s'", cfg.entries[1].image);
	CHECK (strstr (cfg.entries[1].cmdline, "rd=ufsroot0") != NULL,
	       "the iOS command line is '%s'", cfg.entries[1].cmdline);

	/* What the countdown boots. "default = android" used to match no
	 * entry name and so fall through to whichever entry said
	 * "default = true" -- the iOS one, which has no payload on the
	 * volume yet. */
	{
		static const struct { const char *line; int want; } cases[] = {
			{ "default = android\ntimeout = 8\n", 0 },
			{ "default = ANDROID\n", 0 },
			{ "default = ios-sweet\n", 1 },
			{ "default = twrp\n", 2 },
			{ "default = TWRP (recovery)\n", 2 },
			{ "default = Android (stock)\n", 0 },
			{ "default = none\n", -1 },
			{ "default = nobody\n", 1 },	/* the flag still counts */
		};
		int flag = cfg.entries[1].is_default;

		/* The shipped iOS entry carries the flag. */
		cfg.entries[1].is_default = 1;
		for (size_t i = 0; i < sizeof (cases) / sizeof (cases[0]); i++) {
			memset (cfg.default_name, 0, sizeof (cfg.default_name));
			CHECK (bm_config_parse_global (cases[i].line,
						       strlen (cases[i].line), &cfg, err,
						       sizeof (err)) == 0, "case %zu: %s", i,
			       err);
			CHECK (bm_config_default_index (&cfg) == cases[i].want,
			       "case %zu ('%s'): the default is %d, expected %d", i,
			       cases[i].line, bm_config_default_index (&cfg),
			       cases[i].want);
		}
		cfg.entries[1].is_default = flag;
	}

	/* The shipped bootmgr.conf: nothing is started by itself. */
	{
		char path[600];
		void *text = NULL;
		size_t len = 0;

		snprintf (path, sizeof (path), "%s/bootmgr.conf", esp_dir);
		text = read_file (path, &len);
		CHECK (text != NULL, "cannot read %s", path);
		if (text) {
			CHECK (bm_config_parse_global (text, len, &cfg, err,
						      sizeof (err)) == 0,
			       "the shipped bootmgr.conf: %s", err);
			CHECK (cfg.timeout == 8, "the shipped timeout is %d", cfg.timeout);
			CHECK (bm_config_default_index (&cfg) < 0,
			       "the shipped configuration boots entry %d by itself",
			       bm_config_default_index (&cfg));
			free (text);
		}
	}
}

/* A stand-in for the phone's memory: the kernel, the ramdisk and the tree
 * are handed out from the bottom, the way the firmware hands out pages. */
struct ram {
	uint8_t *mem;
	uint64_t base, size, next;
	int failed;
	/* What the jump callback was given. */
	int jumped;
	uint64_t entry, dtb;
};

static int ram_alloc (void *vctx, uint64_t size, uint64_t align, uint64_t *addr)
{
	struct ram *r = vctx;
	uint64_t at = (r->next + align - 1) & ~(align - 1);

	if (at < r->next || at - r->base + size > r->size) {
		r->failed++;
		return 0;
	}
	r->next = at + size;
	*addr = at;
	return 1;
}

static void *ram_at (struct ram *r, uint64_t addr, uint64_t n)
{
	if (addr < r->base || addr - r->base + n > r->size)
		return NULL;
	return r->mem + (addr - r->base);
}

static int ram_bad;
static void ram_copy (void *vctx, void *dst, const void *src, uint64_t n)
{
	void *p = ram_at (vctx, (uint64_t)(uintptr_t)dst, n);

	if (!p) {
		ram_bad++;
		return;
	}
	memcpy (p, src, (size_t)n);
}

static void ram_zero (void *vctx, void *dst, uint64_t n)
{
	void *p = ram_at (vctx, (uint64_t)(uintptr_t)dst, n);

	if (!p) {
		ram_bad++;
		return;
	}
	memset (p, 0, (size_t)n);
}

static void ram_jump (void *vctx, uint64_t entry, uint64_t dtb)
{
	struct ram *r = vctx;

	r->jumped = 1;
	r->entry = entry;
	r->dtb = dtb;
}

static void no_log (void *vctx, const char *msg)
{
	(void)vctx;
	(void)msg;
}

static uint64_t big64 (const uint8_t *p)
{
	uint64_t v = 0;

	for (int i = 0; i < 8; i++)
		v = (v << 8) | p[i];
	return v;
}

static long find_u64 (const uint8_t *fdt, size_t len, const char *path,
		      const char *prop, uint64_t *value)
{
	unsigned size = 0;
	long off = bm_fdt_find (fdt, len, path, prop, &size);

	if (off < 0 || size != 8)
		return -1;
	*value = big64 (fdt + off);
	return 0;
}

/* Run the Android hand-off against a real image from the phone and check
 * everything the kernel would find. */
static void test_android_boot (const char *image_path, const char *dtb_path,
			       uint32_t want_version)
{
	void *image = NULL, *dtb = NULL, *probe = NULL;
	size_t image_len = 0, dtb_len = 0;
	bm_android_ops ops;
	struct ram ram;
	char why[256];
	bm_android_image img;
	uint64_t kernel_pa, ramdisk_pa = 0, value;
	int rc;

	memset (&ram, 0, sizeof (ram));
	image = read_file (image_path, &image_len);
	dtb = read_file (dtb_path, &dtb_len);
	CHECK (image != NULL && dtb != NULL, "cannot read %s", image_path);
	if (!image || !dtb)
		goto out;

	CHECK (bm_android_parse (image, image_len, &img, why, sizeof (why)) == 0,
	       "%s does not parse: %s", image_path, why);
	CHECK (img.header_version == want_version, "%s: header version %u, expected %u",
	       image_path, img.header_version, want_version);
	CHECK (img.page_size == 4096, "%s: page size %u", image_path, img.page_size);
	CHECK (img.ramdisk_size > 0, "%s: no ramdisk", image_path);

	/* The reader on the phone only has the first page and 64 bytes in
	 * memory, and passes the file's size as the length. */
	probe = calloc (1, img.page_size + 64);
	CHECK (probe != NULL, "out of memory");
	if (probe) {
		memcpy (probe, image, img.page_size + 64);
		CHECK (bm_android_parse (probe, image_len, &img, why, sizeof (why)) == 0,
		       "%s does not parse from its first page: %s", image_path, why);
		free (probe);
	}
	CHECK (img.text_offset == 0x80000, "%s: text offset 0x%llx", image_path,
	       (unsigned long long)img.text_offset);
	CHECK (img.image_size > img.kernel_size, "%s: in-memory size %llu, file %llu",
	       image_path, (unsigned long long)img.image_size,
	       (unsigned long long)img.kernel_size);

	memset (&ram, 0, sizeof (ram));
	ram.size = 256ULL * 1024 * 1024;
	ram.base = 0xA0B00000ULL;	/* where this phone's firmware keeps its heap */
	ram.next = ram.base;
	ram.mem = malloc ((size_t)ram.size);
	CHECK (ram.mem != NULL, "out of memory");
	if (!ram.mem)
		goto out;
	memset (ram.mem, 0xEE, (size_t)ram.size);

	memset (&ops, 0, sizeof (ops));
	ops.alloc_aligned = ram_alloc;
	ops.copy = ram_copy;
	ops.zero = ram_zero;
	ops.jump = ram_jump;
	ops.log = no_log;
	why[0] = 0;

	rc = bm_android_boot (&ops, &ram, image, image_len, dtb, dtb_len, why, sizeof (why));
	CHECK (rc == 0 && ram.jumped, "the hand-off failed: %s", why);
	CHECK (!ram_bad && !ram.failed, "a copy or an allocation went wrong");
	if (!ram.jumped)
		goto out;

	/* The kernel sits where its Image header asks: text_offset past a
	 * 2 MiB boundary, at the address we jump to. */
	kernel_pa = ram.entry;
	CHECK ((kernel_pa & (BM_ANDROID_ALIGN - 1)) == img.text_offset,
	       "the kernel is at 0x%llx, which is 0x%llx past a 2 MiB boundary",
	       (unsigned long long)kernel_pa,
	       (unsigned long long)(kernel_pa & (BM_ANDROID_ALIGN - 1)));
	CHECK (kernel_pa >= ram.base && kernel_pa - ram.base < ram.size,
	       "the kernel is at 0x%llx, outside RAM", (unsigned long long)kernel_pa);
	{
		uint8_t *k = ram_at (&ram, kernel_pa, img.image_size);

		CHECK (k != NULL, "the kernel's memory is not all there");
		if (k) {
			const uint8_t *file = (const uint8_t *)image + img.kernel_off;

			CHECK (memcmp (k, file, 4096) == 0 &&
			       k[img.kernel_size - 1] == file[img.kernel_size - 1],
			       "the kernel was not copied to where we jump");
			/* What the kernel grows into starts out clear. */
			CHECK (k[img.kernel_size] == 0 && k[img.image_size - 1] == 0,
			       "the memory behind the kernel image is not clear");
		}
	}

	/* The tree is the first argument, and its ramdisk pointers lead to
	 * the ramdisk. The caller's copy is left alone. */
	CHECK ((ram.dtb & 0xFFF) == 0, "the tree is at 0x%llx, not page aligned",
	       (unsigned long long)ram.dtb);
	{
		uint8_t *tree = ram_at (&ram, ram.dtb, dtb_len);
		uint8_t *r;

		CHECK (tree != NULL && memcmp (tree, dtb, 64) == 0, "the tree was not copied");
		CHECK (find_u64 (tree, dtb_len, "/chosen", "linux,initrd-start", &ramdisk_pa) == 0,
		       "the copied tree has no initrd start");
		CHECK (find_u64 (tree, dtb_len, "/chosen", "linux,initrd-end", &value) == 0 &&
		       value == ramdisk_pa + img.ramdisk_size,
		       "initrd-end is 0x%llx, expected 0x%llx", (unsigned long long)value,
		       (unsigned long long)(ramdisk_pa + img.ramdisk_size));
		CHECK (find_u64 (dtb, dtb_len, "/chosen", "linux,initrd-start", &value) == 0 &&
		       value == ramdisk_pa, "the caller's tree was not patched (initrd-start 0x%llx)",
		       (unsigned long long)value);
		/* The kernel gets that patched tree, all of it. */
		CHECK (memcmp (tree, dtb, dtb_len) == 0, "the copied tree differs from the patched one");
		r = ram_at (&ram, ramdisk_pa, img.ramdisk_size);
		CHECK (r != NULL && memcmp (r, (const uint8_t *)image + img.ramdisk_off,
					   img.ramdisk_size) == 0,
		       "the ramdisk was not copied");
		/* The ramdisk is not inside the kernel. */
		CHECK (ramdisk_pa + img.ramdisk_size <= kernel_pa ||
		       ramdisk_pa >= kernel_pa + img.image_size,
		       "the ramdisk (0x%llx) overlaps the kernel (0x%llx)",
		       (unsigned long long)ramdisk_pa, (unsigned long long)kernel_pa);
	}

	/* Not enough memory is reported, not ignored. */
	free (ram.mem);
	ram.mem = malloc (8ULL * 1024 * 1024);
	ram.size = 8ULL * 1024 * 1024;
	ram.next = ram.base;
	if (ram.mem) {
		ram.jumped = 0;
		why[0] = 0;
		rc = bm_android_boot (&ops, &ram, image, image_len, dtb, dtb_len, why, sizeof (why));
		CHECK (rc != 0 && !ram.jumped, "the hand-off went ahead without memory");
		CHECK (strstr (why, "could not get") != NULL, "the reason is '%s'", why);
	}
	ram_bad = 0;

	/* A header the loader does not know is refused, by name. */
	{
		uint32_t zero = 0;

		memcpy ((uint8_t *)image + 40, &zero, 4);
		CHECK (bm_android_parse (image, image_len, &img, why, sizeof (why)) != 0 &&
		       strstr (why, "header version") != NULL,
		       "a version 0 image was accepted (%s)", why);
	}

out:
	free (ram.mem);
	free (image);
	free (dtb);
}

int main (int argc, char **argv)
{
	const char *dtb = (argc > 1) ? argv[1]
		: "../../../../backup/a52s-backup/a52s.dtb";
	const char *boot = (argc > 2) ? argv[2]
		: "../../../../backup/a52s-backup/boot.img";
	const char *recovery = (argc > 3) ? argv[3]
		: "../../../../backup/a52s-backup/recovery.img";
	/* The test runs in host/build: the shipped files are two levels up. */
	const char *esp_dir = (argc > 4) ? argv[4] : "../../esp";

	setvbuf (stdout, NULL, _IONBF, 0);
	printf ("== boot manager core test ==\n");
	test_format ();
	test_config ();
	test_entry_loader (esp_dir);
	test_menu ();
	test_payload ();
	printf ("== the real device artifacts ==\n");
	test_fdt (dtb);
	test_android (boot);
	printf ("-- the Android hand-off, against the phone's own images --\n");
	test_android_boot (boot, dtb, 3);
	test_android_boot (recovery, dtb, 2);
	if (failures) {
		printf ("\n%d FAILURES\n", failures);
		return 1;
	}
	printf ("\nall checks passed\n");
	return 0;
}
