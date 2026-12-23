/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the letters x and e in the modes of fopen, fdopen, freopen
 * and popen.
 *
 * The four functions are cut out of src/libc/posix.c by
 * fopen-mode-host-test.sh and compiled here over the zedBSD stream structure
 * (src/libc/stdio-internal.h), with the stream registry, fclose and fflush
 * replaced by small stand-ins and the system calls taken from the host.  An
 * x makes a file and refuses one that is there (ISO C 7.21.5.3), and an e
 * sets FD_CLOEXEC.  It runs in a directory of its own.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "stdio-internal.h"

#define FILE struct __stdio_file
#define fopen zed_fopen
#define fdopen zed_fdopen
#define freopen zed_freopen
#define popen zed_popen
#define fclose zed_fclose
#define fflush zed_fflush

/* How many checks failed. */
static int failures;

FILE *fopen(const char *path, const char *mode);
FILE *fdopen(int descriptor, const char *mode);
FILE *freopen(const char *path, const char *mode, FILE *stream);
FILE *popen(const char *command, const char *mode);
static int fclose(FILE *stream);
static int fflush(FILE *stream);
static void stream_register(FILE *stream);
static void stream_registry_acquire(void);
static void stream_registry_release(void);
static void stream_unregister_locked(FILE *stream);
static int stream_fd(FILE *stream);
static void check(const char *name, long got, long want);
static long try_open(const char *path, const char *mode);
static long marks_of(FILE *stream);
static long size_of(const char *path);
static void test_fopen(void);
static void test_fdopen(void);
static void test_freopen(void);
static void test_popen(void);

#include FUNCTIONS_INC

/*
 * Runs the checks.
 */
