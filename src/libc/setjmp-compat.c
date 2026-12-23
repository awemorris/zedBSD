/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The jumps of the older jmp_buf layout.
 *
 * Before setjmp was a function, the header made it a macro that recorded
 * the state into a buffer of a few words followed by a result, and read
 * the value back from the result after the jump.  Programs built with
 * that header have the macro inlined and call longjmp, _longjmp and
 * siglongjmp, and on AArch64, RISC-V and 32-bit ARM also __zed_setjmp,
 * under those plain names.  This file keeps those symbols with their old
 * behaviour, so the programs go on working with this library.
 *
 * The older layout built on __builtin_setjmp (x86, PowerPC) is kept only
 * for the programs that were built before.  On x86 the assembly resumes
 * it, so this file builds with a compiler that lacks __builtin_longjmp.
 * This file does not include <setjmp.h>, whose declarations of the same
 * names bind the new layout.
 */

#include <signal.h>

/*
 * The number of words before the result in the older buffer.
 *
 * AArch64, RISC-V and 32-bit ARM recorded the state by hand
 * (__zed_setjmp), into as many words as each saves; the others used the
 * five words of __builtin_setjmp.
 */
#if defined(__aarch64__)
#define COMPAT_JMP_BUF_WORDS 21
#elif defined(__riscv)
#define COMPAT_JMP_BUF_WORDS 26
#elif defined(__arm__)
#define COMPAT_JMP_BUF_WORDS 26
#else
#define COMPAT_JMP_BUF_WORDS 5
#endif

#if defined(__aarch64__) || defined(__riscv) || defined(__arm__)
#define COMPAT_HAS_SAVE_ROUTINE 1
#else
#define COMPAT_HAS_SAVE_ROUTINE 0
#endif

/* x86 resumes the five words of __builtin_setjmp in assembly. */
#if defined(__x86_64__) || defined(__i386__)
#define COMPAT_HAS_BUILTIN_RESTORE_ROUTINE 1
#else
#define COMPAT_HAS_BUILTIN_RESTORE_ROUTINE 0
#endif

/*
 * One resumable point recorded by the older setjmp macro.
 *
 * The program that recorded it owns it; the jump writes the value into
 * the result, which the macro reads after the second return.
 */
struct compat_jmp_buf {
	void *context[COMPAT_JMP_BUF_WORDS];
	int result;
};

/*
 * One resumable point recorded by the older sigsetjmp macro: the jump
 * buffer and the mask the macro saved when asked.
 */
struct compat_sigjmp_buf {
	struct compat_jmp_buf jump;
	sigset_t mask;
	int save_mask;
};

void longjmp(struct compat_jmp_buf *environment, int value) __attribute__((__noreturn__));
void siglongjmp(struct compat_sigjmp_buf *environment, int value) __attribute__((__noreturn__));
void _longjmp(struct compat_jmp_buf *environment, int value) __attribute__((__noreturn__));
#if COMPAT_HAS_SAVE_ROUTINE
void __zed_jmp_restore(void *state, int value) __attribute__((__noreturn__, __visibility__("hidden")));
#elif COMPAT_HAS_BUILTIN_RESTORE_ROUTINE
void __zed_compat_jmp_restore(void *context) __attribute__((__noreturn__, __visibility__("hidden")));
#endif

/*
 * Resumes a program at the point the older setjmp macro recorded.
 *
 * The value, or 1 for 0, is left in the buffer's result, where the macro
 * reads it after the second return.
 */
void
longjmp(
	struct compat_jmp_buf *environment,
	int value)
{
	/* A zero value becomes one. */
	environment->result = value;
	if (environment->result == 0)
		environment->result = 1;

	/* Restores the recorded state; the macro reads the value itself. */
#if COMPAT_HAS_SAVE_ROUTINE
	__zed_jmp_restore(environment->context, 1);
#elif COMPAT_HAS_BUILTIN_RESTORE_ROUTINE
	__zed_compat_jmp_restore(environment->context);
#else
	__builtin_longjmp(environment->context, 1);
#endif
}

/*
 * Resumes a program at the point the older sigsetjmp macro recorded.
 *
 * The mask the macro saved is put back first when it was asked to keep
 * it.
 */
void
siglongjmp(
	struct compat_sigjmp_buf *environment,
	int value)
{
	/* Puts back the mask that sigsetjmp recorded. */
	if (environment->save_mask != 0)
		(void)sigprocmask(SIG_SETMASK, &environment->mask, NULL);

	/* Jumps to the recorded point. */
	longjmp(&environment->jump, value);
}

/*
 * Resumes a program at the point the older _setjmp macro recorded.
 *
 * Neither jump touches the signal mask, so the two are the same.
 */
void
_longjmp(
	struct compat_jmp_buf *environment,
	int value)
{
	/* Jumps to the recorded point. */
	longjmp(environment, value);
}
