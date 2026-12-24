/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * keiland-pdf: reads one PDF document it does not trust, in a process that
 * can do nothing but compute, and answers for its pages (protocol.h).  The
 * program that wants a document shown starts one helper for it, with the
 * descriptors the protocol names: a pipe of requests on fd 0, a pipe of
 * answers on fd 1 and the shared file of the tiles' pixels on fd 3.  fd 2
 * is not open: the helper writes no message.  On zedBSD it starts in its
 * sandbox (sandbox_spawn); on Linux it confines itself before it reads a
 * byte (linux/confine.c), and its argument is the number of the process
 * that started it.
 */

#include "userland/desktop/pdfhelper/protocol.h"
#include "userland/desktop/pdfhelper/serve.h"

#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>

/*
 * A test build (PDFH_TEST_ESCAPE 1, never installed) takes a second
 * argument --test-escape=open|socket: after the confinement it tries the
 * call, as code planted in a document would, so the tests see it refused.
 */
#ifndef PDFH_TEST_ESCAPE
#define PDFH_TEST_ESCAPE 0
#endif

#if PDFH_TEST_ESCAPE
#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

/* The exit statuses of a test build's escape: the call refused with EACCES, or not refused. */
#define MAIN_ESCAPE_REFUSED	71
#define MAIN_ESCAPE_DONE	72

int main(int argc, char **argv);
static int main_descriptors(void);
#if PDFH_TEST_ESCAPE
static int main_escape(const char *argument);
#endif

/*
 * Confines the process and answers the requests.
 */
int
main(
	int argc,
	char **argv)
{
	const char *parent;
	int error;
	int status;

	/* The descriptors, checked before the confinement, which may not allow it. */
	error = main_descriptors();
	if (error != 0)
		return PDFP_EXIT_USAGE;

	/* The confinement, before a byte of a request is read. */
	parent = NULL;
	if (argc > 1)
		parent = argv[1];
	error = pdfh_confine(parent);
	if (error == EINVAL)
		return PDFP_EXIT_USAGE;
	if (error != 0)
		return PDFP_EXIT_NO_SANDBOX;

#if PDFH_TEST_ESCAPE
	/* A test build's escape. */
	if (argc > 2) {
		status = main_escape(argv[2]);
		return status;
	}
#endif

	/* Gives libpdf the fonts carried in the program; without one a document's text is not drawn, as before. */
	(void)pdfh_fonts_register();

	/* The conversation, until the requests end. */
	status = pdfh_serve(PDFP_FD_REQUEST, PDFP_FD_REPLY, PDFP_FD_SLOTS);

	/* Reports how it ended, as the exit status. */
	return status;
}

/* Checks that the descriptors are those the protocol names; 0, or -1. */
static int
main_descriptors(void)
{
	struct stat status;
	int error;

	/* The requests and the answers are pipes. */
	error = fstat(PDFP_FD_REQUEST, &status);
	if (error != 0 || !S_ISFIFO(status.st_mode))
		return -1;
	error = fstat(PDFP_FD_REPLY, &status);
	if (error != 0 || !S_ISFIFO(status.st_mode))
		return -1;

	/* fd 2 is closed, so that a message of the C library reaches nothing. */
	error = fstat(2, &status);
	if (error == 0 || errno != EBADF)
		return -1;

	/* The shared file holds the two slots. */
	error = fstat(PDFP_FD_SLOTS, &status);
	if (error != 0 || !S_ISREG(status.st_mode))
		return -1;
	if ((uint64_t)status.st_size < (uint64_t)PDFP_SLOT_FILE_BYTES)
		return -1;

	/* Succeeded: the conversation can be had. */
	return 0;
}

#if PDFH_TEST_ESCAPE
/* Tries a call the confinement forbids; the exit status says what came of it. */
static int
main_escape(
	const char *argument)
{
	int made;
	int same;

	/* Opening a file. */
	same = strcmp(argument, "--test-escape=open");
	if (same == 0) {
		made = openat(AT_FDCWD, "/dev/null", O_RDONLY);
		if (made < 0 && errno == EACCES)
			return MAIN_ESCAPE_REFUSED;
		return MAIN_ESCAPE_DONE;
	}

	/* A socket. */
	same = strcmp(argument, "--test-escape=socket");
	if (same == 0) {
		made = socket(AF_UNIX, SOCK_STREAM, 0);
		if (made < 0 && errno == EACCES)
			return MAIN_ESCAPE_REFUSED;
		return MAIN_ESCAPE_DONE;
	}

	/* An argument that names neither. */
	return PDFP_EXIT_USAGE;
}
#endif
