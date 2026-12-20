/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef LIBC_SETJMP_H
#define LIBC_SETJMP_H

#ifdef __cplusplus
extern "C" {
#endif

#include <features.h>
#include <signal.h>

#if defined(__x86_64__) || defined(__i386__) || defined(__aarch64__) ||       \
	defined(__riscv) || defined(__arm__) || defined(__powerpc__) ||        \
	defined(__m68k__)
/*
 * The number of machine words kept for the resumable state.
 *
 * The layout rule is one line: the saved registers come first, one word
 * per slot, then the signal mask flag and the mask.  Thirty-two words hold
 * the largest set the targets save (26 on 64-bit RISC-V and 32-bit ARM)
 * and leave room for state a later processor adds.  PowerPC saves the 18
 * callee-saved floating-point registers as well (58 words on 32-bit
 * PowerPC), so it keeps 64.  Each target's assembly lists its own slots.
 */
#if defined(__powerpc__)
#define __ZED_JMP_BUF_WORDS 64
#else
#define __ZED_JMP_BUF_WORDS 32
#endif

/*
 * One resumable point of a program, recorded by setjmp or sigsetjmp.
 *
 * The buffer belongs to the caller and stays valid until the function
 * that recorded it returns.  sigjmp_buf is the same type, so a jump made
 * with either family finds the mask flag where the other left it.
 *
 * The tag names this layout.  The C library also keeps the jumps of an
 * older layout, whose setjmp was a macro, for programs built before it;
 * they take a different buffer and live under the plain symbol names, so
 * the two never meet in one program.
 */
typedef struct __zed_jmp_buf_v2 {
	long __state[__ZED_JMP_BUF_WORDS];
	int __save_mask;
	sigset_t __mask;
} jmp_buf[1];

/* The buffer sigsetjmp and siglongjmp use: the same one as setjmp's. */
typedef jmp_buf sigjmp_buf;

/*
 * setjmp, _setjmp and sigsetjmp are real functions.  The second return
 * carries the value the jump passed in the return register, so nothing
 * reads the buffer again after the jump, whatever the argument
 * expression names by then.
 *
 * The functions of this layout have their own symbols.  A compiler that
 * knows assembler labels keeps the standard names in the program and
 * only binds them to those symbols; any other compiler is given the
 * symbols' names by macros.
 */
#if defined(__GNUC__) || defined(__clang__)
int setjmp(jmp_buf) __asm__("__zed_setjmp_v2") __attribute__((__returns_twice__));
int sigsetjmp(sigjmp_buf, int) __asm__("__zed_sigsetjmp_v2") __attribute__((__returns_twice__));
void longjmp(jmp_buf, int) __asm__("__zed_longjmp_v2") __attribute__((__noreturn__));
void siglongjmp(sigjmp_buf, int) __asm__("__zed_siglongjmp_v2") __attribute__((__noreturn__));
#if __KERN_LEGACY_VISIBLE
int _setjmp(jmp_buf) __asm__("__zed_setjmp_v2") __attribute__((__returns_twice__));
void _longjmp(jmp_buf, int) __asm__("__zed_longjmp_v2") __attribute__((__noreturn__));
#endif
#else
#define setjmp __zed_setjmp_v2
#define sigsetjmp __zed_sigsetjmp_v2
#define longjmp __zed_longjmp_v2
#define siglongjmp __zed_siglongjmp_v2
int __zed_setjmp_v2(jmp_buf) __attribute__((__returns_twice__));
int __zed_sigsetjmp_v2(sigjmp_buf, int) __attribute__((__returns_twice__));
void __zed_longjmp_v2(jmp_buf, int) __attribute__((__noreturn__));
void __zed_siglongjmp_v2(sigjmp_buf, int) __attribute__((__noreturn__));
#if __KERN_LEGACY_VISIBLE
#define _setjmp __zed_setjmp_v2
#define _longjmp __zed_longjmp_v2
#endif
#endif
#else
/*
 * A target without a hand-written save routine (none of the platforms
 * today) lets the compiler record the state through __builtin_setjmp,
 * whose buffer is five words.
 * __builtin_setjmp returns only one on the second return, so the value is
 * read back from the buffer, and the argument expression is evaluated
 * again then: it must still name the same buffer.
 */
typedef struct {
	void *context[5];
	int result;
} jmp_buf[1];

#define setjmp(environment)                                                    \
	(__builtin_setjmp((environment)[0].context) ? (environment)[0].result  \
						    : 0)
void longjmp(jmp_buf, int) __attribute__((__noreturn__));

/* The buffer of sigsetjmp: a jump buffer and the mask it may restore. */
typedef struct {
	jmp_buf jump;
	sigset_t mask;
	int save_mask;
} sigjmp_buf[1];

#define sigsetjmp(environment, save)                                           \
	(((environment)[0].save_mask = (save) != 0),                           \
	 (void)((environment)[0].save_mask &&                                  \
		sigprocmask(SIG_SETMASK, NULL, &(environment)[0].mask)),       \
	 setjmp((environment)[0].jump))

/* The jump of sigsetjmp, which puts back the mask it kept. */
void siglongjmp(sigjmp_buf, int) __attribute__((__noreturn__));

#if __KERN_LEGACY_VISIBLE
#define _setjmp(environment) setjmp(environment)
void _longjmp(jmp_buf, int) __attribute__((__noreturn__));
#endif
#endif

#ifdef __cplusplus
}
#endif

#endif
