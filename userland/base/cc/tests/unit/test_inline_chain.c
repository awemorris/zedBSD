/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that the copying of function bodies keeps the work of the compiler
 * bounded on a chain of static functions, each called once by the next: the
 * cc program compiles a chain of 200 functions at -O1 and at -O1
 * -fno-inline, and the time and the most memory the first takes are held to
 * a small multiple of those of the second.  Two shapes are compiled: one
 * whose functions each hold a local array (the frame of a caller grows with
 * every copy) and one with scalars only (the body of a caller grows with
 * every copy).  It also checks that a static function named like a function
 * of the target's runtime is still written after its only call was copied,
 * since the back end calls it by name for the copy of a structure.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"

/* The longest path or command the test builds. */
#define PATH_MAX_TEST 2048

/* The number of functions in a chain. */
#define CHAIN_LENGTH 200

/* The -O1 compile may take this many times the time of the -fno-inline one, and one second more for the noise of a short run. */
#define TIME_FACTOR 8

/* And this many times its most memory. */
#define MEMORY_FACTOR 2

/*
 * What one compile cost: its exit status, its processor time in seconds and the most memory it held in kilobytes.
 */
struct compile_cost {
	int status;
	double seconds;
	long memory;
};

static void write_chain(const char *path, int with_array);
static void measure(const char *command, struct compile_cost *cost);
static void test_chain(const char *host_bin, const char *directory, int with_array);
static void test_runtime_name(const char *host_bin, const char *directory);

/*
 * Writes a chain of CHAIN_LENGTH static functions to path; f0 calls an external function and each other f(i) calls f(i - 1) once, then works on the result with eight tests of a volatile, through a local array when with_array is not 0.
 */
static void
write_chain(
	const char *path,
	int with_array)
{
	FILE *file;
	unsigned number;
	unsigned step;
	int closed;

	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;

	fprintf(file, "extern volatile int vv;\nextern int ext(int);\nstatic int f0(int x) { return ext(x); }\n");
	for (number = 1;
	     number < CHAIN_LENGTH;
	     number++) {
		if (with_array)
			fprintf(file, "static int f%u(int x) { int a[8]; int s = f%u(x);", number, number - 1);
		else
			fprintf(file, "static int f%u(int x) { int t; int s = f%u(x);", number, number - 1);

		for (step = 0;
		     step < 8;
		     step++) {
			if (with_array)
				fprintf(file, " a[%u] = vv + s * %u; if (a[%u] & %u) s ^= a[%u]; else s += vv;", step, step + 1, step, 1U << step, step);
			else
				fprintf(file, " t = vv + s * %u; if (t & %u) s ^= t; else s += vv;", step + 1, 1U << step);
		}

		fprintf(file, " return s; }\n");
	}

	fprintf(file, "int top(int x) { return f%u(x); }\n", CHAIN_LENGTH - 1);
	closed = fclose(file);
	CHECK_I64(closed, 0);
}

/*
 * Runs a command with the shell in a process of its own and reports what it cost.
 *
 * The measuring process runs the command and reads the usage of its children, so the figures are those of this command alone; it sends them back through a pipe.
 */
static void
measure(
	const char *command,
	struct compile_cost *cost)
{
	struct compile_cost child_cost;
	struct rusage usage;
	pid_t child;
	pid_t shell;
	pid_t waited;
	ssize_t length;
	int ends[2];
	int status;

	cost->status = -1;
	cost->seconds = 0;
	cost->memory = 0;
	if (pipe(ends) != 0) {
		CHECK(0);
		return;
	}

	child = fork();
	if (child < 0) {
		CHECK(0);
		close(ends[0]);
		close(ends[1]);
		return;
	}

	if (child == 0) {
		/* The measuring process: runs the shell, waits for it, and reports the usage of its children. */
		close(ends[0]);
		child_cost.status = -1;
		child_cost.seconds = 0;
		child_cost.memory = 0;
		shell = fork();
		if (shell == 0) {
			check_child_no_core();
			execl("/bin/sh", "sh", "-c", command, (char *)NULL);
			_exit(127);
		}

		if (shell > 0 && waitpid(shell, &status, 0) == shell && WIFEXITED(status))
			child_cost.status = WEXITSTATUS(status);

		if (getrusage(RUSAGE_CHILDREN, &usage) == 0) {
			child_cost.seconds = (double)usage.ru_utime.tv_sec + (double)usage.ru_utime.tv_usec / 1000000.0 +
			    (double)usage.ru_stime.tv_sec + (double)usage.ru_stime.tv_usec / 1000000.0;
			child_cost.memory = usage.ru_maxrss;
		}

		length = write(ends[1], &child_cost, sizeof(child_cost));
		_exit(length == (ssize_t)sizeof(child_cost) ? 0 : 1);
	}

	/* Reads what the measuring process found, then waits for it. */
	close(ends[1]);
	length = read(ends[0], cost, sizeof(*cost));
	CHECK_I64(length, (int64_t)sizeof(*cost));
	close(ends[0]);
	waited = waitpid(child, &status, 0);
	CHECK_I64(waited, child);
}

/*
 * Compiles one chain both ways and checks the costs.
 */
