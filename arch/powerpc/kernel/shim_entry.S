/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Virtual-mode shim entry for HRMOR direct boot.
 *
 * Jumped to from start_initialization_book3s with the MMU off (HV, IR=DR=0)
 * and LR = the real-mode return address.  We are executing at a low
 * (bit 63 clear) EA that HRMOR relocates into the firmware-provided window,
 * and the kernel has not been relocated yet, so nothing here may go through
 * the TOC or any other link-time 0xC000... address: everything is PC-relative.
 *
 * shim_setup() (shim.c) builds a minimal radix tree mapping
 * 0xC000... + n -> HRMOR + n, and switches the MMU model to radix.  We then
 * rfid to the 0xC000... alias of the return address with IR|DR on.
 *
 * Clobbers r0, r1, r3-r12, r24, LR, CTR, SRR0/1.  Preserves r25-r31.
 */
#include <asm/page.h>
#include <asm/ppc_asm.h>
#include <asm/reg.h>

#include "shim.h"

	.section ".text"
_GLOBAL(shim_enter)
	mflr	r24				/* real-mode return address */
	/* r2 is the pc-relative (low EA) TOC set up by relative_toc */
	addis	r3,r2,shim_mem@toc@ha
	addi	r3,r3,shim_mem@toc@l		/* r3 = low EA of the tables */
	mfspr	r4,SPRN_HRMOR
	addis	r1,r3,(SHIM_MEM_SIZE - 128)@ha
	addi	r1,r1,(SHIM_MEM_SIZE - 128)@l	/* stack at the end of the blob */
	li	r0,0
	stdu	r0,-32(r1)
	bl	CFUNC(shim_setup)		/* (r3 = tables, r4 = hrmor) */

	tovirt(r24,r24)
	mfmsr	r4
	ori	r4,r4,MSR_IR|MSR_DR
	mtspr	SPRN_SRR0,r24
	mtspr	SPRN_SRR1,r4
	rfid
	b	.				/* prevent speculative execution */

	/*
	 * Statically reserved page tables.  Placed by vmlinux.lds.S between
	 * _edata and the BSS: start_here_multiplatform's BSS clear must not
	 * wipe the live tables, and they stay inside [_stext, _end) so memblock
	 * keeps them reserved.
	 */
	.section ".shim_tables","aw",@nobits
	.balign	65536
	.globl	shim_mem
shim_mem:
	.space	SHIM_MEM_SIZE
