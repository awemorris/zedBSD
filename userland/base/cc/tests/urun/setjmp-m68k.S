/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The nonlocal jumps of the m68k test programs that urun.c's runtime serves.
 * This is a test tool only; it is not part of any program of the tree, and
 * there is no m68k C library to hold it.  It is written for our own
 * assembler and preprocessor.
 *
 * setjmp records what the calling convention of our compiler makes the
 * callee's responsibility: d2 to d7 and a2 to a6, the stack pointer the
 * caller has after the return, the return address and, when the target has a
 * floating-point unit, fp2 to fp7 (as doubles: long double is a double on this
 * target, and the 68040 runs a double move in hardware but needs its software
 * package for an extended or multiple one).  The buffer is an array of 4-byte slots,
 * laid out as the header's 32 words, then the signal mask flag.  Slots 0 to 5
 * hold d2 to d7, 6 to 10 a2 to a6, 11 the stack pointer after the return, 12
 * the return address, and 13 to 24 fp2 to fp7 (8 bytes each, from byte 52).
 * The flag is at byte 128; setjmp clears it, as no signal mask is recorded
 * here (there is no sigprocmask in this runtime, so sigsetjmp is not
 * provided).
 *
 * The 68040 programs have the unit too, though our compiler does not define
 * __HAVE_68881__ for them, so both macros are tested.  The soft-float
 * sysroot defines neither, and keeps no floating-point register.
 */

	.text
	.even

/*
 * int setjmp(jmp_buf environment), symbol __zed_setjmp_v2
 *
 * Records the caller's resumable state and returns 0.  A later longjmp
 * returns its value from here.
 */
	.globl __zed_setjmp_v2
	.type __zed_setjmp_v2,@function
__zed_setjmp_v2:
	move.l 4(%sp),%a0
	movem.l %d2-%d7/%a2-%a6,(%a0)
	lea 4(%sp),%a1
	move.l %a1,44(%a0)
	move.l (%sp),48(%a0)
#if defined(__HAVE_68881__) || defined(__mc68040__)
	fmove.d %fp2,52(%a0)
	fmove.d %fp3,60(%a0)
	fmove.d %fp4,68(%a0)
	fmove.d %fp5,76(%a0)
	fmove.d %fp6,84(%a0)
	fmove.d %fp7,92(%a0)
#endif
	clr.l 128(%a0)
	moveq #0,%d0
	rts
	.size __zed_setjmp_v2,.-__zed_setjmp_v2

/*
 * void longjmp(jmp_buf environment, int value), symbol __zed_longjmp_v2
 *
 * Restores the recorded state and returns value from the matching setjmp,
 * or 1 when the value is 0.
 */
	.globl __zed_longjmp_v2
	.type __zed_longjmp_v2,@function
__zed_longjmp_v2:
	move.l 4(%sp),%a0
	move.l 8(%sp),%d0
	bne.s 1f
	moveq #1,%d0
1:
#if defined(__HAVE_68881__) || defined(__mc68040__)
	fmove.d 52(%a0),%fp2
	fmove.d 60(%a0),%fp3
	fmove.d 68(%a0),%fp4
	fmove.d 76(%a0),%fp5
	fmove.d 84(%a0),%fp6
	fmove.d 92(%a0),%fp7
#endif
	movem.l (%a0),%d2-%d7/%a2-%a6
	move.l 44(%a0),%sp
	move.l 48(%a0),%a1
	jmp (%a1)
	.size __zed_longjmp_v2,.-__zed_longjmp_v2
