/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Generated x86_64 code of the Microsoft x64 calling convention, run on the host.
 *
 * Both directions are checked against hand-written assembly that follows the
 * Microsoft document "x64 calling convention" and "x64 ABI conventions":
 *
 *  - generated code calls an assembly function that records rcx, rdx, r8, r9,
 *    xmm0 to xmm3, the stack slots above the shadow space and the stack
 *    pointer at its entry, overwrites its shadow space and every volatile
 *    register, and returns a fixed value;
 *  - an assembly trampoline calls a generated function defined with the
 *    convention: it places the arguments and the 32 bytes of shadow space as
 *    the document says, puts guard values in rbx, rsi, rdi, r12 to r15 and
 *    xmm6 to xmm15, and after the call reports which of them changed, and
 *    whether rsp came back.  Some of the generated functions call a System V
 *    function that destroys rsi, rdi and every XMM register, so that only the
 *    saves of the prologue can keep the guards.
 *
 * Every expected value is worked out by hand in this file.  The host's own C
 * compiler is not asked for an answer.  The generated code is also checked
 * for never using memory below the stack pointer.
 *
 * The tests need an x86_64 host with the System V convention; on another host
 * the program says "SKIP" and fails, so that a skipped run is never counted
 * as a pass.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "x86_64/x64.h"
#include "lib/zc_obj.h"
#include "tests/x64run.h"

#if defined(__x86_64__) || defined(__amd64__)
static const int host_is_x86_64 = 1;
#else
static const int host_is_x86_64 = 0;
#endif

/* Builds a 64-bit value from two halves. */
#define PAIR64(high, low)	(((uint64_t)(high) << 32) | (uint64_t)(low))

/* What the assembly functions record: see the comment of the assembly below for each index. */
uint64_t ms_rec[32];

#if defined(__x86_64__) || defined(__amd64__)

/*
 * The assembly side (AT&T syntax, for the host assembler).
 *
 * ms_rec: 0 rcx, 1 rdx, 2 r8, 3 r9, 4 to 7 xmm0 to xmm3 (low 64 bits), 8 to 11 the stack slots 4 to 7 (8 * slot above
 * rsp at the call, which is 40 + 8 * n above the stack pointer at the entry), 12 the stack pointer at the entry,
 * 13 to 15 the 24 bytes rcx points to (the by-address probe), 16 the stack pointer at the entry of sysv_trash.
 */
__asm__(
	".text\n"
	".macro MS_REC\n"
	"	lea ms_rec(%rip), %r10\n"
	"	mov %rcx, 0(%r10)\n"
	"	mov %rdx, 8(%r10)\n"
	"	mov %r8, 16(%r10)\n"
	"	mov %r9, 24(%r10)\n"
	"	movq %xmm0, 32(%r10)\n"
	"	movq %xmm1, 40(%r10)\n"
	"	movq %xmm2, 48(%r10)\n"
	"	movq %xmm3, 56(%r10)\n"
	"	mov 40(%rsp), %rax\n"
	"	mov %rax, 64(%r10)\n"
	"	mov 48(%rsp), %rax\n"
	"	mov %rax, 72(%r10)\n"
	"	mov 56(%rsp), %rax\n"
	"	mov %rax, 80(%r10)\n"
	"	mov 64(%rsp), %rax\n"
	"	mov %rax, 88(%r10)\n"
	"	mov %rsp, %rax\n"
	"	mov %rax, 96(%r10)\n"
	".endm\n"
);

__asm__(
	".macro MS_TRASH\n"
	"	movabs $0xBADBADBADBADBAD0, %rax\n"
	"	mov %rax, 8(%rsp)\n"
	"	mov %rax, 16(%rsp)\n"
	"	mov %rax, 24(%rsp)\n"
	"	mov %rax, 32(%rsp)\n"
	"	mov %rax, %rcx\n"
	"	mov %rax, %rdx\n"
	"	mov %rax, %r8\n"
	"	mov %rax, %r9\n"
	"	mov %rax, %r11\n"
	"	movq %rax, %xmm0\n"
	"	movq %rax, %xmm1\n"
	"	movq %rax, %xmm2\n"
	"	movq %rax, %xmm3\n"
	"	movq %rax, %xmm4\n"
	"	movq %rax, %xmm5\n"
	".endm\n"
);

__asm__(
	/* Returns 0x1122334455667788 in rax. */
	".globl ms_probe\n"
	"ms_probe:\n"
	"	MS_REC\n"
	"	MS_TRASH\n"
	"	movabs $0x1122334455667788, %rax\n"
	"	ret\n"
	/* Returns 2.5 in xmm0. */
	".globl ms_probe_dbl\n"
	"ms_probe_dbl:\n"
	"	MS_REC\n"
	"	MS_TRASH\n"
	"	movabs $0x4004000000000000, %rax\n"
	"	movq %rax, %xmm0\n"
	"	ret\n"
	/* Returns a value whose low byte is 0x85 and whose other bytes are not a sign extension of it. */
	".globl ms_probe_i8\n"
	"ms_probe_i8:\n"
	"	MS_REC\n"
	"	MS_TRASH\n"
	"	movabs $0xDEADBEEFCAFE0185, %rax\n"
	"	ret\n"
	/* Reads the 24 bytes rcx points to, then overwrites the first four (the callee's own copy), and returns 1. */
	".globl ms_probe_ref\n"
	"ms_probe_ref:\n"
	"	MS_REC\n"
	"	mov 0(%rcx), %rax\n"
	"	mov %rax, 104(%r10)\n"
	"	mov 8(%rcx), %rax\n"
	"	mov %rax, 112(%r10)\n"
);

__asm__(
	"	mov 16(%rcx), %rax\n"
	"	mov %rax, 120(%r10)\n"
	"	movl $0xFFFFFFFF, 0(%rcx)\n"
	"	MS_TRASH\n"
	"	mov $1, %eax\n"
	"	ret\n"
	/* A result of 24 bytes in memory: writes three quadwords where rcx points and returns that address. */
	".globl ms_probe_hid24\n"
	"ms_probe_hid24:\n"
	"	MS_REC\n"
	"	movabs $0xA1A1A1A1A1A1A1A1, %rax\n"
	"	mov %rax, 0(%rcx)\n"
	"	movabs $0xA2A2A2A2A2A2A2A2, %rax\n"
	"	mov %rax, 8(%rcx)\n"
	"	movabs $0xA3A3A3A3A3A3A3A3, %rax\n"
	"	mov %rax, 16(%rcx)\n"
	"	MS_TRASH\n"
	"	mov 0(%r10), %rax\n"
	"	ret\n"
);

__asm__(
	/* A result of 12 bytes in memory. */
	".globl ms_probe_hid12\n"
	"ms_probe_hid12:\n"
	"	MS_REC\n"
	"	movabs $0xA1A1A1A1A1A1A1A1, %rax\n"
	"	mov %rax, 0(%rcx)\n"
	"	movl $0xA2A2A2A2, 8(%rcx)\n"
	"	MS_TRASH\n"
	"	mov 0(%r10), %rax\n"
	"	ret\n"
	/* A System V function: returns rdi + rsi and destroys rsi, rdi, rcx, rdx, r8 to r11 and every XMM register. */
	".globl sysv_trash\n"
	"sysv_trash:\n"
	"	lea ms_rec(%rip), %r10\n"
	"	mov %rsp, 128(%r10)\n"
	"	lea (%rdi,%rsi), %rax\n"
	"	movabs $0xC1C1C1C1C1C1C1C1, %rcx\n"
	"	mov %rcx, %rsi\n"
	"	mov %rcx, %rdi\n"
	"	mov %rcx, %rdx\n"
	"	mov %rcx, %r8\n"
	"	mov %rcx, %r9\n"
	"	mov %rcx, %r11\n"
	"	movq %rcx, %xmm0\n"
);

__asm__(
	"	movq %rcx, %xmm1\n"
	"	movq %rcx, %xmm2\n"
	"	movq %rcx, %xmm3\n"
	"	movq %rcx, %xmm4\n"
	"	movq %rcx, %xmm5\n"
	"	movq %rcx, %xmm6\n"
	"	movq %rcx, %xmm7\n"
	"	movq %rcx, %xmm8\n"
	"	movq %rcx, %xmm9\n"
	"	movq %rcx, %xmm10\n"
	"	movq %rcx, %xmm11\n"
	"	movq %rcx, %xmm12\n"
	"	movq %rcx, %xmm13\n"
	"	movq %rcx, %xmm14\n"
	"	movq %rcx, %xmm15\n"
	"	ret\n"
	/* A function that breaks the convention: it changes rbx, rsi and xmm6, which ms_tramp must report. */
	".globl ms_bad\n"
	"ms_bad:\n"
	"	xor %ebx, %ebx\n"
	"	xor %esi, %esi\n"
	"	xorps %xmm6, %xmm6\n"
	"	xor %eax, %eax\n"
	"	ret\n"
	".section .rodata\n"
	".balign 8\n"
);

