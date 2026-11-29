/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instruction cache maintenance requested by a program
 */

#ifndef KERN_UAPI_CACHECTL_H
#define KERN_UAPI_CACHECTL_H

/*
 * Flags of riscv_flush_icache (the names and values of Linux).  LOCAL asks
 * only that the calling thread see the new code; with no flag every thread
 * of the process must.  This kernel makes the code current on every hart
 * either way.
 */
#define SYS_RISCV_FLUSH_ICACHE_LOCAL	1UL
#define SYS_RISCV_FLUSH_ICACHE_ALL	(SYS_RISCV_FLUSH_ICACHE_LOCAL)

#endif
