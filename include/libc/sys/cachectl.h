/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_SYS_CACHECTL_H
#define LIBC_SYS_CACHECTL_H

#ifdef __cplusplus
extern "C" {
#endif

#include <uapi/cachectl.h>

#if defined(__riscv)
/*
 * Makes the instructions a program wrote in [start, end) visible to
 * instruction fetch before it runs them (the function of the same name on
 * Linux).  RISC-V's fence.i reaches only the hart that runs it.
 */
int __riscv_flush_icache(void *start, void *end, unsigned long flags);
#endif

#ifdef __cplusplus
}
#endif

#endif
