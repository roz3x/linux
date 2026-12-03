// SPDX-License-Identifier: GPL-2.0
/*
 * Virtual-mode shim for HRMOR direct boot.
 *
 * Runs with the MMU off, HV=1, entered at a low (bit 63 clear) EA that HRMOR
 * relocates.  Builds a minimal radix tree that maps the 0xC000... quadrant
 * 1:1 onto physical (HRMOR + offset), then programs PTCR/PIDR/LPCR.  The
 * caller (shim_enter in shim.S) then rfid's to a 0xC000... address.
 *
 * Real-mode accesses made *by this code* to the tables are relocated by HRMOR
 * automatically, but the radix walker and PTCR use raw physical addresses, so
 * every table pointer / RPN written below carries the HRMOR offset.
 *
 * This file must not reference any global/virtual address: no stack
 * protector, no tracing, no libc calls (see Makefile flags).
 */
#include <linux/types.h>
#include <linux/bitops.h>
#include <linux/build_bug.h>
#include <linux/compiler.h>
#include <asm/byteorder.h>
#include <asm/reg.h>
#include <asm/ppc-opcode.h>

#include "shim.h"

#define SHIM_PGD_ENTRIES	(1 << 13)	/* RPDS = 13 */
#define SHIM_PUD_ENTRIES	512		/* NLS = 9 */
#define SHIM_TLB_SETS		128		/* POWER9, see radix_tlb.c */

#define SHIM_PATB_HR		(1UL << 63)
#define SHIM_PATB_GR		(1UL << 63)
#define SHIM_RTS_52		((2UL << 61) | (5UL << 5))
#define SHIM_RPDS		13
#define SHIM_NLS_PUD		9

#define SHIM_E_VALID		(1UL << 63)
#define SHIM_E_LEAF		(1UL << 62)
/* X | W | R | privileged | changed | accessed */
#define SHIM_LEAF_ATTR		(0x001UL | 0x002UL | 0x004UL | 0x008UL | \
				 0x080UL | 0x100UL)

struct shim_mem {
	__be64 pgd[SHIM_PGD_ENTRIES];	/* 64 KB, 64K aligned */
	__be64 pud[SHIM_PUD_ENTRIES];	/* 4 KB */
	__be64 prtb[512];		/* 4 KB process table (PRTS = 0) */
	__be64 patb[512];		/* 4 KB partition table (PATS = 0) */
	__be64 stack[512];		/* 4 KB, used by shim_enter */
};

static_assert(sizeof(struct shim_mem) == SHIM_MEM_SIZE);

/* Full local flush, mirrors tlbiel_all_isa300() in mm/book3s64/radix_tlb.c */
static __always_inline void shim_tlbiel(unsigned long set, unsigned int ric,
					unsigned int prs)
{
	unsigned long rb = (set << PPC_BITLSHIFT(51)) | (3UL << PPC_BITLSHIFT(53));
	unsigned long rs = 0;	/* PID 0 */

	asm volatile(PPC_TLBIEL(%0, %1, %2, %3, 1)
		     : : "r"(rb), "r"(rs), "i"(ric), "i"(prs) : "memory");
}

static inline void shim_flush_all(void)
{
	unsigned long set;

	asm volatile("ptesync" : : : "memory");
	/* Partition scoped (HV) first: RIC_FLUSH_ALL also drops PWC + PATE */
	shim_tlbiel(0, 2, 0);
	for (set = 1; set < SHIM_TLB_SETS; set++)
		shim_tlbiel(set, 0, 0);
	/* Process scoped */
	shim_tlbiel(0, 2, 1);
	for (set = 1; set < SHIM_TLB_SETS; set++)
		shim_tlbiel(set, 0, 1);
	asm volatile("ptesync" : : : "memory");
	asm volatile(PPC_ISA_3_0_INVALIDATE_ERAT "; isync" : : : "memory");
}

/*
 * @mem:   EA of shim_mem as seen in real mode (bit 63 clear), i.e. the
 *         physical offset inside the HRMOR window.
 * @hrmor: value of the HRMOR SPR.
 */
void notrace shim_setup(struct shim_mem *mem, unsigned long hrmor)
{
	unsigned long pgd_ra = (unsigned long)mem->pgd + hrmor;
	unsigned long pud_ra = (unsigned long)mem->pud + hrmor;
	unsigned long prtb_ra = (unsigned long)mem->prtb + hrmor;
	unsigned long patb_ra = (unsigned long)mem->patb + hrmor;
	unsigned long root = pgd_ra | SHIM_RTS_52 | SHIM_RPDS;
	unsigned long i;

	/*
	 * The tables live in the gap between the file image and the BSS, so
	 * they hold whatever the loaded ELF file had there: start clean.
	 * (-fno-tree-loop-distribute-patterns keeps these as plain loops.)
	 */
	for (i = 0; i < SHIM_PGD_ENTRIES; i++)
		mem->pgd[i] = 0;
	for (i = 0; i < 512; i++) {
		mem->prtb[i] = 0;
		mem->patb[i] = 0;
	}

	/*
	 * 512 x 1GB leaves.  Same "nudge" rule as radix__set_pte_at(): a frame
	 * below HRMOR is the kernel's view of memory and moves up into the
	 * HRMOR window (EA 0xC000...+n -> RA hrmor+n); a frame at or above
	 * HRMOR is already a raw physical address and maps to itself.  The
	 * latter matters because QEMU (and the nest MMU) also walk this tree
	 * to translate raw addresses such as the process table pointer.
	 */
	for (i = 0; i < SHIM_PUD_ENTRIES; i++) {
		unsigned long ra = i << 30;

		if (ra < hrmor)
			ra += hrmor;
		mem->pud[i] = cpu_to_be64(SHIM_E_VALID | SHIM_E_LEAF | ra |
					  SHIM_LEAF_ATTR);
	}

	mem->pgd[0] = cpu_to_be64(SHIM_E_VALID | pud_ra | SHIM_NLS_PUD);

	/*
	 * Quadrant 3 (0xC000...) is translated with PID 0, partition 0, so
	 * process table entry 0 holds the kernel mapping, as in the real
	 * radix_init_pgtable().
	 */
	mem->prtb[0] = cpu_to_be64(root);
	mem->prtb[1] = 0;
	mem->patb[0] = cpu_to_be64(SHIM_PATB_HR | root);
	mem->patb[1] = cpu_to_be64(prtb_ra | SHIM_PATB_GR);	/* PRTS = 0 */

	asm volatile("ptesync" : : : "memory");

	mtspr(SPRN_PTCR, patb_ra);			/* PATS = 0 -> 4 KB */
	asm volatile("isync" : : : "memory");
	mtspr(SPRN_PID, 0);
	mtspr(SPRN_LPCR, mfspr(SPRN_LPCR) | LPCR_UPRT | LPCR_HR);
	asm volatile("isync" : : : "memory");

	shim_flush_all();
}