__asm__(
	"ms_xmm_guard:\n"
	"	.quad 0x4010000000000006, 0x4010000000000007, 0x4010000000000008, 0x4010000000000009\n"
	"	.quad 0x401000000000000A, 0x401000000000000B, 0x401000000000000C, 0x401000000000000D\n"
	"	.quad 0x401000000000000E, 0x401000000000000F\n"
	".text\n"
	/*
	 * uint64_t ms_tramp(void *function, const uint64_t *args, const double *xargs, uint64_t *out), System V.
	 * args: rcx, rdx, r8, r9, then four stack slots; xargs: xmm0 to xmm3.  out: rax, xmm0, and a mask of the guards
	 * that changed (bit 0 rbx, 1 r12, 2 r13, 3 r14, 4 r15, 5 rsi, 6 rdi, 7 to 16 xmm6 to xmm15, 17 rsp not back).
	 */
	".globl ms_tramp\n"
	"ms_tramp:\n"
	"	push %rbp\n"
	"	mov %rsp, %rbp\n"
	"	push %rbx\n"
	"	push %r12\n"
	"	push %r13\n"
	"	push %r14\n"
	"	push %r15\n"
	"	push %rcx\n"
	"	sub $64, %rsp\n"
	"	mov %rdi, %r10\n"
	"	mov %rsi, %r11\n"
);

__asm__(
	"	mov 32(%r11), %rax\n"
	"	mov %rax, 32(%rsp)\n"
	"	mov 40(%r11), %rax\n"
	"	mov %rax, 40(%rsp)\n"
	"	mov 48(%r11), %rax\n"
	"	mov %rax, 48(%rsp)\n"
	"	mov 56(%r11), %rax\n"
	"	mov %rax, 56(%rsp)\n"
	"	movabs $0x5A5A5A5A5A5A5A5A, %rax\n"
	"	mov %rax, 0(%rsp)\n"
	"	mov %rax, 8(%rsp)\n"
	"	mov %rax, 16(%rsp)\n"
	"	mov %rax, 24(%rsp)\n"
	"	movsd 0(%rdx), %xmm0\n"
	"	movsd 8(%rdx), %xmm1\n"
	"	movsd 16(%rdx), %xmm2\n"
	"	movsd 24(%rdx), %xmm3\n"
	"	movsd ms_xmm_guard+0(%rip), %xmm6\n"
);

__asm__(
	"	movsd ms_xmm_guard+8(%rip), %xmm7\n"
	"	movsd ms_xmm_guard+16(%rip), %xmm8\n"
	"	movsd ms_xmm_guard+24(%rip), %xmm9\n"
	"	movsd ms_xmm_guard+32(%rip), %xmm10\n"
	"	movsd ms_xmm_guard+40(%rip), %xmm11\n"
	"	movsd ms_xmm_guard+48(%rip), %xmm12\n"
	"	movsd ms_xmm_guard+56(%rip), %xmm13\n"
	"	movsd ms_xmm_guard+64(%rip), %xmm14\n"
	"	movsd ms_xmm_guard+72(%rip), %xmm15\n"
	"	movabs $0x0B0B0B0B0B0B0B01, %rbx\n"
	"	movabs $0x0B0B0B0B0B0B0B02, %r12\n"
);

__asm__(
	"	movabs $0x0B0B0B0B0B0B0B03, %r13\n"
	"	movabs $0x0B0B0B0B0B0B0B04, %r14\n"
	"	movabs $0x0B0B0B0B0B0B0B05, %r15\n"
	"	movabs $0x0B0B0B0B0B0B0B06, %rsi\n"
	"	movabs $0x0B0B0B0B0B0B0B07, %rdi\n"
	"	mov 0(%r11), %rcx\n"
	"	mov 8(%r11), %rdx\n"
	"	mov 16(%r11), %r8\n"
	"	mov 24(%r11), %r9\n"
	"	call *%r10\n"
	"	mov -48(%rbp), %rcx\n"
	"	mov %rax, 0(%rcx)\n"
	"	movsd %xmm0, 8(%rcx)\n"
	"	xor %eax, %eax\n"
	"	movabs $0x0B0B0B0B0B0B0B01, %rdx\n"
	"	cmp %rdx, %rbx\n"
	"	je 1f\n"
	"	or $0x1, %eax\n"
	"1:\n"
);

__asm__(
	"	movabs $0x0B0B0B0B0B0B0B02, %rdx\n"
	"	cmp %rdx, %r12\n"
	"	je 2f\n"
	"	or $0x2, %eax\n"
	"2:\n"
	"	movabs $0x0B0B0B0B0B0B0B03, %rdx\n"
	"	cmp %rdx, %r13\n"
	"	je 3f\n"
	"	or $0x4, %eax\n"
	"3:\n"
	"	movabs $0x0B0B0B0B0B0B0B04, %rdx\n"
	"	cmp %rdx, %r14\n"
	"	je 4f\n"
	"	or $0x8, %eax\n"
	"4:\n"
	"	movabs $0x0B0B0B0B0B0B0B05, %rdx\n"
	"	cmp %rdx, %r15\n"
	"	je 5f\n"
	"	or $0x10, %eax\n"
	"5:\n"
	"	movabs $0x0B0B0B0B0B0B0B06, %rdx\n"
	"	cmp %rdx, %rsi\n"
	"	je 6f\n"
	"	or $0x20, %eax\n"
	"6:\n"
	"	movabs $0x0B0B0B0B0B0B0B07, %rdx\n"
);

__asm__(
	"	cmp %rdx, %rdi\n"
	"	je 7f\n"
	"	or $0x40, %eax\n"
	"7:\n"
	"	movq %xmm6, %r10\n"
	"	cmp ms_xmm_guard+0(%rip), %r10\n"
	"	je 8f\n"
	"	or $0x80, %eax\n"
	"8:\n"
	"	movq %xmm7, %r10\n"
	"	cmp ms_xmm_guard+8(%rip), %r10\n"
	"	je 9f\n"
	"	or $0x100, %eax\n"
	"9:\n"
	"	movq %xmm8, %r10\n"
	"	cmp ms_xmm_guard+16(%rip), %r10\n"
	"	je 10f\n"
	"	or $0x200, %eax\n"
	"10:\n"
	"	movq %xmm9, %r10\n"
	"	cmp ms_xmm_guard+24(%rip), %r10\n"
	"	je 11f\n"
	"	or $0x400, %eax\n"
	"11:\n"
	"	movq %xmm10, %r10\n"
	"	cmp ms_xmm_guard+32(%rip), %r10\n"
);

__asm__(
	"	je 12f\n"
	"	or $0x800, %eax\n"
	"12:\n"
	"	movq %xmm11, %r10\n"
	"	cmp ms_xmm_guard+40(%rip), %r10\n"
	"	je 13f\n"
	"	or $0x1000, %eax\n"
	"13:\n"
	"	movq %xmm12, %r10\n"
	"	cmp ms_xmm_guard+48(%rip), %r10\n"
	"	je 14f\n"
	"	or $0x2000, %eax\n"
	"14:\n"
	"	movq %xmm13, %r10\n"
	"	cmp ms_xmm_guard+56(%rip), %r10\n"
	"	je 15f\n"
	"	or $0x4000, %eax\n"
	"15:\n"
	"	movq %xmm14, %r10\n"
	"	cmp ms_xmm_guard+64(%rip), %r10\n"
	"	je 16f\n"
	"	or $0x8000, %eax\n"
	"16:\n"
	"	movq %xmm15, %r10\n"
	"	cmp ms_xmm_guard+72(%rip), %r10\n"
);

