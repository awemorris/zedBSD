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

/*
 * The number of machine words kept for the resumable state.
 *
 * The same number serves every target, so the layout rule is one line:
 * the saved registers come first, one word per slot, then the signal mask
 * flag and the mask.  Thirty-two words hold the largest set any target
 * saves today (26 on 64-bit RISC-V and 32-bit ARM) and leave room for
 * state a later processor adds.  Each target's assembly lists its own
 * slots.
 */
#define __ZED_JMP_BUF_WORDS 32

/*
 * One resumable point of a program, recorded by setjmp or sigsetjmp.
 *
 * The buffer belongs to the caller and stays valid until the function
 * that recorded it returns.  sigjmp_buf is the same type, so a jump made
 * with either family finds the mask flag where the other left it.
 */
typedef struct {
	long __state[__ZED_JMP_BUF_WORDS];
	int __save_mask;
	sigset_t __mask;
#if !defined(__x86_64__) && !defined(__i386__) && !defined(__aarch64__) && \
	!defined(__riscv) && !defined(__arm__)
	int __result;
#endif
} jmp_buf[1];

/* The buffer sigsetjmp and siglongjmp use: the same one as setjmp's. */
typedef jmp_buf sigjmp_buf;

#if defined(__x86_64__) || defined(__i386__) || defined(__aarch64__) ||       \
	defined(__riscv) || defined(__arm__)
/*
 * setjmp, _setjmp and sigsetjmp are real functions.  The second return
 * carries the value longjmp passed in the return register, so nothing
 * reads the buffer again after the jump, whatever the argument
 * expression names by then.
 */
int setjmp(jmp_buf) __attribute__((__returns_twice__));
int sigsetjmp(sigjmp_buf, int) __attribute__((__returns_twice__));
#if __KERN_LEGACY_VISIBLE
int _setjmp(jmp_buf) __attribute__((__returns_twice__));
#endif
#else
/*
 * Targets without a hand-written save routine let the compiler record the
 * state.  __builtin_setjmp returns only one on the second return, so the
 * value is read back from the buffer, and the argument expression is
 * evaluated again then: it must still name the same buffer.
 */
#define setjmp(environment)                                                    \
	(__builtin_setjmp((void **)(environment)[0].__state)                   \
		 ? (environment)[0].__result                                   \
		 : ((environment)[0].__save_mask = 0))

#define sigsetjmp(environment, save)                                           \
	(((environment)[0].__save_mask = (save) != 0),                         \
	 (void)((environment)[0].__save_mask &&                                \
		sigprocmask(SIG_SETMASK, NULL, &(environment)[0].__mask)),     \
	 __builtin_setjmp((void **)(environment)[0].__state)                   \
		 ? (environment)[0].__result                                   \
		 : 0)

#if __KERN_LEGACY_VISIBLE
#define _setjmp(environment) setjmp(environment)
#endif
#endif

/*
 * The jumps.  siglongjmp puts back the mask sigsetjmp kept; longjmp and
 * _longjmp leave the mask as it is.
 */
void longjmp(jmp_buf, int) __attribute__((__noreturn__));
void siglongjmp(sigjmp_buf, int) __attribute__((__noreturn__));

#if __KERN_LEGACY_VISIBLE
void _longjmp(jmp_buf, int) __attribute__((__noreturn__));
#endif

#ifdef __cplusplus
}
#endif

#endif
