/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of freopen (BUG-765).
 *
 * The freopen of src/libc/posix.c is cut out of that file and compiled here
 * over the zedBSD stream structure (src/libc/stdio-internal.h), with the
 * stream registry and fopen, fclose and fflush replaced by small stand-ins
 * and open, close, dup3 and pipe taken from the host.  It checks what
 * apache's apr_proc_detach relies on: after freopen of stdin, stdout and
 * stderr, in that order, the streams are still on descriptors 0, 1 and 2,
 * a pipe made later takes numbers above them, and the stream still works.
 *
 * Build and run (SRC is the posix.c to test):
 *   awk '/^FILE \*$/ { held = $0; next }
 *        held != "" && /^freopen\($/ { print held; held = ""; on = 1 }
 *        held != "" { held = "" }
 *        on { print } on && /^}$/ { exit }' SRC > freopen-body.inc
 *   cc -Wall -Wextra -DFREOPEN_BODY='"freopen-body.inc"' -Isrc/libc \
 *      tests/freopen-fd-host-test.c -o freopen-fd-host-test
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "stdio-internal.h"

#define FILE struct __stdio_file
#define freopen zed_freopen
#define fopen zed_fopen
#define fclose zed_fclose
#define fflush zed_fflush
#define fileno zed_fileno

/* How many checks failed. */
static int failures;

static FILE *fopen(const char *path, const char *mode);
static int fclose(FILE *stream);
static int fflush(FILE *stream);
static int fileno(FILE *stream);
static void stream_register(FILE *stream);
static void stream_registry_acquire(void);
static void stream_registry_release(void);
static void stream_unregister_locked(FILE *stream);
static int stream_fd(FILE *stream);

/* Stand-ins for the stream registry, which this test does not need. */
static void stream_register(FILE *stream) { (void)stream; }
static void stream_registry_acquire(void) { }
static void stream_registry_release(void) { }
static void stream_unregister_locked(FILE *stream) { (void)stream; }
static int stream_fd(FILE *stream) { return fileno(stream); }

static int
fileno(FILE *stream)
{
	return stream == NULL || stream->context == NULL
		   ? -1
		   : (int)(intptr_t)stream->context - 1;
}

/* Opens a file on the lowest free descriptor, as zedBSD's fopen does. */
static FILE *
fopen(const char *path, const char *mode)
{
	FILE *stream;
	int flags, fd;

	flags = mode[0] == 'r' ? O_RDONLY : O_WRONLY | O_CREAT | O_TRUNC;
	stream = calloc(1, sizeof(*stream));
	if (stream == NULL)
		return NULL;
	fd = open(path, flags, 0666);
	if (fd < 0) {
		free(stream);
		return NULL;
	}
	stream->context = (void *)(intptr_t)(fd + 1);
	stream->heap_allocated = 1;
	return stream;
}

static int
fclose(FILE *stream)
{
	int result;

	result = close(fileno(stream));
	free(stream);
	return result;
}

static int
fflush(FILE *stream)
{
	(void)stream;
	return 0;
}

#include FREOPEN_BODY

#undef freopen
#undef fopen
#undef fclose
#undef fflush

static void
check(int condition, const char *what)
{
	if (!condition) {
		(void)printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * Starts with descriptors 0, 1 and 2 on the console, as a daemon does, makes
 * streams over them, and runs the apr_proc_detach sequence.
 */
int
main(int argc, char **argv)
{
	static FILE in, out, err;
	FILE *result, *heap;
	int pipe_fds[2], fd, saved_out, probe_in, probe_out;
	char probe[4], in_name[] = "/tmp/freopen-in-XXXXXX";
	char out_name[] = "/tmp/freopen-out-XXXXXX";
	struct stat st;

	(void)argc;
	(void)argv;

	/* Descriptors 0, 1 and 2 stay open; keep the real stdout for results. */
	saved_out = dup(1);

	/* Fd 0 reads a file that holds data, fd 1 writes a second file. */
	probe_in = mkstemp(in_name);
	probe_out = mkstemp(out_name);
	check(probe_in >= 0 && probe_out >= 0, "setup: temporary files");
	(void)unlink(in_name);
	(void)unlink(out_name);
	check(write(probe_in, "data", 4) == 4, "setup: data written");
	(void)lseek(probe_in, 0, SEEK_SET);
	(void)dup2(probe_in, 0);
	(void)dup2(probe_out, 1);
	(void)close(probe_in);
	in.context = (void *)(intptr_t)(0 + 1);
	out.context = (void *)(intptr_t)(1 + 1);
	err.context = (void *)(intptr_t)(2 + 1);

	/* The apr_proc_detach order: stdin, stdout, stderr. */
	result = zed_freopen("/dev/null", "r", &in);
	check(result == &in, "freopen stdin returns the stream");
	check(fileno(&in) == 0, "stdin stays fd 0");
	result = zed_freopen("/dev/null", "w", &out);
	check(result == &out, "freopen stdout returns the stream");
	check(fileno(&out) == 1, "stdout stays fd 1");
	result = zed_freopen("/dev/null", "w", &err);
	check(result == &err, "freopen stderr returns the stream");
	check(fileno(&err) == 2, "stderr stays fd 2");

	/* A pipe made now must not take 0, 1 or 2. */
	check(pipe(pipe_fds) == 0, "pipe");
	check(pipe_fds[0] >= 3 && pipe_fds[1] >= 3, "pipe takes numbers above 2");
	(void)close(pipe_fds[0]);
	(void)close(pipe_fds[1]);

	/* The reopened stdin is /dev/null, not the old file with data. */
	check(read(0, probe, sizeof(probe)) == 0, "fd 0 is the new file");

	/* A write to fd 1 goes to /dev/null, not to the old file. */
	check(write(1, "x", 1) == 1, "write to fd 1");
	check(fstat(probe_out, &st) == 0 && st.st_size == 0,
	    "the old file of fd 1 was not written");

	/* No descriptor leaked: the next open takes the number after 2. */
	fd = open("/dev/null", O_RDONLY);
	check(fd == probe_in, "no descriptor leaked by the three freopen calls");
	(void)close(fd);

	/* freopen after close(0): the stream takes its own number back. */
	(void)close(0);
	in.context = (void *)(intptr_t)(0 + 1);
	result = zed_freopen("/dev/null", "r", &in);
	check(result == &in && fileno(&in) == 0, "freopen onto a closed number");

	/* A failing path closes the stream and reports no result. */
	heap = calloc(1, sizeof(*heap));
	heap->context = (void *)(intptr_t)(0 + 1);
	heap->heap_allocated = 1;
	result = zed_freopen("/nonexistent/x", "r", heap);
	check(result == NULL, "freopen of a missing file fails");

	(void)dup2(saved_out, 1);
	(void)printf("freopen-fd-host-test: %s (%d failures)\n",
	    failures == 0 ? "PASS" : "FAIL", failures);
	return failures == 0 ? 0 : 1;
}