__asm__(
	"	je 17f\n"
	"	or $0x10000, %eax\n"
	"17:\n"
	"	lea -112(%rbp), %r10\n"
	"	cmp %rsp, %r10\n"
	"	je 18f\n"
	"	or $0x20000, %eax\n"
	"18:\n"
	"	mov %rax, 16(%rcx)\n"
	"	lea -40(%rbp), %rsp\n"
	"	pop %r15\n"
	"	pop %r14\n"
	"	pop %r13\n"
	"	pop %r12\n"
	"	pop %rbx\n"
	"	pop %rbp\n"
	"	ret\n"
);

extern void ms_probe(void);
extern void ms_probe_dbl(void);
extern void ms_probe_i8(void);
extern void ms_probe_ref(void);
extern void ms_probe_hid24(void);
extern void ms_probe_hid12(void);
extern void sysv_trash(void);
extern void ms_bad(void);
extern void ms_tramp(void *function, const uint64_t *args, const double *xargs, uint64_t *out);

#else

static void ms_tramp(void *function, const uint64_t *args, const double *xargs, uint64_t *out)
{
	(void)function;
	(void)args;
	(void)xargs;
	(void)out;
}

#endif

/*
 * Functions of the host's own compiler with its Microsoft convention (GNU extension, the host side only), to
 * compare with: generated code calls them and they call generated functions.  The expected values below are
 * still the hand-derived ones.
 */
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__amd64__))
#define HOST_MS __attribute__((ms_abi))

struct host_twelve {
	int a;
	int b;
	int c;
};

struct host_big {
	int64_t a;
	int64_t b;
	int64_t c;
};

static double HOST_MS
host_ms_mix(
	int64_t a,
	double b,
	int c,
	double d,
	int64_t e,
	int64_t f)
{
	return (double)a + b * 2.0 + (double)c + d * 3.0 + (double)e * 5.0 + (double)f * 7.0;
}

static int64_t HOST_MS
host_ms_sum12(
	struct host_twelve s,
	int64_t x)
{
	return s.a + s.b + s.c + x;
}

static struct host_big HOST_MS
host_ms_make(
	int64_t v)
{
	struct host_big r;

	r.a = v;
	r.b = v + 10;
	r.c = v + 20;
	return r;
}

#define HAVE_HOST_MS 1
#else
#define HAVE_HOST_MS 0
#endif

/* The IR text of the aggregates the modules share. */
static const char *const text_aggs[] = {
	"agg A0 size 12 align 4 leaves 0:i32 4:i32 8:i32",
	"agg A1 size 1 align 1 leaves 0:i8",
	"agg A2 size 2 align 2 leaves 0:i16",
	"agg A3 size 4 align 4 leaves 0:i32",
	"agg A4 size 8 align 8 leaves 0:f64",
	"agg A5 size 24 align 8 leaves 0:i64 8:i64 16:i64",
	"agg A6 size 200 align 8 leaves 0:i64",
	"declare func $memcpy",
	"declare func $ms_probe",
	"declare func $ms_probe_dbl",
	"declare func $ms_probe_i8",
	"declare func $ms_probe_ref",
	"declare func $ms_probe_hid24",
	"declare func $ms_probe_hid12",
	"declare func $sysv_trash",
	"declare func $host_ms_mix",
	"declare func $host_ms_sum12",
	"declare func $host_ms_make",
	NULL
};

/*
 * Generated code calls the assembly functions.  Each function takes the address of a result cell in v1.
 * The guard functions keep eight quadwords in their frame across the call, which the callee's shadow
 * space must not touch, and return how far the quadwords are from their values (0 when intact).
 */
