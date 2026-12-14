/*
 * bm_payload.c — the ios-sweet "SWEETXNU" payload and the XNU hand-off.
 *
 * Portable port of uefi-selector/shim/loader.c. See bm_payload.h for the
 * payload layout and for why the boot_args ABI is the iOS 16 one.
 */
#include "bm_payload.h"

#include "bm_format.h"
#include <string.h>

_Static_assert(__builtin_offsetof(bm_boot_args, Video) == 40, "boot_args layout");
_Static_assert(__builtin_offsetof(bm_boot_args, CommandLine) == 108, "boot_args layout");
_Static_assert(__builtin_offsetof(bm_boot_args, deviceTreeP) == 96, "boot_args layout");
_Static_assert(sizeof(bm_boot_args) == 736, "boot_args layout");
_Static_assert(__builtin_offsetof(bm_payload, segs) == 0x2a8, "payload header layout");

int bm_payload_check(const void *data, size_t len, char *why, size_t whylen)
{
	const bm_payload *p = data;
	uint64_t need;

	if (why && whylen)
		why[0] = 0;
	if (!data || len < sizeof(bm_payload)) {
		if (why && whylen)
			bm_snprintf (why, whylen, "payload shorter than its header");
		return -1;
	}
	if (memcmp(p->magic, BM_PAYLOAD_MAGIC, 8) != 0) {
		if (why && whylen)
			bm_snprintf (why, whylen, "not a SWEETXNU payload");
		return -1;
	}
	if (p->version != BM_PAYLOAD_VERSION) {
		if (why && whylen)
			bm_snprintf (why, whylen, "payload version %u, expected %u",
				 p->version, BM_PAYLOAD_VERSION);
		return -1;
	}
	if (p->nsegs == 0 || p->nsegs > 4096) {
		if (why && whylen)
			bm_snprintf (why, whylen, "implausible segment count %u", p->nsegs);
		return -1;
	}

	/* The segment table, the ADT and the kernel image must all fit. */
	need = (uint64_t)sizeof(bm_payload) +
	       (uint64_t)p->nsegs * sizeof(bm_payload_seg);
	if (need > len) {
		if (why && whylen)
			bm_snprintf (why, whylen, "segment table does not fit");
		return -1;
	}
	for (uint32_t i = 0; i < p->nsegs; i++) {
		const bm_payload_seg *s = &p->segs[i];
		if (s->file_size && (s->file_off > len || s->file_size > len - s->file_off)) {
			if (why && whylen)
				bm_snprintf (why, whylen, "segment %u runs past the payload", i);
			return -1;
		}
	}
	if (p->adt_off > len || p->adt_size > len - p->adt_off) {
		if (why && whylen)
			bm_snprintf (why, whylen, "the ADT runs past the payload");
		return -1;
	}
	/* A physical address and a virtual one are different things and are
	 * not compared: on the A52s the kernel's physical base is 0x100000000
	 * and its virtual base 0xfffffe0006000000, so "phys_base must not be
	 * below virt_base" (a check that stood here until build #67) refused
	 * every real payload. What must hold is that there is a window and an
	 * image to put in it. */
	if (p->mem_size == 0) {
		if (why && whylen)
			bm_snprintf (why, whylen, "mem_size is zero");
		return -1;
	}
	if (p->kernel_end <= p->virt_base) {
		if (why && whylen)
			bm_snprintf (why, whylen, "the kernel image is empty");
		return -1;
	}
	return 0;
}

