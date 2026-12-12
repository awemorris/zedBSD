/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Nonlocal jumps.
 *
 * On the targets with a hand-written save routine (setjmp-<arch>.S),
 * setjmp, _setjmp and sigsetjmp are assembly: they record the caller's
 * registers in the buffer and then reach __zed_sigsetjmp_save here, which
 * records the signal mask when asked and returns 0 to their caller.
 * longjmp hands the saved registers to __zed_longjmp, which restores them
 * and makes the recorded setjmp return the value in the return register.
 *
 * The other targets record the state through the compiler's
 * __builtin_setjmp in the header's macros, and the value travels in the
 * buffer instead.
 */

#include <setjmp.h>

#if defined(__x86_64__) || defined(__i386__) || defined(__aarch64__) ||       \
	defined(__riscv) || defined(__arm__)
#define SETJMP_HAS_SAVE_ROUTINE 1
#else
#define SETJMP_HAS_SAVE_ROUTINE 0
#endif

#if SETJMP_HAS_SAVE_ROUTINE
int __zed_sigsetjmp_save(sigjmp_buf environment, int save) __attribute__((__visibility__("hidden")));
void __zed_longjmp(long *state, int value) __attribute__((__noreturn__));
#endif

#if SETJMP_HAS_SAVE_ROUTINE
/*
 * Records whether a jump to the buffer restores the signal mask.
 *
 * The assembly of setjmp and sigsetjmp jumps here after it has saved the
 * registers, with the caller's return address still in place, so the 0
 * returned here is what their caller sees from the first return.
 */
int
__zed_sigsetjmp_save(
	sigjmp_buf environment,
	int save)
{
	/* A plain setjmp leaves the mask to whoever jumps. */
	if (save == 0) {
		environment[0].__save_mask = 0;
		return 0;
	}

	/* Keeps the mask in force now, for siglongjmp to put back. */
	environment[0].__save_mask = 1;
	(void)sigprocmask(SIG_SETMASK, NULL, &environment[0].__mask);

	/* Succeeded: the first return of setjmp is 0. */
	return 0;
}
#endif

/*
 * Resumes the program at the point recorded in the buffer.
 *
 * The recorded setjmp returns the value, or 1 when the value is 0, so the
 * second return is always distinguishable from the first.  The signal
 * mask is left as it is.
 */
void
longjmp(
	jmp_buf environment,
	int value)
{
	int resumed_value;

	/* A zero value becomes one. */
	resumed_value = value;
	if (resumed_value == 0)
		resumed_value = 1;

	/* Restores the registers and returns from the recorded setjmp. */
#if SETJMP_HAS_SAVE_ROUTINE
	__zed_longjmp(environment[0].__state, resumed_value);
#else
	environment[0].__result = resumed_value;
	__builtin_longjmp((void **)environment[0].__state, 1);
#endif
}

/*
 * Resumes the program at the point recorded by sigsetjmp.
 *
 * The signal mask recorded with the buffer is put back first when
 * sigsetjmp was asked to keep it.
 */
void
siglongjmp(
	sigjmp_buf environment,
	int value)
{
	/* Puts back the mask that sigsetjmp recorded. */
	if (environment[0].__save_mask != 0)
		(void)sigprocmask(SIG_SETMASK, &environment[0].__mask, NULL);

	/* Jumps to the recorded point. */
	longjmp(environment, value);
}

/*
 * Resumes the program at the point recorded by _setjmp.
 *
 * Neither longjmp nor _longjmp touches the signal mask, so the two are
 * the same jump.
 */
void
_longjmp(
	jmp_buf environment,
	int value)
{
	/* Jumps to the recorded point. */
	longjmp(environment, value);
}
