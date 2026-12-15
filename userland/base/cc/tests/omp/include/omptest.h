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
 * sequential team (it reads, after a barrier, values another thread wrote
 * outside worksharing, waits for another thread, or checks how iterations
 * are given to threads) defines OMPTEST_NO_SEQ as 1 before including this
 * header; the drivers then run it as a team of 1 only in the interpreter.
 * A race-sensitive program also builds with -DOMPTEST_CONTROL, which
 * removes the construct under test; with 4 threads the drivers expect that
 * build to fail at least once in its runs (the check can see the race).
 */

#ifndef ZCC_TESTS_OMPTEST_H
#define ZCC_TESTS_OMPTEST_H

/* The exit status of a program whose body is not written yet. */
#define OMPTEST_TODO 77

/* How many times a race-sensitive program repeats its work. */
#define OMPTEST_ITERATIONS 10000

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
