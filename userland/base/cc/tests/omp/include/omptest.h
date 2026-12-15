/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The helpers of the OpenMP conformance programs under tests/omp.
 *
 * Each program is one translation unit compiled with -fopenmp and
 * -nostdinc, reading only this header and the runtime's <omp.h>, and runs
 * three ways: on the host's runtime through omprun with OMP_NUM_THREADS 1
 * to 4, in the IR interpreter as a team of 1, and in the interpreter as a
 * sequential team of 4 (the threads one after another, every worksharing
 * on thread 0, barriers doing nothing).  So it may call only printf,
 * malloc, free, abort and the routines of <omp.h>.
 *
 * A program checks its own results and ends with status 0 when they are
 * right, OMPTEST_TODO while its body is not written, and any other status
 * (or abort) when a check failed.  A program that cannot run as a
 * sequential team defines OMPTEST_NO_SEQ as 1 before including this
 * header; the drivers then run it as a team of 1 only in the interpreter.
 * Examples, not a complete list (any program whose result needs the
 * threads to run at the same time or to have storage of their own):
 * it reads, after a barrier, values another thread wrote outside
 * worksharing; it waits for another thread; it checks how iterations are
 * given to threads; it uses threadprivate or copyin (the sequential team
 * has one thread-local storage for all its threads).
 *
 * A race-sensitive program also builds with -DOMPTEST_CONTROL, which
 * removes the construct under test (the control).  The drivers run the
 * control with 4 threads up to 100 times, stopping at its first failure;
 * a control that never fails is reported on a warning line (the race was
 * not seen on this host, as on a loaded host it may not be) and does not
 * fail the run.
 *
 * OMPTEST_ITERATIONS may be given with -D (smaller in the interpreter, so
 * a sequential team of 4 stays within the interpreter's step limit).
 */

#ifndef ZCC_TESTS_OMPTEST_H
#define ZCC_TESTS_OMPTEST_H

/* The exit status of a program whose body is not written yet. */
#define OMPTEST_TODO 77

/* How many times a race-sensitive program repeats its work. */
#ifndef OMPTEST_ITERATIONS
#define OMPTEST_ITERATIONS 10000
#endif

int printf(const char *format, ...);
void abort(void);
void *malloc(__SIZE_TYPE__ size);
void free(void *pointer);

/*
 * Checks a condition: on failure, prints the place and the condition and
 * aborts (from any thread).
 */
#define OMPTEST_CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
			abort(); \
		} \
	} while (0)

#endif