int
main(void)
{
	test_fopen();
	test_fdopen();
	test_freopen();
	test_popen();

	/* Reports a check that failed. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Closes a stand-in stream and its descriptor. */
static int
fclose(
	FILE *stream)
{
	(void)close(stream_fd(stream));
	free(stream);
	return 0;
}

/* Flushes nothing: no check writes through a stream. */
static int
fflush(
	FILE *stream)
{
	(void)stream;
	return 0;
}

/* Stands in for the stream registry, which this test does not need. */
static void
stream_register(
	FILE *stream)
{
	(void)stream;
}

/* Stands in for the lock of the stream registry. */
static void
stream_registry_acquire(void)
{
}

/* Stands in for the unlock of the stream registry. */
static void
stream_registry_release(void)
{
}

/* Stands in for the stream registry. */
static void
stream_unregister_locked(
	FILE *stream)
{
	(void)stream;
}

/* Reports the descriptor of a stream. */
static int
stream_fd(
	FILE *stream)
{
	return (int)(intptr_t)stream->context - 1;
}

/* Records a check that got another value than it wants. */
static void
check(
	const char *name,
	long got,
	long want)
{
	/* Says what differs. */
	if (got != want) {
		printf("FAIL: %s: got %ld, want %ld\n", name, got, want);
		failures++;
	}
}

/* Opens and closes a file; returns 0, or the error of an open that failed. */
static long
try_open(
	const char *path,
	const char *mode)
{
	FILE *stream;

	/* Reports why the file could not be opened. */
	errno = 0;
	stream = fopen(path, mode);
	if (stream == NULL)
		return errno;

	/* Succeeded: the file was opened. */
	fclose(stream);
	return 0;
}

/* Reports the descriptor flags of a stream, -1 for none, and closes it. */
static long
marks_of(
	FILE *stream)
{
	long marks;

	/* There may be no stream. */
	if (stream == NULL)
		return -1;

	/* Reads the flags. */
	marks = fcntl(stream_fd(stream), F_GETFD);
	fclose(stream);
	return marks;
}

/* Reports the size of a file, or -1 when it is not there. */
static long
size_of(
	const char *path)
{
	struct stat status;

	/* The file may not be there. */
	if (stat(path, &status) != 0)
		return -1;

	/* The size of the file. */
	return (long)status.st_size;
}

/* Checks the modes of fopen. */
static void
test_fopen(void)
{
	static const char *const exclusive[] = {
		"wx", "wbx", "w+x", "w+bx", "wb+x", "ax", "a+x"
	};
	char path[32];
	FILE *stream;
	int descriptor;
	size_t index;

	/* An x makes a file that is not there, and refuses it from then on. */
	for (index = 0; index < sizeof(exclusive) / sizeof(exclusive[0]); index++) {
		(void)snprintf(path, sizeof(path), "new-%u", (unsigned)index);
		(void)unlink(path);
		check(exclusive[index], try_open(path, exclusive[index]), 0);
		check(exclusive[index], size_of(path), 0);
		check(exclusive[index], try_open(path, exclusive[index]), EEXIST);
	}

	/* A file that was refused keeps what it holds. */
	descriptor = open("full", O_WRONLY | O_CREAT | O_TRUNC, 0600);
	check("three bytes", write(descriptor, "abc", 3), 3);
	close(descriptor);
	check("wx of a full file", try_open("full", "wx"), EEXIST);
	check("wx leaves the contents", size_of("full"), 3);

	/* A link to a file that is not there is something that is there. */
	(void)unlink("dangling");
	check("symlink", symlink("nosuch", "dangling"), 0);
	check("wx of a link", try_open("dangling", "wx"), EEXIST);
	check("wx of a link makes no file", size_of("nosuch"), -1);

	/* Without a file made, x says nothing. */
	check("rx", try_open("full", "rx"), 0);
	check("r+x", try_open("full", "r+x"), 0);
	check("rx of no file", try_open("nosuch", "rx"), ENOENT);

	/* An x allows writing, and reading with a +. */
	(void)unlink("access");
	stream = fopen("access", "w+x");
	check("w+x opens", stream != NULL, 1);
	if (stream != NULL) {
		check("w+x access", fcntl(stream_fd(stream), F_GETFL) & O_ACCMODE, O_RDWR);
		check("w+x stream mode", (long)stream->mode, 3);
		fclose(stream);
	}

	/* The mode still has to begin with a letter that says how to open. */
	check("x", try_open("full", "x"), EINVAL);
	check("xw", try_open("full", "xw"), EINVAL);

	/* An e sets the mark, and nothing else does. */
	check("re", marks_of(fopen("full", "re")), FD_CLOEXEC);
	check("a+e", marks_of(fopen("full", "a+e")), FD_CLOEXEC);
	check("rb", marks_of(fopen("full", "rb")), 0);

	/* Without an x an existing file is used, and emptied by w. */
	check("a", try_open("full", "a"), 0);
	check("a keeps the contents", size_of("full"), 3);
	check("w", try_open("full", "w"), 0);
	check("w empties", size_of("full"), 0);
}

/* Checks the modes of fdopen. */
static void
test_fdopen(void)
{
	int descriptor;

	/* The mark is set by an e alone; an x is for a file that is made. */
	check("fdopen r", marks_of(fdopen(open("full", O_RDWR), "r")), 0);
	check("fdopen re", marks_of(fdopen(open("full", O_RDWR), "re")), FD_CLOEXEC);
	check("fdopen wx", marks_of(fdopen(open("full", O_RDWR), "wx")), 0);

	/* A mark that is there stays without an e. */
	check("fdopen r of a marked descriptor",
	      marks_of(fdopen(open("full", O_RDWR | O_CLOEXEC), "r")),
	      FD_CLOEXEC);

	/* A descriptor that is not open cannot be marked. */
	descriptor = open("full", O_RDWR);
	close(descriptor);
	errno = 0;
	check("fdopen re of a closed descriptor", marks_of(fdopen(descriptor, "re")), -1);
	check("its error", errno, EBADF);
}

/* Checks the modes of freopen. */
static void
test_freopen(void)
{
	FILE *stream;
	int descriptor;

	/* The mark is on the number the stream keeps. */
	stream = fopen("full", "r");
	descriptor = stream_fd(stream);
	stream = freopen("full", "re", stream);
	check("freopen keeps the number", stream_fd(stream), descriptor);
	check("freopen re", marks_of(stream), FD_CLOEXEC);

	/* The mark of the old file does not stay. */
	stream = freopen("full", "r", fopen("full", "re"));
	check("freopen r of a marked stream", marks_of(stream), 0);

	/* An x refuses a file that is there, and makes one that is not. */
	errno = 0;
	stream = freopen("full", "wx", fopen("full", "r"));
	check("freopen wx of a file", stream == NULL, 1);
	check("freopen wx error", errno, EEXIST);
	(void)unlink("reopened");
	check("freopen wx", marks_of(freopen("reopened", "wx", fopen("full", "r"))), 0);
	check("freopen wx makes the file", size_of("reopened"), 0);
}

/* Checks the modes of popen. */
static void
test_popen(void)
{
	static const char *const refused[] = {
		"", "x", "e", "rx", "r+", "rw", "er", "ree", "rex"
	};
	char byte;
	FILE *stream;
	pid_t child;
	int status;
	size_t index;

	/* Reads what the command writes through a marked descriptor. */
	stream = popen("printf Z", "re");
	check("popen re", stream != NULL, 1);
	if (stream != NULL) {
		child = stream->child_pid;
		check("popen re mark", fcntl(stream_fd(stream), F_GETFD), FD_CLOEXEC);
		check("popen re stream mode", (long)stream->mode, 1);
		byte = '\0';
		check("popen re reads", read(stream_fd(stream), &byte, 1), 1);
		check("popen re byte", byte, 'Z');
		fclose(stream);
		check("popen re ends", waitpid(child, &status, 0), child);
	}

	/* Writes what the command reads. */
	stream = popen("read word && [ \"$word\" = yes ]", "we");
	check("popen we", stream != NULL, 1);
	if (stream != NULL) {
		child = stream->child_pid;
		check("popen we mark", fcntl(stream_fd(stream), F_GETFD), FD_CLOEXEC);
		check("popen we stream mode", (long)stream->mode, 2);
		check("popen we writes", write(stream_fd(stream), "yes\n", 4), 4);
		fclose(stream);
		check("popen we ends", waitpid(child, &status, 0), child);
		check("popen we status", status, 0);
	}

	/* A plain mode sets no mark. */
	stream = popen("exit 0", "r");
	check("popen r", stream != NULL, 1);
	if (stream != NULL) {
		child = stream->child_pid;
		check("popen r mark", marks_of(stream), 0);
		check("popen r ends", waitpid(child, &status, 0), child);
	}

	/* Any other mode is refused. */
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		errno = 0;
		stream = popen("exit 0", refused[index]);
		check(refused[index], stream == NULL, 1);
		check(refused[index], errno, EINVAL);
	}
}