int bm_xnu_boot(const bm_ops *ops, void *ctx, const void *data, size_t len,
		bm_xnu_plan *plan, char *why, size_t whylen)
{
	const bm_payload *p = data;
	bm_xnu_plan local;
	char msg[160];
	uint64_t pa_of_va_base;
	uint64_t adt_pa, ba_pa, top, entry_pa;
	uint64_t window_base, window_size;

	if (!ops || !ops->alloc_at || !ops->copy || !ops->zero || !ops->jump) {
		if (why && whylen)
			bm_snprintf (why, whylen, "incomplete platform operations");
		return -1;
	}
	if (bm_payload_check(data, len, why, whylen))
		return -1;

	if (!plan)
		plan = &local;
	memset(plan, 0, sizeof(*plan));

	pa_of_va_base = p->phys_base - p->virt_base;
	plan->pa_of_va_base = pa_of_va_base;
	plan->nsegs = p->nsegs;

	/*
	 * The kernel window is the payload's own phys_base .. phys_base+mem_size.
	 * The bare-metal shim inherits this memory from ABL; under UEFI we have
	 * to ask for it explicitly, at exactly that physical address, because the
	 * kernel's virtual mapping depends on it.
	 */
	window_base = p->phys_base;
	window_size = p->mem_size;
	plan->window_base = window_base;
	plan->window_size = window_size;

	/* The kernel image must not reach past the window. */
	if (p->kernel_end > p->virt_base + window_size) {
		if (why && whylen)
			bm_snprintf (why, whylen, "the kernel image does not fit the window");
		return -1;
	}

	bm_snprintf (msg, sizeof(msg), "allocating %llu MiB at 0x%llx",
		 (unsigned long long)(window_size / (1024 * 1024)),
		 (unsigned long long)window_base);
	ops->log(ctx, msg);

	if (!ops->alloc_at(ctx, window_base, window_size)) {
		if (why && whylen)
			bm_snprintf (why, whylen,
				 "could not allocate the kernel window at 0x%llx",
				 (unsigned long long)window_base);
		return -1;
	}

	/* Copy the kernel segments to their physical addresses. */
	for (uint32_t i = 0; i < p->nsegs; i++) {
		const bm_payload_seg *s = &p->segs[i];
		uint64_t dst = s->vmaddr + pa_of_va_base;

		if (dst < window_base || dst + s->vmsize > window_base + window_size) {
			if (why && whylen)
				bm_snprintf (why, whylen, "segment %u falls outside the window", i);
			return -1;
		}
		if (s->file_size)
			ops->copy(ctx, (void *)(uintptr_t)dst,
				  (const uint8_t *)data + s->file_off, s->file_size);
		if (s->vmsize > s->file_size)
			ops->zero(ctx, (void *)(uintptr_t)(dst + s->file_size),
				  s->vmsize - s->file_size);
	}

	/* The ADT and the boot_args live behind the kernel image. */
	adt_pa = p->kernel_end + pa_of_va_base;
	ba_pa = (adt_pa + p->adt_size + BM_PAGE_16K - 1) & ~(uint64_t)(BM_PAGE_16K - 1);
	top = ba_pa + BM_PAGE_16K;

	if (ba_pa < window_base || top > window_base + window_size) {
		if (why && whylen)
			bm_snprintf (why, whylen, "the ADT and boot_args do not fit the window");
		return -1;
	}

	ops->copy(ctx, (void *)(uintptr_t)adt_pa, (const uint8_t *)data + p->adt_off,
		  p->adt_size);
	ops->zero(ctx, (void *)(uintptr_t)ba_pa, BM_PAGE_16K);

	plan->adt_pa = adt_pa;
	plan->boot_args_pa = ba_pa;
	plan->top_of_kernel_data = top;

	/*
	 * The boot_args are built in a local buffer and copied out through the
	 * platform operations. Writing them through their final address would
	 * be fine on the phone, but it would be a wild pointer anywhere the
	 * address is not real memory -- which is exactly what the host test is.
	 */
	{
		bm_boot_args local;

		memset(&local, 0, sizeof(local));
		local.Revision = 2;
		local.Version = 2;
		local.virtBase = p->virt_base;
		local.physBase = p->phys_base;
		local.memSize = p->mem_size;
		local.topOfKernelData = top;
		local.Video.v_baseAddr = BM_FB_BASE;
		local.Video.v_display = 1;
		local.Video.v_rowBytes = BM_FB_STRIDE;
		local.Video.v_width = BM_FB_WIDTH;
		local.Video.v_height = BM_FB_HEIGHT;
		local.Video.v_depth = BM_FB_DEPTH;
		/* XNU reads the device tree with the MMU on, so this is a
		 * virtual address: the ADT's physical address minus the
		 * window's virtual-to-physical offset. */
		local.deviceTreeP = adt_pa - pa_of_va_base;
		local.deviceTreeLength = (uint32_t)p->adt_size;
		memcpy(local.CommandLine, p->cmdline, BM_BOOT_LINE_LENGTH);
		local.CommandLine[BM_BOOT_LINE_LENGTH - 1] = 0;
		local.memSizeActual = p->mem_size;

		ops->copy(ctx, (void *)(uintptr_t)ba_pa, &local, sizeof(local));
	}

	entry_pa = p->entry_va + pa_of_va_base;
	plan->entry_pa = entry_pa;

	bm_snprintf (msg, sizeof(msg), "XNU entry 0x%llx, boot_args 0x%llx, ADT 0x%llx",
		 (unsigned long long)entry_pa, (unsigned long long)ba_pa,
		 (unsigned long long)adt_pa);
	ops->log(ctx, msg);

	/* Everything we wrote has to reach memory before the kernel reads it:
	 * the hand-off turns the MMU off, so the data cache lines have to be
	 * written back first. Only the head of the window was written, so only
	 * that has to be flushed. */
	if (ops->flush)
		ops->flush(ctx, window_base, top - window_base);

	ops->jump(ctx, entry_pa, ba_pa);
	return 0;			/* not reached */
}
