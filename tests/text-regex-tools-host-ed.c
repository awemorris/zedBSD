/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stands in for some calls of ed in its host test, to send it a signal, to
 * fail a call or a read, or to set how some signals are taken at a chosen
 * place.
 *
 * ed's main.c is compiled for the test with open, lseek, fcntl, fstat,
 * ftruncate, fsync, close, ferror and ed_buffer_insert renamed to the
 * functions below.
 * ED_TEST_PLACE names what to do: fstat, ftruncate and fsync send the signal
 * that ED_TEST_SIGNAL names, INT, HUP or TERM, in that call; fail-lseek,
 * fail-fcntl, fail-fstat, fail-ftruncate and fail-close make that call fail;
 * fail-insert-2 and fail-insert-4 fail the second or fourth buffer insertion
 * with ENOMEM; alias gives
 * the standard output itself for /dev/stdout, as zedBSD does; ferror fails a
 * file that was read to its end; defaults makes SIGPIPE and SIGXFSZ take their
 * default at the first check of a file, as under a shell.  A signal goes to
 * ed itself only.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct ed_buffer;

/* Counts buffer insertions in this process so fail-insert-2 can fail the second. */
static int insert_calls;

extern int ed_buffer_insert(struct ed_buffer *buffer, size_t position, const char *text, size_t length);

int ed_test_open(const char *path, int flags, ...);
off_t ed_test_lseek(int descriptor, off_t offset, int whence);
int ed_test_fcntl(int descriptor, int command, ...);
int ed_test_fstat(int descriptor, struct stat *information);
int ed_test_ftruncate(int descriptor, off_t length);
int ed_test_fsync(int descriptor);
int ed_test_close(int descriptor);
int ed_test_ferror(FILE *stream);
int ed_test_buffer_insert(struct ed_buffer *buffer, size_t position, const char *text, size_t length);
static int chosen(const char *place);
static void send_signal(void);

/*
 * Opens a file, or gives the standard output for /dev/stdout when chosen.
 */
int
ed_test_open(
	const char *path,
	int flags,
	...)
{
	va_list arguments;
	mode_t mode;
	int descriptor;
	int differs;
	int here;

	/* Takes the mode, which is given only for a file that may be made. */
	mode = 0;
	if ((flags & O_CREAT) != 0) {
		va_start(arguments, flags);
		mode = va_arg(arguments, mode_t);
		va_end(arguments);
	}

	/* Gives the descriptor that is held already for the name of it. */
	here = chosen("alias");
	if (here) {
		differs = strcmp(path, "/dev/stdout");
		if (differs == 0) {
			descriptor = dup(STDOUT_FILENO);
			return descriptor;
		}
	}

	/* Opens the file as asked. */
	descriptor = open(path, flags, mode);

	/* Reports what the system reported. */
	return descriptor;
}

/*
 * Moves or asks the offset of a descriptor, or fails when chosen.
 */
off_t
ed_test_lseek(
	int descriptor,
	off_t offset,
	int whence)
{
	off_t position;
	int here;

	/* Fails without asking. */
	here = chosen("fail-lseek");
	if (here) {
		errno = EIO;
		return -1;
	}

	/* Asks the system. */
	position = lseek(descriptor, offset, whence);

	/* Reports what the system reported. */
	return position;
}

/*
 * Asks the flags of a descriptor, or fails when chosen.  ed asks nothing that
 * takes a third argument.
 */
int
ed_test_fcntl(
	int descriptor,
	int command,
	...)
{
	int flags;
	int here;

	/* Fails without asking. */
	here = chosen("fail-fcntl");
	if (here) {
		errno = EIO;
		return -1;
	}

	/* Asks the system. */
	flags = fcntl(descriptor, command);

	/* Reports what the system reported. */
	return flags;
}

/*
 * Reports what kind of file is open, then sends the signal when chosen, or
 * fails when chosen.
 */
int
ed_test_fstat(
	int descriptor,
	struct stat *information)
{
	int error;
	int here;

	/* Fails without asking. */
	here = chosen("fail-fstat");
	if (here) {
		errno = EIO;
		return -1;
	}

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
 * Cuts a file to a length, then sends the signal when chosen, or fails without
 * cutting when chosen.
 */
int
ed_test_ftruncate(
	int descriptor,
	off_t length)
{
	int error;
	int here;

	/* Fails and leaves the file as it is. */
	here = chosen("fail-ftruncate");
	if (here) {
		errno = EIO;
		return -1;
	}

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
 * Closes a descriptor, then fails when chosen.
 */
int
ed_test_close(
	int descriptor)
{
	int error;
	int here;

	/* Closes it in any case, so that the descriptor is not lost. */
	error = close(descriptor);

	/* Claims that the close failed. */
	here = chosen("fail-close");
	if (here) {
		errno = EIO;
		return -1;
	}

	/* Reports what the system reported. */
	return error;
}

/*
 * Reports whether a stream has an error, or claims one or changes how signals
 * are taken when chosen.
 */
int
ed_test_ferror(
	FILE *stream)
{
	int here;
	int ended;
	int error;

	/* Gives the signals their default, which a parent may have changed. */
	here = chosen("defaults");
	if (here) {
		(void)signal(SIGPIPE, SIG_DFL);
		(void)signal(SIGXFSZ, SIG_DFL);
	}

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

/*
 * Inserts a line into the editor buffer, or fails the second insertion when
 * chosen.
 */
int
ed_test_buffer_insert(
	struct ed_buffer *buffer,
	size_t position,
	const char *text,
	size_t length)
{
	int here;
	int status;

	/* Fails the chosen insertion with ENOMEM to test partial input failure. */
	here = chosen("fail-insert-2");
	if (here) {
		insert_calls++;
		if (insert_calls == 2) {
			errno = ENOMEM;
			return -1;
		}
	}
	here = chosen("fail-insert-4");
	if (here) {
		insert_calls++;
		if (insert_calls == 4) {
			errno = ENOMEM;
			return -1;
		}
	}

	/* Delegates to the real buffer insertion. */
	status = ed_buffer_insert(buffer, position, text, length);
	if (status != 0)
		return status;

	/* Succeeded: the line was inserted into the buffer. */
	return 0;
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

	/* Takes INT unless the test named HUP or TERM. */
	number = SIGINT;
	name = getenv("ED_TEST_SIGNAL");
	if (name != NULL) {
		differs = strcmp(name, "HUP");
		if (differs == 0)
			number = SIGHUP;
		differs = strcmp(name, "TERM");
		if (differs == 0)
			number = SIGTERM;
	}

	/* Gives the signal its default, which the test's shell may have left ignored. */
	(void)signal(number, SIG_DFL);

	/* Sends it to this process. */
	(void)raise(number);
}