static const char *const text_calls[] = {
	"func $d1_ints7 global (i64 v1) -> i64 {",
	"  slot s0 size 64 align 16 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+0], 0x0101010101010101 align 8",
	"  store.i64 [v2+8], 0x0202020202020202 align 8",
	"  store.i64 [v2+16], 0x0303030303030303 align 8",
	"  store.i64 [v2+24], 0x0404040404040404 align 8",
	"  store.i64 [v2+32], 0x0505050505050505 align 8",
	"  store.i64 [v2+40], 0x0606060606060606 align 8",
	"  store.i64 [v2+48], 0x0707070707070707 align 8",
	"  store.i64 [v2+56], 0x0808080808080808 align 8",
	"  v3 = call.i64 $ms_probe(i64 11, i64 22, i64 33, i64 44, i64 55, i64 66, i64 77) msabi",
	"  store.i64 [v1+0], v3 align 8",
	"  v4 = load.i64 [v2+0] align 8",
	"  v5 = xor.i64 v4, 0x0101010101010101",
	"  v6 = load.i64 [v2+8] align 8",
	"  v7 = xor.i64 v6, 0x0202020202020202",
	"  v8 = or.i64 v5, v7",
	"  v9 = load.i64 [v2+16] align 8",
	"  v10 = xor.i64 v9, 0x0303030303030303",
	"  v11 = or.i64 v8, v10",
	"  v12 = load.i64 [v2+24] align 8",
	"  v13 = xor.i64 v12, 0x0404040404040404",
	"  v14 = or.i64 v11, v13",
	"  v15 = load.i64 [v2+32] align 8",
	"  v16 = xor.i64 v15, 0x0505050505050505",
	"  v17 = or.i64 v14, v16",
	"  v18 = load.i64 [v2+40] align 8",
	"  v19 = xor.i64 v18, 0x0606060606060606",
	"  v20 = or.i64 v17, v19",
	"  v21 = load.i64 [v2+48] align 8",
	"  v22 = xor.i64 v21, 0x0707070707070707",
	"  v23 = or.i64 v20, v22",
	"  v24 = load.i64 [v2+56] align 8",
	"  v25 = xor.i64 v24, 0x0808080808080808",
	"  v26 = or.i64 v23, v25",
	"  ret v26",
	"}",
	"func $d1_noargs global (i64 v1) -> i64 {",
	"  slot s0 size 64 align 16 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+0], 0x0101010101010101 align 8",
	"  store.i64 [v2+8], 0x0202020202020202 align 8",
	"  store.i64 [v2+16], 0x0303030303030303 align 8",
	"  store.i64 [v2+24], 0x0404040404040404 align 8",
	"  store.i64 [v2+32], 0x0505050505050505 align 8",
	"  store.i64 [v2+40], 0x0606060606060606 align 8",
	"  store.i64 [v2+48], 0x0707070707070707 align 8",
	"  store.i64 [v2+56], 0x0808080808080808 align 8",
	"  v3 = call.i64 $ms_probe() msabi",
	"  store.i64 [v1+0], v3 align 8",
	"  v4 = load.i64 [v2+0] align 8",
	"  v5 = xor.i64 v4, 0x0101010101010101",
	"  v6 = load.i64 [v2+8] align 8",
	"  v7 = xor.i64 v6, 0x0202020202020202",
	"  v8 = or.i64 v5, v7",
	"  v9 = load.i64 [v2+16] align 8",
	"  v10 = xor.i64 v9, 0x0303030303030303",
	"  v11 = or.i64 v8, v10",
	"  v12 = load.i64 [v2+24] align 8",
	"  v13 = xor.i64 v12, 0x0404040404040404",
	"  v14 = or.i64 v11, v13",
	"  v15 = load.i64 [v2+32] align 8",
	"  v16 = xor.i64 v15, 0x0505050505050505",
	"  v17 = or.i64 v14, v16",
	"  v18 = load.i64 [v2+40] align 8",
	"  v19 = xor.i64 v18, 0x0606060606060606",
	"  v20 = or.i64 v17, v19",
	"  v21 = load.i64 [v2+48] align 8",
	"  v22 = xor.i64 v21, 0x0707070707070707",
	"  v23 = or.i64 v20, v22",
	"  v24 = load.i64 [v2+56] align 8",
	"  v25 = xor.i64 v24, 0x0808080808080808",
	"  v26 = or.i64 v23, v25",
	"  ret v26",
	"}",
	"func $d1_mixed global (i64 v1) -> void {",
	"b0:",
	"  v2 = const.f64 0x3ff8000000000000",
	"  v3 = const.f64 0x4004000000000000",
	"  v4 = const.f64 0x400c000000000000",
	"  v5 = call.i64 $ms_probe(i64 100, f64 v2, i64 300, f64 v3, f64 v4, i64 600) msabi",
	"  store.i64 [v1+0], v5 align 8",
	"  ret",
	"}",
	"func $d1_float global (i64 v1) -> void {",
	"b0:",
	"  v2 = const.f32 0x3fc00000",
	"  v3 = call.i64 $ms_probe(f32 v2) msabi",
	"  store.i64 [v1+0], v3 align 8",
	"  ret",
	"}",
	"func $d1_ret_double global (i64 v1) -> void {",
	"b0:",
	"  v2 = call.f64 $ms_probe_dbl() msabi",
	"  store.f64 [v1+0], v2 align 8",
	"  ret",
	"}",
	"func $d1_ret_char global (i64 v1) -> void {",
	"b0:",
	"  v2 = call.i8 $ms_probe_i8(i32 1) msabi",
	"  v3 = sext.i64.i8 v2",
	"  store.i64 [v1+0], v3 align 8",
	"  v4 = zext.i64.i8 v2",
	"  store.i64 [v1+8], v4 align 8",
	"  ret",
	"}",
	"func $d1_small_aggs global (i64 v1) -> void {",
	"  slot s0 size 1 align 1 taken",
	"  slot s1 size 8 align 8 taken",
	"  slot s2 size 4 align 4 taken",
	"  slot s3 size 2 align 2 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i8 [v2+0], 0x5a align 1",
	"  v3 = slotaddr s1",
	"  v4 = const.f64 0x400c000000000000",
	"  store.f64 [v3+0], v4 align 8",
	"  v5 = slotaddr s2",
	"  store.i32 [v5+0], 0x12345678 align 4",
	"  v6 = slotaddr s3",
	"  store.i16 [v6+0], 0x1234 align 2",
	"  v7 = call.i64 $ms_probe(blk A1 v2, blk A4 v3, blk A3 v5, blk A2 v6) msabi",
	"  store.i64 [v1+0], v7 align 8",
	"  ret",
	"}",
	"func $d1_by_address global (i64 v1) -> void {",
	"  slot s0 size 12 align 4 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i32 [v2+0], 0x11111111 align 4",
	"  store.i32 [v2+4], 0x22222222 align 4",
	"  store.i32 [v2+8], 0x33333333 align 4",
	"  v3 = call.i64 $ms_probe_ref(blk A0 v2, i64 5) msabi",
	"  v4 = load.i32 [v2+0] align 4",
	"  v5 = zext.i64.i32 v4",
	"  store.i64 [v1+0], v5 align 8",
	"  ret",
	"}",
	"func $d1_big global (i64 v1) -> void {",
	"  slot s0 size 200 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+0], 0x1111111122222222 align 8",
	"  store.i64 [v2+8], 0x3333333344444444 align 8",
	"  store.i64 [v2+16], 0x5555555566666666 align 8",
	"  store.i64 [v2+192], 0x7777777788888888 align 8",
	"  v3 = call.i64 $ms_probe_ref(blk A6 v2, i64 5) msabi",
	"  v4 = load.i64 [v2+0] align 8",
	"  store.i64 [v1+0], v4 align 8",
	"  ret",
	"}",
	"func $d1_hidden24 global (i64 v1) -> void {",
	"  slot s0 size 24 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  call.blk $ms_probe_hid24(i64 7) msabi ret A5 [v2]",
	"  v3 = load.i64 [v2+0] align 8",
	"  store.i64 [v1+0], v3 align 8",
	"  v4 = load.i64 [v2+8] align 8",
	"  store.i64 [v1+8], v4 align 8",
	"  v5 = load.i64 [v2+16] align 8",
	"  store.i64 [v1+16], v5 align 8",
	"  ret",
	"}",
	"func $d1_hidden12 global (i64 v1) -> void {",
	"  slot s0 size 12 align 4 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  call.blk $ms_probe_hid12(i64 9, i64 8) msabi ret A0 [v2]",
	"  v3 = load.i64 [v2+0] align 4",
	"  store.i64 [v1+0], v3 align 8",
	"  v4 = load.i32 [v2+8] align 4",
	"  v5 = zext.i64.i32 v4",
	"  store.i64 [v1+8], v5 align 8",
	"  ret",
	"}",
	"func $d1_ret_small_aggs global (i64 v1) -> void {",
	"  slot s0 size 4 align 4 taken",
	"  slot s1 size 8 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  call.blk $ms_probe(i64 1) msabi ret A3 [v2]",
	"  v3 = load.i32 [v2+0] align 4",
	"  v4 = zext.i64.i32 v3",
	"  store.i64 [v1+0], v4 align 8",
	"  v5 = slotaddr s1",
	"  call.blk $ms_probe(i64 1) msabi ret A4 [v5]",
	"  v6 = load.i64 [v5+0] align 8",
	"  store.i64 [v1+8], v6 align 8",
	"  ret",
	"}",
	"func $d1_variadic global (i64 v1) -> void {",
	"b0:",
	"  v2 = const.f64 0x3ff8000000000000",
	"  v3 = const.f64 0x4004000000000000",
	"  v4 = call.i32 $ms_probe(i64 0x1234, f64 v2, f64 v3, i32 3) fixed 1 variadic msabi",
	"  ret",
	"}",
	"func $d1_unprototyped global (i64 v1) -> void {",
	"b0:",
	"  v2 = const.f64 0x3ff8000000000000",
	"  v3 = call.i32 $ms_probe(f64 v2, i64 5) unprototyped msabi",
	"  ret",
	"}",
	"func $d1_host global (i64 v1) -> void {",
	"  slot s0 size 12 align 4 taken",
	"  slot s1 size 24 align 8 taken",
	"b0:",
	"  v2 = const.f64 0x3ff8000000000000",
	"  v3 = const.f64 0x4004000000000000",
	"  v4 = call.f64 $host_ms_mix(i64 10, f64 v2, i32 3, f64 v3, i64 4, i64 5) msabi",
	"  store.f64 [v1+0], v4 align 8",
	"  v5 = slotaddr s0",
	"  store.i32 [v5+0], 1 align 4",
	"  store.i32 [v5+4], 20 align 4",
	"  store.i32 [v5+8], 300 align 4",
	"  v6 = call.i64 $host_ms_sum12(blk A0 v5, i64 4000) msabi",
	"  store.i64 [v1+8], v6 align 8",
	"  v7 = slotaddr s1",
	"  call.blk $host_ms_make(i64 100) msabi ret A5 [v7]",
	"  v8 = load.i64 [v7+0] align 8",
	"  store.i64 [v1+16], v8 align 8",
	"  v9 = load.i64 [v7+8] align 8",
	"  store.i64 [v1+24], v9 align 8",
	"  v10 = load.i64 [v7+16] align 8",
	"  store.i64 [v1+32], v10 align 8",
	"  ret",
	"}",
	"func $d1_indirect global (i64 v1) -> void {",
	"b0:",
	"  v2 = globaladdr $ms_probe",
	"  v3 = call.i64 v2(i64 1, i64 2, i64 3, i64 4, i64 5) msabi",
	"  store.i64 [v1+0], v3 align 8",
	"  ret",
	"}",
	NULL
};

/*
 * Generated functions defined with the convention, called by ms_tramp.
 */
