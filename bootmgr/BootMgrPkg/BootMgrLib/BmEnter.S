/*
 * BmEnter.S — the hand-off from UEFI to a kernel.
 *
 * The kernel is entered the way Apple's own XNU expects it: with the MMU off,
 * the caches clean and x0 holding the physical address of the boot_args (for
 * XNU) or of the device tree (for Linux).
 *
 * The sequence follows the one the working SM7325 XNU port uses (UniXNU's
 * DarwinBoot): mask the interrupts, write back the data cache lines of the
 * range that was just written, invalidate the instruction cache, clear the
 * MMU enable bits in SCTLR_EL1, invalidate the TLB and branch.
 *
 * x0 = the first argument (boot_args or the device tree), physical address
 * x1 = the kernel entry, physical address
 * x2 = the address of the range to flush
 * x3 = its length in bytes
 */

#include <AsmMacroLib.h>

// x0=base, x1=size: write back and drop the data cache lines of a mapped range.
ASM_FUNC(BmFlush)
	cbz	x1, 2f
	add	x1, x0, x1
	mrs	x2, ctr_el0
	ubfx	x2, x2, #16, #4		// DminLine
	mov	x3, #4
	lsl	x2, x3, x2
	sub	x3, x2, #1
	bic	x0, x0, x3
1:
	dc	civac, x0
	add	x0, x0, x2
	cmp	x0, x1
	b.lo	1b
	dsb	sy
2:
	ret

// Which exception level the firmware runs at, and the registers that
// decide what a kernel may touch once it has been entered. The EL2
// registers are read only at EL2: reading them at EL1 is undefined, and
// an access to the virtual timer's registers is undefined at EL2 unless
// HCR_EL2.E2H is set -- either would explain a kernel that crashes on
// its first timer instruction.
// x0..x3 = where to store CurrentEL (1 or 2), HCR_EL2, CNTHCTL_EL2 and
// SCTLR_EL2 (at EL2) or SCTLR_EL1 (at EL1). The EL2 registers are left zero
// at EL1, where they cannot be read. The values travel in x4-x7, because
// x0-x3 hold the caller's pointers (build #69 read them as if they were
// the results and logged a stack address as the exception level).
ASM_FUNC(BmElState)
	mrs	x4, CurrentEL
	lsr	x4, x4, #2
	mov	x5, xzr
	mov	x6, xzr
	cmp	x4, #2
	b.ne	1f
	mrs	x5, hcr_el2
	mrs	x6, cnthctl_el2
	mrs	x7, sctlr_el2
	b	2f
1:
	mrs	x7, sctlr_el1
2:
	str	x4, [x0]
	str	x5, [x1]
	str	x6, [x2]
	str	x7, [x3]
	ret

ASM_FUNC(BmEnter)
	msr	daifset, #15

	// x0-x3 are argument and scratch registers, and the call below uses
	// all four of them. What the kernel needs therefore goes into
	// callee-saved registers first. (Branching to x1 after the call
	// jumped to wherever BmFlush had left it -- to address 0 for the XNU
	// hand-off, whose flush range is empty.)
	mov	x19, x0			// the first argument: boot_args or the device tree
	mov	x20, x1			// the kernel entry

	// Write back the data cache lines of [x2, x2 + x3).
	mov	x0, x2
	mov	x1, x3
	bl	BmFlush

	mov	x0, x19
	mov	x16, x20

	ic	iallu
	dsb	sy
	isb

	// Turn the MMU off: clear M (bit 0), C (bit 2) and I (bit 12).
	mrs	x4, sctlr_el1
	bic	x4, x4, #1
	bic	x4, x4, #4
	bic	x4, x4, #0x1000
	msr	sctlr_el1, x4
	isb
	tlbi	vmalle1
	dsb	sy
	isb

	// x0 holds the first argument. The Linux boot protocol wants the
	// other argument registers clear, so the entry travels in x16, a
	// register the kernel does not expect anything in.
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	br	x16
