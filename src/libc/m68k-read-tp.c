/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Supplies the m68k thread pointer to compiled thread-local accesses.
 *
 * The MC68030 has no thread-pointer register, so the m68k compiler reads
 * one by calling __m68k_read_tp.  Its thread-local access sequences take
 * the result from A0 (for example "jsr __m68k_read_tp" followed by
 * "move.l x@TLSLE(%a0),%d0"), while a caller that treats the function as
 * an ordinary "void *" function reads D0.  The entry therefore returns the
 * same value in both registers, on the failure path as well as on the
 * success path.  A plain C function cannot do that, because the m68k C
 * calling convention returns a pointer in D0 only, so the entry is a thin
 * assembly veneer around a C helper that computes the value.
 *
 * The m68k TLS ABI (variant I) places the static TLS block 0x7000 bytes
 * below the thread pointer.  zedBSD keeps the thread's control block
 * (struct __rtld_tcb, the value thread_self(KERN_THREAD_SELF_GET_TLS)
 * reports) at the start of a KERN_TLS_TCB_RESERVE-byte area and the static
 * TLS block right after that area, so the thread pointer is computed from
 * the control block's address.
 *
 * Only the static user ABI of the X68000 links this.  The loader builds
 * the first thread's mapping in that placement at exec and the C library
 * builds every later thread's (KERN_TLS_VARIANT_I in uapi/tls.h).
 */

#include "syscall.h"
#include <stddef.h>
#include <stdint.h>
#include <uapi/syscall.h>
#include <uapi/thread.h>
#include <uapi/tls.h>

/* The distance from the static TLS block up to the m68k thread pointer. */
#define M68K_TLS_TP_OFFSET	0x7000U

static void *m68k_read_tp_value(void);

/*
 * Reports the calling thread's m68k thread pointer in A0 and D0.
 *
 * The entry calls the C helper, which returns the thread pointer (or NULL
 * without one) in D0, and copies D0 into A0 before returning.  It touches
 * only D0, D1, A0 and A1, the registers an ordinary call may clobber, so a
 * compiled caller keeps its D2-D7 and A2-A6 values across the call.
 */
__asm__(
	"	.text\n"
	"	.even\n"
	"	.globl __m68k_read_tp\n"
	"	.type __m68k_read_tp,@function\n"
	"__m68k_read_tp:\n"
	"	jsr m68k_read_tp_value\n"
	"	move.l %d0,%a0\n"
	"	rts\n"
	"	.size __m68k_read_tp,.-__m68k_read_tp\n");

/*
 * Computes the calling thread's m68k thread pointer, or NULL without one.
 *
 * Only the assembly entry above calls it, so it carries the "used"
 * attribute to stay in the object although no C code refers to it.
 */
static void *__attribute__((used))
m68k_read_tp_value(
	void)
{
	intptr_t control;
	uintptr_t pointer;

	/* Asks the kernel where the thread's control block is. */
	control = __syscall6(KERN_SYS_thread_self, KERN_THREAD_SELF_GET_TLS,
			     0, 0, 0, 0, 0);
	if (control <= 0)
		return NULL;

	/* The TLS block follows the control block's reserve. */
	pointer = (uintptr_t)control + KERN_TLS_TCB_RESERVE +
		  M68K_TLS_TP_OFFSET;

	/* Reports the thread pointer the compiled accesses offset from. */
	return (void *)pointer;
}
