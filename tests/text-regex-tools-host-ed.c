/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stands in for some calls of ed in its host test, to send it a signal, to
 * fail a read or to set how SIGPIPE is taken at a chosen place.
 *
 * ed's main.c is compiled for the test with fstat, ftruncate, fsync and ferror
 * renamed to the functions below.  ED_TEST_PLACE names what to do: fstat,
 * ftruncate and fsync send the signal that ED_TEST_SIGNAL names, INT or HUP,
 * in that call; ferror fails a file that was read to its end; pipe makes
 * SIGPIPE take its default at the first check of a file, as under a shell.
 * A signal goes to ed itself only.
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int ed_test_fstat(int descriptor, struct stat *information);
int ed_test_ftruncate(int descriptor, off_t length);
int ed_test_fsync(int descriptor);
int ed_test_ferror(FILE *stream);
static int chosen(const char *place);
static void send_signal(void);

/*
 * Reports what kind of file is open, then sends the signal when chosen.
 */
int
ed_test_fstat(
	int descriptor,
	struct stat *information)
{
	int error;
	int here;

	/* Asks the system first, so that the signal comes after the answer. */
	error = fstat(descriptor, information);

	/* Sends the signal at this place. */
	here = chosen("fstat");
	if (here)
		send_signal();

	/* Reports what the system reported. */
	return error;
}

/*
 * Cuts a file to a length, then sends the signal when chosen.
 */
int
ed_test_ftruncate(
	int descriptor,
	off_t length)
{
	int error;
	int here;

	/* Cuts the file first, so that the signal finds it empty. */
	error = ftruncate(descriptor, length);

	/* Sends the signal at this place. */
	here = chosen("ftruncate");
	if (here)
		send_signal();

	/* Reports what the system reported. */
	return error;
}

/*
 * Sends the signal and says that ed went on, when chosen, then puts the file
 * on the disk.
 */
int
ed_test_fsync(
	int descriptor)
{
	ssize_t written;
	int error;
	int here;

	/* Sends the signal; the line after it is written only if ed lives on. */
	here = chosen("fsync");
	if (here) {
		send_signal();
		written = write(STDOUT_FILENO, "after-raise\n", 12);
		(void)written;
	}

	/* Puts the file on the disk. */
	error = fsync(descriptor);

	/* Reports what the system reported. */
	return error;
}

/*
 * Reports whether a stream has an error, or claims one or changes how SIGPIPE
 * is taken when chosen.
 */
int
ed_test_ferror(
	FILE *stream)
{
	int here;
	int ended;
	int error;

	/* Gives SIGPIPE its default, which a parent may have changed. */
	here = chosen("pipe");
	if (here)
		(void)signal(SIGPIPE, SIG_DFL);

	/* Claims an error for a file that was read to its end, not for the commands. */
	here = chosen("ferror");
	if (here && stream != stdin) {
		ended = feof(stream);
		if (ended != 0)
			return 1;
	}

	/* Asks the system about the stream. */
	error = ferror(stream);

	/* Reports what the system reported. */
	return error;
}

/* Reports whether the test chose this place. */
static int
chosen(
	const char *place)
{
	const char *name;
	int differs;

	/* Without the variable no place is chosen. */
	name = getenv("ED_TEST_PLACE");
	if (name == NULL)
		return 0;

	/* Compares the chosen place with this one. */
	differs = strcmp(name, place);
	if (differs != 0)
		return 0;

	/* Succeeded: this place is the chosen one. */
	return 1;
}

/* Sends the chosen signal to this process only. */
static void
send_signal(
	void)
{
	const char *name;
	int number;
	int differs;

	/* Takes INT unless the test named HUP. */
	number = SIGINT;
	name = getenv("ED_TEST_SIGNAL");
	if (name != NULL) {
		differs = strcmp(name, "HUP");
		if (differs == 0)
			number = SIGHUP;
	}

	/* Gives the signal its default, which the test's shell may have left ignored. */
	(void)signal(number, SIG_DFL);

	/* Sends it to this process. */
	(void)raise(number);
}