static const char *const text_defs[] = {
	"func $m_sum8 global msabi (i64 v1, i64 v2, i64 v3, i64 v4, i64 v5, i64 v6, i64 v7, i64 v8) -> i64 {",
	"b0:",
	"  v9 = mul.i64 v2, 2",
	"  v10 = add.i64 v1, v9",
	"  v11 = mul.i64 v3, 3",
	"  v12 = add.i64 v10, v11",
	"  v13 = mul.i64 v4, 4",
	"  v14 = add.i64 v12, v13",
	"  v15 = mul.i64 v5, 5",
	"  v16 = add.i64 v14, v15",
	"  v17 = mul.i64 v6, 6",
	"  v18 = add.i64 v16, v17",
	"  v19 = mul.i64 v7, 7",
	"  v20 = add.i64 v18, v19",
	"  v21 = mul.i64 v8, 8",
	"  v22 = add.i64 v20, v21",
	"  ret v22",
	"}",
	"func $m_mix global msabi (i64 v1, f64 v2, i32 v3, f64 v4, f64 v5, f32 v6) -> f64 {",
	"b0:",
	"  v30 = const.f64 0x4000000000000000",
	"  v31 = const.f64 0x4008000000000000",
	"  v32 = const.f64 0x4014000000000000",
	"  v33 = const.f64 0x401c000000000000",
	"  v7 = sitofp.f64.i64 v1",
	"  v8 = fmul.f64 v2, v30",
	"  v9 = fadd.f64 v7, v8",
	"  v10 = sitofp.f64.i32 v3",
	"  v11 = fadd.f64 v9, v10",
	"  v12 = fmul.f64 v4, v31",
	"  v13 = fadd.f64 v11, v12",
	"  v14 = fmul.f64 v5, v32",
	"  v15 = fadd.f64 v13, v14",
	"  v16 = fpext.f64.f32 v6",
	"  v17 = fmul.f64 v16, v33",
	"  v18 = fadd.f64 v15, v17",
	"  ret v18",
	"}",
	"func $m_call_sysv global msabi (i64 v1, i64 v2) -> i64 {",
	"b0:",
	"  v3 = call.i64 $sysv_trash(i64 v1, i64 v2)",
	"  v4 = mul.i64 v1, 3",
	"  v5 = add.i64 v3, v4",
	"  v6 = add.i64 v5, v2",
	"  ret v6",
	"}",
	"func $m_by_address global msabi (blk A0 s0, i64 v1) -> i64 {",
	"  slot s0 size 12 align 4 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = load.i32 [v2+0] align 4",
	"  v4 = sext.i64.i32 v3",
	"  v5 = load.i32 [v2+4] align 4",
	"  v6 = sext.i64.i32 v5",
	"  v7 = load.i32 [v2+8] align 4",
	"  v8 = sext.i64.i32 v7",
	"  v9 = add.i64 v4, v6",
	"  v10 = add.i64 v9, v8",
	"  v11 = add.i64 v10, v1",
	"  store.i32 [v2+0], 99 align 4",
	"  ret v11",
	"}",
	"func $m_by_address5 global msabi (i64 v1, i64 v2, i64 v3, i64 v4, blk A0 s0) -> i64 {",
	"  slot s0 size 12 align 4 taken",
	"b0:",
	"  v5 = slotaddr s0",
	"  v6 = load.i32 [v5+0] align 4",
	"  v7 = sext.i64.i32 v6",
	"  v8 = load.i32 [v5+8] align 4",
	"  v9 = sext.i64.i32 v8",
	"  v10 = add.i64 v1, v2",
	"  v11 = add.i64 v10, v3",
	"  v12 = add.i64 v11, v4",
	"  v13 = add.i64 v12, v7",
	"  v14 = add.i64 v13, v9",
	"  ret v14",
	"}",
	"func $m_small global msabi (blk A1 s0, blk A4 s1, blk A3 s2, blk A2 s3) -> i64 {",
	"  slot s0 size 1 align 1 taken",
	"  slot s1 size 8 align 8 taken",
	"  slot s2 size 4 align 4 taken",
	"  slot s3 size 2 align 2 taken",
	"b0:",
	"  v1 = slotaddr s0",
	"  v2 = load.i8 [v1+0] align 1",
	"  v3 = zext.i64.i8 v2",
	"  v4 = slotaddr s1",
	"  v5 = load.f64 [v4+0] align 8",
	"  v6 = fptosi.i64.f64 v5",
	"  v7 = mul.i64 v6, 10",
	"  v8 = add.i64 v3, v7",
	"  v9 = slotaddr s2",
	"  v10 = load.i32 [v9+0] align 4",
	"  v11 = sext.i64.i32 v10",
	"  v12 = mul.i64 v11, 100",
	"  v13 = add.i64 v8, v12",
	"  v14 = slotaddr s3",
	"  v15 = load.i16 [v14+0] align 2",
	"  v16 = sext.i64.i16 v15",
	"  v17 = mul.i64 v16, 1000",
	"  v18 = add.i64 v13, v17",
	"  ret v18",
	"}",
	"func $m_big global msabi (blk A6 s0, i64 v1) -> i64 {",
	"  slot s0 size 200 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = load.i64 [v2+0] align 8",
	"  v4 = load.i64 [v2+192] align 8",
	"  v5 = add.i64 v3, v4",
	"  v6 = add.i64 v5, v1",
	"  ret v6",
	"}",
	"func $m_hidden global msabi (i64 v1) -> blk A5 {",
	"  slot s0 size 24 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i64 [v2+0], v1 align 8",
	"  v3 = add.i64 v1, 1",
	"  store.i64 [v2+8], v3 align 8",
	"  v4 = add.i64 v1, 2",
	"  store.i64 [v2+16], v4 align 8",
	"  ret v2",
	"}",
	"func $m_ret4 global msabi (i64 v1) -> blk A3 {",
	"  slot s0 size 4 align 4 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  v3 = trunc.i32.i64 v1",
	"  store.i32 [v2+0], v3 align 4",
	"  ret v2",
	"}",
	"func $m_ret8d global msabi (f64 v1) -> blk A4 {",
	"  slot s0 size 8 align 8 taken",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.f64 [v2+0], v1 align 8",
	"  ret v2",
	"}",
	"func $m_narrow global msabi (i8 v1, i16 v2, i32 v3) -> i64 {",
	"b0:",
	"  v4 = sext.i64.i8 v1",
	"  v5 = sext.i64.i16 v2",
	"  v6 = sext.i64.i32 v3",
	"  v7 = add.i64 v4, v5",
	"  v8 = add.i64 v7, v6",
	"  ret v8",
	"}",
	"func $m_ret_char global msabi (i64 v1) -> i8 {",
	"b0:",
	"  v2 = trunc.i8.i64 v1",
	"  ret v2",
	"}",
	"func $m_xmm global msabi (f64 v1) -> f64 {",
	"b0:",
	"  v40 = const.f64 0x3ff0000000000000",
	"  v41 = const.f64 0x4000000000000000",
	"  v42 = const.f64 0x4008000000000000",
	"  v43 = const.f64 0x4010000000000000",
	"  v44 = const.f64 0x4014000000000000",
	"  v45 = const.f64 0x4018000000000000",
	"  v46 = const.f64 0x401c000000000000",
	"  v47 = const.f64 0x4020000000000000",
	"  v48 = const.f64 0x4022000000000000",
	"  v49 = const.f64 0x4024000000000000",
	"  v50 = const.f64 0x4026000000000000",
	"  v51 = const.f64 0x4028000000000000",
	"  v2 = fmul.f64 v1, v40",
	"  v3 = fmul.f64 v1, v41",
	"  v4 = fmul.f64 v1, v42",
	"  v5 = fmul.f64 v1, v43",
	"  v6 = fmul.f64 v1, v44",
	"  v7 = fmul.f64 v1, v45",
	"  v8 = fmul.f64 v1, v46",
	"  v9 = fmul.f64 v1, v47",
	"  v10 = fmul.f64 v1, v48",
	"  v11 = fmul.f64 v1, v49",
	"  v12 = fmul.f64 v1, v50",
	"  v13 = fmul.f64 v1, v51",
	"  v14 = fadd.f64 v2, v3",
	"  v15 = fadd.f64 v14, v4",
	"  v16 = fadd.f64 v15, v5",
	"  v17 = fadd.f64 v16, v6",
	"  v18 = fadd.f64 v17, v7",
	"  v19 = fadd.f64 v18, v8",
	"  v20 = fadd.f64 v19, v9",
	"  v21 = fadd.f64 v20, v10",
	"  v22 = fadd.f64 v21, v11",
	"  v23 = fadd.f64 v22, v12",
	"  v24 = fadd.f64 v23, v13",
	"  ret v24",
	"}",
	NULL
};

/* A module taken through the code generator and the assembler and loaded. */
struct unit {
	struct zc_diag diag;
	struct ir_module module;
	struct zc_buf text;
	struct zc_obj obj;
	struct x64run_image image;
	int has_module;
	int has_object;
	int loaded;
};

static struct x64run_import imports[16];
static size_t import_count;

/* Returns the address of a function as an ordinary pointer. */
static void *
function_address(
	void (*function)(void))
{
	void *address;

	memcpy(&address, &function, sizeof(address));
	return address;
}