static void
test_chain(
	const char *host_bin,
	const char *directory,
	int with_array)
{
	char path[PATH_MAX_TEST];
	char command[PATH_MAX_TEST];
	struct compile_cost plain;
	struct compile_cost copied;
	const char *shape;

	/* The source, in the test's directory. */
	shape = with_array ? "array" : "scalar";
	CHECK(strlen(directory) + 32 < sizeof(path));
	snprintf(path, sizeof(path), "%s/chain-%s.c", directory, shape);
	write_chain(path, with_array);

	/*
	 * Without the copying, then with it; the directory serves as the
	 * sysroot, since the source includes nothing.  A tool built with
	 * AddressSanitizer keeps freed memory aside, which would make the most
	 * memory follow what was allocated in all rather than what was held at
	 * once; ASAN_OPTIONS turns that off, and a tool built without it ignores
	 * the variable.
	 */
	CHECK(strlen(directory) * 3 + strlen(host_bin) + 200 < sizeof(command));
	snprintf(command, sizeof(command), "cd '%s' && ASAN_OPTIONS=quarantine_size_mb=0 '%s/cc' --target x86_64 --sysroot '%s' -O1 -fno-inline -c chain-%s.c -o plain-%s.o > /dev/null 2>&1", directory, host_bin, directory, shape, shape);
	measure(command, &plain);
	snprintf(command, sizeof(command), "cd '%s' && ASAN_OPTIONS=quarantine_size_mb=0 '%s/cc' --target x86_64 --sysroot '%s' -O1 -c chain-%s.c -o copied-%s.o > /dev/null 2>&1", directory, host_bin, directory, shape, shape);
	measure(command, &copied);
	printf("  chain of %u, %s: -fno-inline %.2f s %ld KB, -O1 %.2f s %ld KB\n", CHAIN_LENGTH, shape, plain.seconds, plain.memory, copied.seconds, copied.memory);

	/* Both compile; the copying costs at most a few times the time and the memory. */
	CHECK_I64(plain.status, 0);
	CHECK_I64(copied.status, 0);
	CHECK(copied.seconds <= plain.seconds * TIME_FACTOR + 1.0);
	CHECK(copied.memory <= plain.memory * MEMORY_FACTOR);
}

/*
 * Compiles a unit that defines a static memcpy, calls it once and copies a structure of 512 bytes, and checks that the output still defines memcpy, so that the copy of the structure calls this one.
 */
static void
test_runtime_name(
	const char *host_bin,
	const char *directory)
{
	static const char runtime_unit[] =
	    "typedef unsigned long size_t;\n"
	    "static void *memcpy(void *d, const void *s, size_t n)\n"
	    "{\n"
	    "\tchar *dp = d;\n"
	    "\tconst char *sp = s;\n"
	    "\twhile (n--)\n"
	    "\t\t*dp++ = *sp++;\n"
	    "\treturn d;\n"
	    "}\n"
	    "struct big { char b[512]; };\n"
	    "void f(struct big *a, struct big *b, char *x, char *y)\n"
	    "{\n"
	    "\tmemcpy(x, y, 3);\n"
	    "\t*a = *b;\n"
	    "}\n";
	char path[PATH_MAX_TEST];
	char command[PATH_MAX_TEST];
	struct zc_buf output;
	int status;
	int error;

	/* The unit. */
	CHECK(strlen(directory) + 32 < sizeof(path));
	snprintf(path, sizeof(path), "%s/runtime-name.c", directory);
	error = zc_file_write(path, runtime_unit, sizeof(runtime_unit) - 1, 0644);
	CHECK_I64(error, 0);

	/* The assembly text of the unit holds the definition. */
	CHECK(strlen(directory) * 2 + strlen(host_bin) + 160 < sizeof(command));
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -O1 -ffreestanding -S runtime-name.c -o runtime-name.s > /dev/null 2>&1", directory, host_bin, directory);
	status = system(command);
	CHECK_I64(status, 0);
	snprintf(path, sizeof(path), "%s/runtime-name.s", directory);
	zc_buf_init(&output);
	error = zc_file_read(path, &output);
	CHECK_I64(error, 0);
	if (error == 0) {
		zc_buf_putc(&output, 0);
		CHECK(strstr((const char *)output.data, "\nmemcpy:") != NULL);
	}

	zc_buf_free(&output);
}

/*
 * Runs the test and reports the counts.
 */
int
main(void)
{
	char directory[PATH_MAX_TEST];
	const char *host_bin;
	const char *temporary;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_inline_chain: ZCC_HOST_BIN is not set\n");
	} else {
		/* A private directory under the temporary directory. */
		temporary = getenv("TMPDIR");
		if (temporary == NULL || temporary[0] == '\0')
			temporary = "/tmp";

		CHECK(strlen(temporary) + 64 < sizeof(directory));
		snprintf(directory, sizeof(directory), "%s/zcc-test-inline-chain-XXXXXX", temporary);
		if (mkdtemp(directory) == NULL) {
			CHECK(0);
		} else {
			test_chain(host_bin, directory, 1);
			test_chain(host_bin, directory, 0);
			test_runtime_name(host_bin, directory);
		}
	}

	/* Prints the summary line the test runner reads. */
	status = check_report("test_inline_chain");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
