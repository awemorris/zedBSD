/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the buffering mode that fopen and fdopen give a new stream
 * (BUG-768).
 *
 * The fopen and fdopen of src/libc/posix.c are cut out of that file and
 * compiled here over the zedBSD stream structure (src/libc/stdio-internal.h),
 * with the stream registry replaced by a stand-in and open, lseek and isatty
 * taken from the host.  It checks ISO C 7.21.5.3: a stream is line buffered
 * when it can be written and refers to a terminal (a pty here), and fully
 * buffered otherwise (a regular file, or a terminal opened with "r"), and a
 * successful call leaves errno as it was.  The buffering modes are compared
 * by name, since the host's _IOFBF is 0 and a calloc would pass by accident.
 *
 * Build and run (SRC is the posix.c to test):
 *   for f in fopen fdopen; do
 *     awk -v name="$f" '/^FILE \*$/ { held = $0; next }
 *          held != "" && $0 == name "(" { print held; held = ""; on = 1 }
 *          held != "" { held = "" }
 *          on { print } on && /^}$/ { exit }' SRC > $f-body.inc
 *   done
 *   cc -Wall -Wextra -DFOPEN_BODY='"fopen-body.inc"' \
 *      -DFDOPEN_BODY='"fdopen-body.inc"' -Isrc/libc \
 *      tests/fopen-tty-host-test.c -o fopen-tty-host-test
 */

#define _XOPEN_SOURCE 700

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
#define fopen zed_fopen
#define fdopen zed_fdopen

/* How many checks failed. */
static int failures;

static void stream_register(FILE *stream);

/* Stand-in for the stream registry, which this test does not need. */
static void stream_register(FILE *stream) { (void)stream; }

#include FOPEN_BODY
#include FDOPEN_BODY

#undef fopen
#undef fdopen

static void
check(int condition, const char *what)
{
	if (!condition) {
		(void)printf("FAIL: %s\n", what);
		failures++;
	}
}

/* Opens a file with fopen, with errno preset, and checks mode and errno. */
static void
check_fopen(const char *path, const char *mode, int expected, const char *what)
{
	FILE *stream;

	errno = EINTR;
	stream = zed_fopen(path, mode);
	check(stream != NULL, what);
	if (stream == NULL)
		return;
	check(stream->buffering_mode == expected, what);

	/*
	 * The lseek that fopen does on a terminal fails with ESPIPE and leaves
	 * it in errno (not changed by BUG-768), so errno is only compared when
	 * the descriptor can seek.
	 */
	if (lseek((int)(intptr_t)stream->context - 1, 0, SEEK_CUR) >= 0)
		check(errno == EINTR, "errno kept");
	(void)close((int)(intptr_t)stream->context - 1);
	free(stream);
}

/* Wraps fd with fdopen, with errno preset, and checks mode and errno. */
static void
check_fdopen(int fd, const char *mode, int expected, const char *what)
{
	FILE *stream;

	errno = EINTR;
	stream = zed_fdopen(fd, mode);
	check(stream != NULL, what);
	if (stream == NULL)
		return;
	check(stream->buffering_mode == expected, what);
	check(errno == EINTR, "errno kept");
	free(stream);
}

int
main(void)
{
	char file[] = "/tmp/fopen-tty-XXXXXX";
	char *slave;
	int master, fd;
	FILE *stream;

	/* A pty slave is a terminal; a regular file is not. */
	master = posix_openpt(O_RDWR | O_NOCTTY);
	check(master >= 0, "setup: posix_openpt");
	check(grantpt(master) == 0 && unlockpt(master) == 0, "setup: pty");
	slave = ptsname(master);
	check(slave != NULL, "setup: ptsname");
	fd = mkstemp(file);
	check(fd >= 0, "setup: temporary file");

	/* fopen: the terminal opened for writing is line buffered. */
	check_fopen(slave, "w", _IOLBF, "fopen pty w is line buffered");
	check_fopen(slave, "a", _IOLBF, "fopen pty a is line buffered");
	check_fopen(slave, "r+", _IOLBF, "fopen pty r+ is line buffered");
	check_fopen(slave, "r", _IOFBF, "fopen pty r is fully buffered");
	check_fopen("/dev/null", "w", _IOFBF, "fopen /dev/null w is full");

	/* fopen: a regular file is fully buffered. */
	check_fopen(file, "r", _IOFBF, "fopen file r is fully buffered");
	check(fd >= 0 && write(fd, "x", 1) == 1, "setup: file written");
	check_fdopen(fd, "w", _IOFBF, "fdopen file w is fully buffered");
	check_fdopen(fd, "r", _IOFBF, "fdopen file r is fully buffered");

	/* fdopen: the terminal opened for writing is line buffered. */
	stream = zed_fopen(slave, "r");
	check(stream != NULL, "setup: pty slave");
	if (stream != NULL) {
		fd = (int)(intptr_t)stream->context - 1;
		check_fdopen(fd, "w", _IOLBF, "fdopen pty w is line buffered");
		check_fdopen(fd, "a", _IOLBF, "fdopen pty a is line buffered");
		check_fdopen(fd, "w+", _IOLBF, "fdopen pty w+ is line buffered");
		check_fdopen(fd, "r", _IOFBF, "fdopen pty r is fully buffered");
		(void)close(fd);
		free(stream);
	}

	/* A failing fopen reports its own error, not one from isatty. */
	errno = 0;
	check(zed_fopen("/nonexistent/x", "w") == NULL && errno == ENOENT,
	    "fopen of a missing file reports ENOENT");

	(void)close(master);
	(void)unlink(file);
	(void)printf("fopen-tty-host-test: %s (%d failures)\n",
	    failures == 0 ? "PASS" : "FAIL", failures);
	return failures == 0 ? 0 : 1;
}