/* Fills the import table once: the assembly functions generated code may call. */
static void
fill_imports(void)
{
#if defined(__x86_64__) || defined(__amd64__)
	if (import_count != 0)
		return;

	imports[import_count].name = "ms_probe";
	imports[import_count++].address = function_address(ms_probe);
	imports[import_count].name = "ms_probe_dbl";
	imports[import_count++].address = function_address(ms_probe_dbl);
	imports[import_count].name = "ms_probe_i8";
	imports[import_count++].address = function_address(ms_probe_i8);
	imports[import_count].name = "ms_probe_ref";
	imports[import_count++].address = function_address(ms_probe_ref);
	imports[import_count].name = "ms_probe_hid24";
	imports[import_count++].address = function_address(ms_probe_hid24);
	imports[import_count].name = "ms_probe_hid12";
	imports[import_count++].address = function_address(ms_probe_hid12);
	imports[import_count].name = "memcpy";
	imports[import_count++].address = function_address((void (*)(void))memcpy);
	imports[import_count].name = "sysv_trash";
	imports[import_count++].address = function_address(sysv_trash);
#if HAVE_HOST_MS
	imports[import_count].name = "host_ms_mix";
	imports[import_count++].address = function_address((void (*)(void))host_ms_mix);
	imports[import_count].name = "host_ms_sum12";
	imports[import_count++].address = function_address((void (*)(void))host_ms_sum12);
	imports[import_count].name = "host_ms_make";
	imports[import_count++].address = function_address((void (*)(void))host_ms_make);
#endif
#endif
}

/* Joins the lines of a fixed module into text. */
static void
join_lines(
	struct zc_buf *out,
	const char *const *lines)
{
	size_t index;

	for (index = 0;
	     lines[index] != NULL;
	     index++) {
		zc_buf_puts(out, lines[index]);
		zc_buf_putc(out, '\n');
	}
}

