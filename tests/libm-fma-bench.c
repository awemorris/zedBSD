/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Measures the runtime of sin, cos, exp, log, and pow across 10,000,000
 * calls each, printing all five elapsed times in seconds on one line.
 */

#define _POSIX_C_SOURCE 200112L

#include <math.h>
#include <stdio.h>
#include <time.h>

/* The iteration count per mathematical function. */
#define BENCH_ITERATIONS 10000000UL

/* Prevents dead-code elimination of the accumulated results. */
static volatile double bench_sink;

static double bench_seconds(void);
static double measure_unary(double (*func)(double));
static double measure_pow(void);

/*
 * Runs all five benchmarks and prints their elapsed times on one line.
 */
int
main(void)
{
	double sin_time;
	double cos_time;
	double exp_time;
	double log_time;
	double pow_time;

	/* Measures each function across the iteration count. */
	sin_time = measure_unary(sin);
	cos_time = measure_unary(cos);
	exp_time = measure_unary(exp);
	log_time = measure_unary(log);
	pow_time = measure_pow();

	/* Prints all five times on one line for before/after comparison. */
	printf("sin=%.6f cos=%.6f exp=%.6f log=%.6f pow=%.6f\n",
	       sin_time,
	       cos_time,
	       exp_time,
	       log_time,
	       pow_time);

	/* Succeeded: all timings reported. */
	return 0;
}

/* Returns the monotonic clock reading in seconds. */
static double
bench_seconds(void)
{
	struct timespec now;

	/* Reads the monotonic clock. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Combines seconds and nanoseconds into one double. */
	return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

/* Times a unary double math function over BENCH_ITERATIONS calls. */
static double
measure_unary(
	double (*func)(double))
{
	double start;
	double end;
	double x;
	double step;
	double sum;
	unsigned long index;

	/* Advances through [0.5, 1.5) so every call takes the general path. */
	x = 0.5;
	step = 1e-7;
	sum = 0.0;

	/* Times the full loop. */
	start = bench_seconds();
	for (index = 0UL; index < BENCH_ITERATIONS; index++) {
		sum += func(x);
		x += step;
	}
	end = bench_seconds();
	bench_sink = sum;

	/* Reports the elapsed time in seconds. */
	return end - start;
}

/* Times pow over BENCH_ITERATIONS calls. */
static double
measure_pow(void)
{
	double start;
	double end;
	double x;
	double y;
	double step;
	double sum;
	unsigned long index;

	/* Advances both operands through non-trivial ranges. */
	x = 0.5;
	y = 1.25;
	step = 1e-7;
	sum = 0.0;

	/* Times the full loop. */
	start = bench_seconds();
	for (index = 0UL; index < BENCH_ITERATIONS; index++) {
		sum += pow(x, y);
		x += step;
		y += step;
	}
	end = bench_seconds();
	bench_sink = sum;

	/* Reports the elapsed time in seconds. */
	return end - start;
}
