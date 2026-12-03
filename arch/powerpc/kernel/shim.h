/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _POWERPC_KERNEL_SHIM_H
#define _POWERPC_KERNEL_SHIM_H

/*
 * Size of the .shim_tables area (see shim.c struct shim_mem):
 * 64K PGD + PUD + process table + partition table + stack page.
 */
#define SHIM_MEM_SIZE	(65536 + 3 * 4096 + 4096)

#ifndef __ASSEMBLY__
struct shim_mem;
void shim_setup(struct shim_mem *mem, unsigned long hrmor);
#endif

#endif /* _POWERPC_KERNEL_SHIM_H */