/* Compiles the module text and loads it: each step is checked.  Returns 0 when the module is loaded. */
static int
unit_open(
	struct unit *unit,
	const char *text,
	int optimize)
{
	char message[256];
	int status;

	memset(unit, 0, sizeof(*unit));
	fill_imports();
	zc_diag_init(&unit->diag, "test_x64_ms_run", stderr);
	zc_buf_init(&unit->text);
	zc_obj_init(&unit->obj, &zc_target_x86_64);
	ir_module_init(&unit->module, &zc_target_x86_64, &unit->diag);
	unit->has_module = 1;

	status = ir_parse(text, strlen(text), "unit.ir", &unit->module);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	status = ir_verify(&unit->module, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	status = cg_compile(&unit->module, optimize, &unit->text, &unit->diag);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	status = as_assemble("unit.s", (const char *)unit->text.data, unit->text.length, &zc_target_x86_64, &unit->obj, &unit->diag);
	CHECK_I64(status, 0);
	CHECK_U64(unit->diag.error_count, 0);
	if (status != 0)
		return -1;

	unit->has_object = 1;
	message[0] = '\0';
	status = x64run_load(&unit->obj, imports, import_count, &unit->image, message, sizeof(message));
	if (status != 0)
		printf("  load: %s\n", message);

	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	unit->loaded = 1;
	return 0;
}

/* Returns the host address of a function of a loaded unit. */
static void *
unit_symbol(
	const struct unit *unit,
	const char *name)
{
	void *address;

	address = x64run_symbol(&unit->image, &unit->obj, name);
	if (address == NULL)
		printf("  no symbol %s\n", name);

	CHECK(address != NULL);
	return address;
}

/* Frees a unit and unmaps its code. */
static void
unit_close(
	struct unit *unit)
{
	if (unit->loaded)
		x64run_unload(&unit->image);

	zc_obj_free(&unit->obj);
	zc_buf_free(&unit->text);
	if (unit->has_module)
		ir_module_free(&unit->module);
}

/* The bits of a double. */
static uint64_t
bits_of_double(
	double value)
{
	uint64_t bits;

	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* The double of some bits. */
static double
double_of_bits(
	uint64_t bits)
{
	double value;

	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* The bits of a float. */
static uint32_t
bits_of_float(
	float value)
{
	uint32_t bits;

	memcpy(&bits, &value, sizeof(bits));
	return bits;
}

/* Calls a generated function that takes the address of a result area in the first argument. */
static uint64_t
call_with_area(
	void *address,
	uint64_t *area)
{
	uint64_t (*function)(uint64_t *);

	memcpy(&function, &address, sizeof(function));
	return function(area);
}

/* Tells whether the generated text keeps a value below the stack pointer: a negative displacement from rsp. */
static int
text_uses_below_rsp(
	const struct zc_buf *text)
{
	const char *start;
	const char *at;
	const char *back;

	start = (const char *)text->data;
	at = start;
	for (;;) {
		at = strstr(at, "(%rsp)");
		if (at == NULL)
			return 0;

		back = at;
		while (back > start && back[-1] >= '0' && back[-1] <= '9')
			back--;

		if (back < at && back > start && back[-1] == '-')
			return 1;

		at++;
	}
}

/* Clears the record the assembly functions write. */
static void
clear_record(void)
{
	memset(ms_rec, 0, sizeof(ms_rec));
}

/* Checks the stack pointer the assembly function saw at its entry: after the return address it is 16 aligned. */
static void
check_entry_alignment(void)
{
	CHECK_U64(ms_rec[12] & 15U, 8);
}

/* Generated code calls the assembly functions: the arguments, the shadow space and the results. */
static void
test_calls(
	const struct unit *unit,
	int optimize)
{
	uint64_t area[4];
	uint64_t guard;
	void *address;
	unsigned long failures_before;

	failures_before = check_failures;

	/* Seven integers: rcx, rdx, r8, r9 and three stack slots; the callee overwrites its shadow space. */
	clear_record();
	memset(area, 0, sizeof(area));
	address = unit_symbol(unit, "d1_ints7");
	guard = call_with_area(address, area);
	CHECK_U64(guard, 0);
	CHECK_U64(area[0], PAIR64(0x11223344, 0x55667788));
	CHECK_U64(ms_rec[0], 11);
	CHECK_U64(ms_rec[1], 22);
	CHECK_U64(ms_rec[2], 33);
	CHECK_U64(ms_rec[3], 44);
	CHECK_U64(ms_rec[8], 55);
	CHECK_U64(ms_rec[9], 66);
	CHECK_U64(ms_rec[10], 77);
	check_entry_alignment();

	/* No argument: the shadow space is still reserved, and the stack is aligned. */
	clear_record();
	address = unit_symbol(unit, "d1_noargs");
	guard = call_with_area(address, area);
	CHECK_U64(guard, 0);
	CHECK_U64(area[0], PAIR64(0x11223344, 0x55667788));
	check_entry_alignment();

	/* Integer, double, integer, double, double, integer: the slot of the argument decides its register. */
	clear_record();
	address = unit_symbol(unit, "d1_mixed");
	call_with_area(address, area);
	CHECK_U64(ms_rec[0], 100);
	CHECK_U64(ms_rec[5], bits_of_double(1.5));
	CHECK_U64(ms_rec[2], 300);
	CHECK_U64(ms_rec[7], bits_of_double(2.5));
	CHECK_U64(ms_rec[8], bits_of_double(3.5));
	CHECK_U64(ms_rec[9], 600);
	check_entry_alignment();

	/* A float is in the low half of xmm0. */
	clear_record();
	address = unit_symbol(unit, "d1_float");
	call_with_area(address, area);
	CHECK_U64(ms_rec[4] & 0xffffffffU, bits_of_float(1.5f));

	/* A double comes back in xmm0. */
	clear_record();
	address = unit_symbol(unit, "d1_ret_double");
	call_with_area(address, area);
	CHECK_U64(area[0], bits_of_double(2.5));

	/* A char comes back in al: the caller must not rely on the other bytes of rax. */
	clear_record();
	address = unit_symbol(unit, "d1_ret_char");
	call_with_area(address, area);
	CHECK_I64((int64_t)area[0], -123);
	CHECK_U64(area[1], 0x85);
	CHECK_U64(ms_rec[0] & 0xffffffffU, 1);

	/* Aggregates of 1, 2, 4 and 8 bytes are integers of their size, even a structure of one double. */
	clear_record();
	address = unit_symbol(unit, "d1_small_aggs");
	call_with_area(address, area);
	CHECK_U64(ms_rec[0] & 0xffU, 0x5a);
	CHECK_U64(ms_rec[1], bits_of_double(3.5));
	CHECK_U64(ms_rec[2] & 0xffffffffU, 0x12345678U);
	CHECK_U64(ms_rec[3] & 0xffffU, 0x1234);

	/* A 12-byte aggregate is passed by the address of a copy, 16 aligned, and the callee's writes do not reach the original. */
	clear_record();
	address = unit_symbol(unit, "d1_by_address");
	call_with_area(address, area);
	CHECK_U64(ms_rec[0] & 15U, 0);
	CHECK_U64(ms_rec[1], 5);
	CHECK_U64(ms_rec[13], PAIR64(0x22222222, 0x11111111));
	CHECK_U64(ms_rec[14] & 0xffffffffU, 0x33333333U);
	CHECK_U64(area[0], 0x11111111);

	/* A 200-byte aggregate is copied by memcpy before the call. */
	clear_record();
	address = unit_symbol(unit, "d1_big");
	call_with_area(address, area);
	CHECK_U64(ms_rec[0] & 15U, 0);
	CHECK_U64(ms_rec[1], 5);
	CHECK_U64(ms_rec[13], PAIR64(0x11111111, 0x22222222));
	CHECK_U64(ms_rec[14], PAIR64(0x33333333, 0x44444444));
	CHECK_U64(area[0], PAIR64(0x11111111, 0x22222222));

	/* A 24-byte result: the address is the first argument (rcx), and the others move up one slot. */
	clear_record();
	address = unit_symbol(unit, "d1_hidden24");
	memset(area, 0, sizeof(area));
	{
		uint64_t result[3];

		memset(result, 0, sizeof(result));
		call_with_area(address, result);
		CHECK_U64(result[0], PAIR64(0xA1A1A1A1, 0xA1A1A1A1));
		CHECK_U64(result[1], PAIR64(0xA2A2A2A2, 0xA2A2A2A2));
		CHECK_U64(result[2], PAIR64(0xA3A3A3A3, 0xA3A3A3A3));
	}

	CHECK_U64(ms_rec[1], 7);
	CHECK(ms_rec[0] != 0);
	CHECK_U64(ms_rec[0] & 7U, 0);

	/* A 12-byte result likewise; two arguments are in rdx and r8. */
	clear_record();
	address = unit_symbol(unit, "d1_hidden12");
	{
		uint64_t result[2];

		memset(result, 0, sizeof(result));
		call_with_area(address, result);
		CHECK_U64(result[0], PAIR64(0xA1A1A1A1, 0xA1A1A1A1));
		CHECK_U64(result[1], 0xA2A2A2A2U);
	}

	CHECK_U64(ms_rec[1], 9);
	CHECK_U64(ms_rec[2], 8);

	/* Results of 4 and 8 bytes come back in rax. */
	clear_record();
	address = unit_symbol(unit, "d1_ret_small_aggs");
	call_with_area(address, area);
	CHECK_U64(area[0], 0x55667788U);
	CHECK_U64(area[1], PAIR64(0x11223344, 0x55667788));

	/* A variable argument list: the doubles are in xmm and in the integer register of their slot. */
	clear_record();
	address = unit_symbol(unit, "d1_variadic");
	call_with_area(address, area);
	CHECK_U64(ms_rec[0], 0x1234);
	CHECK_U64(ms_rec[1], bits_of_double(1.5));
	CHECK_U64(ms_rec[5], bits_of_double(1.5));
	CHECK_U64(ms_rec[2], bits_of_double(2.5));
	CHECK_U64(ms_rec[6], bits_of_double(2.5));
	CHECK_U64(ms_rec[3] & 0xffffffffU, 3);
	check_entry_alignment();

	/* A call with no prototype does the same for every double. */
	clear_record();
	address = unit_symbol(unit, "d1_unprototyped");
	call_with_area(address, area);
	CHECK_U64(ms_rec[0], bits_of_double(1.5));
	CHECK_U64(ms_rec[4], bits_of_double(1.5));
	CHECK_U64(ms_rec[1], 5);

	/* A call through a register: the register that holds the callee is not one of the argument registers. */
	clear_record();
	address = unit_symbol(unit, "d1_indirect");
	call_with_area(address, area);
	CHECK_U64(area[0], PAIR64(0x11223344, 0x55667788));
	CHECK_U64(ms_rec[0], 1);
	CHECK_U64(ms_rec[1], 2);
	CHECK_U64(ms_rec[2], 3);
	CHECK_U64(ms_rec[3], 4);
	CHECK_U64(ms_rec[8], 5);

	if (check_failures != failures_before)
		printf("  in the calls, optimize %d\n", optimize);
}

#if HAVE_HOST_MS
/* Generated code calls functions of the host compiler's Microsoft convention, and the host compiler calls generated ones. */
static void
test_against_host_compiler(
	const struct unit *unit)
{
	typedef int64_t (HOST_MS *sum8_t)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
	typedef double (HOST_MS *mix_t)(int64_t, double, int, double, double, float);
	typedef int64_t (HOST_MS *address_t)(struct host_twelve, int64_t);
	typedef struct host_big (HOST_MS *hidden_t)(int64_t);
	uint64_t area[5];
	struct host_twelve twelve;
	struct host_big big;
	void *address;
	union {
		sum8_t sum8;
		mix_t mix;
		address_t by_address;
		hidden_t hidden;
	} entry;

	/* Generated code to the host's convention: a + 2b + c + 3d + 5e + 7f = 10 + 3 + 3 + 7.5 + 20 + 35 = 78.5. */
	memset(area, 0, sizeof(area));
	call_with_area(unit_symbol(unit, "d1_host"), area);
	CHECK_U64(area[0], bits_of_double(78.5));
	CHECK_I64((int64_t)area[1], 1 + 20 + 300 + 4000);
	CHECK_I64((int64_t)area[2], 100);
	CHECK_I64((int64_t)area[3], 110);
	CHECK_I64((int64_t)area[4], 120);

	/* The host's convention to generated code. */
	address = unit_symbol(unit, "m_sum8");
	memcpy(&entry.sum8, &address, sizeof(address));
	CHECK_I64(entry.sum8(1, 2, 3, 4, 5, 6, 7, 8), 1 + 2 * 2 + 3 * 3 + 4 * 4 + 5 * 5 + 6 * 6 + 7 * 7 + 8 * 8);
	address = unit_symbol(unit, "m_mix");
	memcpy(&entry.mix, &address, sizeof(address));
	CHECK_U64(bits_of_double(entry.mix(100, 1.5, 7, 2.5, 0.25, 1.0f)), bits_of_double(125.75));
	address = unit_symbol(unit, "m_by_address");
	memcpy(&entry.by_address, &address, sizeof(address));
	twelve.a = 1;
	twelve.b = 20;
	twelve.c = 300;
	CHECK_I64(entry.by_address(twelve, 4000), 4321);
	CHECK_I64(twelve.a, 1);
	address = unit_symbol(unit, "m_hidden");
	memcpy(&entry.hidden, &address, sizeof(address));
	big = entry.hidden(50);
	CHECK_I64(big.a, 50);
	CHECK_I64(big.b, 51);
	CHECK_I64(big.c, 52);
}
#endif

/* Calls a generated function through the trampoline. */
struct tramp_result {
	uint64_t rax;
	uint64_t xmm0;
	uint64_t status;
};

/* Runs one call and checks that every guard value and the stack pointer came back. */
static struct tramp_result
run_tramp(
	void *function,
	const uint64_t *args,
	const double *xargs)
{
	struct tramp_result result;
	uint64_t out[3];

	out[0] = out[1] = out[2] = 0xdeadU;
	ms_tramp(function, args, xargs, out);
	result.rax = out[0];
	result.xmm0 = out[1];
	result.status = out[2];
	CHECK_U64(result.status, 0);
	return result;
}

/* The trampoline itself: a function that changes rbx, rsi and xmm6 is reported as having done so, and nothing else. */
static void
test_trampoline_detects(void)
{
	uint64_t args[8];
	double xargs[4];
	uint64_t out[3];

	memset(args, 0, sizeof(args));
	memset(xargs, 0, sizeof(xargs));
	out[0] = out[1] = out[2] = 0;
#if defined(__x86_64__) || defined(__amd64__)
	ms_tramp(function_address(ms_bad), args, xargs, out);
#endif
	CHECK_U64(out[2], 0x1U | 0x20U | 0x80U);
}

/* The trampoline calls generated functions defined with the convention. */
static void
test_definitions(
	const struct unit *unit,
	int optimize)
{
	uint64_t args[8];
	double xargs[4];
	struct tramp_result result;
	uint64_t buffer[3];
	uint32_t words[3];
	uint32_t extra[3];
	unsigned index;
	int64_t expected;
	unsigned long failures_before;

	failures_before = check_failures;
	memset(xargs, 0, sizeof(xargs));

	/* Eight integers: rcx, rdx, r8, r9, then the four stack slots above the shadow space. */
	for (index = 0; index < 8; index++)
		args[index] = 10 * (index + 1) + index;

	expected = 0;
	for (index = 0; index < 8; index++)
		expected += (int64_t)(index + 1) * (int64_t)args[index];

	result = run_tramp(unit_symbol(unit, "m_sum8"), args, xargs);
	CHECK_I64((int64_t)result.rax, expected);

	/* Integer, double, int with garbage in the upper half, double, and two on the stack. */
	memset(args, 0, sizeof(args));
	args[0] = 100;
	args[2] = PAIR64(0xFFFFFFFF, 7);
	args[4] = bits_of_double(0.25);
	args[5] = PAIR64(0xDEADBEEF, bits_of_float(1.0f));
	xargs[1] = 1.5;
	xargs[3] = 2.5;
	result = run_tramp(unit_symbol(unit, "m_mix"), args, xargs);
	CHECK_U64(result.xmm0, bits_of_double(125.75));

	/* A call to a System V function that destroys rsi, rdi and all XMM registers in the middle. */
	memset(args, 0, sizeof(args));
	memset(xargs, 0, sizeof(xargs));
	args[0] = 1000;
	args[1] = 20;
	clear_record();
	result = run_tramp(unit_symbol(unit, "m_call_sysv"), args, xargs);
	CHECK_I64((int64_t)result.rax, 4040);
	CHECK_U64(ms_rec[16] & 15U, 8);

	/* An aggregate by address: the function reads it, and writes only its own copy. */
	words[0] = 1;
	words[1] = 20;
	words[2] = 300;
	memset(args, 0, sizeof(args));
	args[0] = (uint64_t)(uintptr_t)words;
	args[1] = 4000;
	result = run_tramp(unit_symbol(unit, "m_by_address"), args, xargs);
	CHECK_I64((int64_t)result.rax, 4321);
	CHECK_U64(words[0], 1);

	/* A 200-byte aggregate by address: the copy in the function calls memcpy, after rdx has been saved. */
	{
		uint64_t big[25];

		memset(big, 0, sizeof(big));
		big[0] = 1000;
		big[24] = 20000;
		memset(args, 0, sizeof(args));
		args[0] = (uint64_t)(uintptr_t)big;
		args[1] = 300000;
		result = run_tramp(unit_symbol(unit, "m_big"), args, xargs);
		CHECK_I64((int64_t)result.rax, 321000);
	}

	/* The address of the aggregate in the fifth slot is read from the stack. */
	extra[0] = 5;
	extra[1] = 6;
	extra[2] = 7;
	memset(args, 0, sizeof(args));
	args[0] = 1;
	args[1] = 2;
	args[2] = 3;
	args[3] = 4;
	args[4] = (uint64_t)(uintptr_t)extra;
	result = run_tramp(unit_symbol(unit, "m_by_address5"), args, xargs);
	CHECK_I64((int64_t)result.rax, 1 + 2 + 3 + 4 + 5 + 7);

	/* Aggregates of 1, 2, 4 and 8 bytes arrive as integers whose upper bytes are not defined. */
	memset(args, 0, sizeof(args));
	args[0] = PAIR64(0x12345678, 0x00000007);
	args[1] = bits_of_double(3.0);
	args[2] = PAIR64(0xCAFEBABE, 5);
	args[3] = PAIR64(0xBEEF0000, 0x0009);
	result = run_tramp(unit_symbol(unit, "m_small"), args, xargs);
	CHECK_I64((int64_t)result.rax, 7 + 10 * 3 + 100 * 5 + 1000 * 9);

	/* A result of 24 bytes is written where rcx points, and rax returns that address; the argument is in rdx. */
	memset(args, 0, sizeof(args));
	memset(buffer, 0, sizeof(buffer));
	args[0] = (uint64_t)(uintptr_t)buffer;
	args[1] = 77;
	result = run_tramp(unit_symbol(unit, "m_hidden"), args, xargs);
	CHECK_U64(result.rax, (uint64_t)(uintptr_t)buffer);
	CHECK_U64(buffer[0], 77);
	CHECK_U64(buffer[1], 78);
	CHECK_U64(buffer[2], 79);

	/* Results of 4 and 8 bytes are in rax, even a structure of one double. */
	memset(args, 0, sizeof(args));
	args[0] = PAIR64(0x01020304, 0x0A0B0C0D);
	result = run_tramp(unit_symbol(unit, "m_ret4"), args, xargs);
	CHECK_U64(result.rax & 0xffffffffU, 0x0A0B0C0DU);
	memset(args, 0, sizeof(args));
	xargs[0] = 6.5;
	result = run_tramp(unit_symbol(unit, "m_ret8d"), args, xargs);
	CHECK_U64(result.rax, bits_of_double(6.5));

	/* Narrow arguments: nothing is assumed about the upper bits of the registers. */
	memset(args, 0, sizeof(args));
	memset(xargs, 0, sizeof(xargs));
	args[0] = PAIR64(0xDEAD0000, 0x00000085);
	args[1] = PAIR64(0xBEEF0000, 0x00008001);
	args[2] = PAIR64(0xCAFE0000, 0x80000002U);
	result = run_tramp(unit_symbol(unit, "m_narrow"), args, xargs);
	CHECK_I64((int64_t)result.rax, (int64_t)-123 - 32767 - (int64_t)2147483646);

	/* A narrow result: the low byte is the value. */
	memset(args, 0, sizeof(args));
	args[0] = PAIR64(0x12345678, 0x9ABCDEF3U);
	result = run_tramp(unit_symbol(unit, "m_ret_char"), args, xargs);
	CHECK_U64(result.rax & 0xffU, 0xF3);

	/* Twelve live doubles need xmm6 and above; the function keeps the caller's xmm6 to xmm15. */
	memset(args, 0, sizeof(args));
	memset(xargs, 0, sizeof(xargs));
	xargs[0] = 1.5;
	result = run_tramp(unit_symbol(unit, "m_xmm"), args, xargs);
	CHECK_U64(result.xmm0, bits_of_double(117.0));
	if (double_of_bits(result.xmm0) != 117.0)
		printf("  m_xmm returned %g\n", double_of_bits(result.xmm0));

	if (check_failures != failures_before)
		printf("  in the definitions, optimize %d\n", optimize);
}

/* The generated code never touches memory below the stack pointer, and an MS function saves the registers the convention keeps. */
static void
test_frames(
	const struct unit *unit)
{
	const char *text;
	const char *function;
	const char *end;
	const char *at;
	char word[64];

	/* No negative displacement from rsp anywhere in the text. */
	CHECK(!text_uses_below_rsp(&unit->text));

	/* The functions of the convention save and restore rsi, rdi and xmm6 to xmm15: one movaps each way for each register. */
	text = (const char *)unit->text.data;
	function = strstr(text, "m_sum8:");
	CHECK(function != NULL);
	if (function != NULL) {
		end = strstr(function, ".size");
		if (end == NULL)
			end = text + strlen(text);

		for (at = function; at < end; at++) {
			if (strncmp(at, "movaps %xmm6,", 13) == 0 || strncmp(at, "movaps\t%xmm6,", 13) == 0)
				break;
		}

		CHECK(at < end);
	}

	/* A function of the default convention keeps no such saves: m_sum8 is the only one of the first functions to name xmm15. */
	sprintf(word, "d1_noargs:");
	function = strstr(text, word);
	CHECK(function != NULL);
	if (function != NULL) {
		end = strstr(function, ".size");
		at = strstr(function, "%xmm15");
		CHECK(at == NULL || at > end);
	}
}

/* Runs the tests on the module compiled with and without optimization. */
static void
test_ms_abi(void)
{
	struct zc_buf text;
	struct unit unit;
	int optimize;

	zc_buf_init(&text);
	join_lines(&text, text_aggs);
	join_lines(&text, text_calls);
	join_lines(&text, text_defs);
	for (optimize = 0;
	     optimize <= 1;
	     optimize++) {
		if (unit_open(&unit, (const char *)text.data, optimize) == 0) {
			test_calls(&unit, optimize);
			test_definitions(&unit, optimize);
#if HAVE_HOST_MS
			test_against_host_compiler(&unit);
#endif
			test_frames(&unit);
		}

		unit_close(&unit);
	}

	zc_buf_free(&text);
}

/* Runs every test of this program and reports the counts. */
int
main(void)
{
	int status;

	if (host_is_x86_64) {
		test_trampoline_detects();
		test_ms_abi();
		status = check_report("test_x64_ms_run");
	} else {
		printf("test_x64_ms_run: SKIP not an x86_64 host\n");
		status = 1;
	}

	return status;
}
