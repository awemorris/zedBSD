/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Opens a file with the flags a shell cannot ask for, and reports the result.
 *
 * Usage: open-create-symlink-hw-test open FLAGS PATH [DIRECTORY]
 *        open-create-symlink-hw-test race LINK COUNT
 *
 * open prints OK or the name of the error.  FLAGS is a word of letters:
 *   r  open for reading, w  for writing (one of the two comes first)
 *   c  O_CREAT, x  O_EXCL, n  O_NOFOLLOW, t  O_TRUNC
 * With DIRECTORY the path is resolved from that directory (openat).
 *
 * race starts COUNT processes that open LINK for appending with O_CREAT at
 * the same moment and write one line each.  It prints OK when every open
 * succeeded.
 *
 * tests/open-create-symlink-hw-test.sh runs it.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* The most processes race starts. */
#define RACE_MAX 64

static int parse_flags(const char *text, int *flags);
static const char *error_name(int error);
static int run_open(const char *letters, const char *path, const char *directory);
static int run_race(const char *link, int count);
static int race_child(const char *link, int gate);

/*
 * Runs the one operation the arguments name.
 */
int
main(
	int argc,
	char **argv)
{
	const char *directory;
	int status;

	/* Opens one path, from a directory when one is given. */
	if ((argc == 4 || argc == 5) && strcmp(argv[1], "open") == 0) {
		directory = NULL;
		if (argc == 5)
			directory = argv[4];
		status = run_open(argv[2], argv[3], directory);
		return status;
	}

	/* Lets many processes open one link at once. */
	if (argc == 4 && strcmp(argv[1], "race") == 0) {
		status = run_race(argv[2], atoi(argv[3]));
		return status;
	}

	/* Anything else is a mistake of the caller. */
	fprintf(stderr, "usage: %s open FLAGS PATH [DIRECTORY]\n", argv[0]);
	fprintf(stderr, "       %s race LINK COUNT\n", argv[0]);
	return 2;
}

/* Turns the letters into open flags; reports whether all were known. */
static int
parse_flags(
	const char *text,
	int *flags)
{
	size_t i;

	/* The first letter is the access mode. */
	if (text[0] == 'r')
		*flags = O_RDONLY;
	else if (text[0] == 'w')
		*flags = O_WRONLY;
	else
		return 0;

	/* Each further letter adds one flag. */
	for (i = 1; text[i] != '\0'; i++) {
		switch (text[i]) {
		case 'c':
			*flags |= O_CREAT;
			break;
		case 'x':
			*flags |= O_EXCL;
			break;
		case 'n':
			*flags |= O_NOFOLLOW;
			break;
		case 't':
			*flags |= O_TRUNC;
			break;
		default:
			return 0;
		}
	}

	/* Succeeded: every letter was known. */
	return 1;
}

/* Names the errors the test expects; any other is given by its text. */
static const char *
error_name(
	int error)
{
	/* The names a shell script can compare. */
	switch (error) {
	case EACCES:
		return "EACCES";
	case EEXIST:
		return "EEXIST";
	case EISDIR:
		return "EISDIR";
	case ELOOP:
		return "ELOOP";
	case ENOENT:
		return "ENOENT";
	case ENOTDIR:
		return "ENOTDIR";
	case EROFS:
		return "EROFS";
	default:
		return strerror(error);
	}
}

/* Opens one path and prints what came of it. */
static int
run_open(
	const char *letters,
	const char *path,
	const char *directory)
{
	int flags;
	int known;
	int base;
	int descriptor;

	/* Reads the flags. */
	flags = 0;
	known = parse_flags(letters, &flags);
	if (!known) {
		fprintf(stderr, "unknown flags: %s\n", letters);
		return 2;
	}

	/* Opens the directory the path starts in. */
	base = AT_FDCWD;
	if (directory != NULL) {
		base = open(directory, O_RDONLY | O_DIRECTORY);
		if (base < 0) {
			perror(directory);
			return 2;
		}
	}

	/* Asks for the file. */
	descriptor = openat(base, path, flags, 0644);
	if (descriptor < 0) {
		printf("%s\n", error_name(errno));
		return 0;
	}

	/* Succeeded: the descriptor closes with the process. */
	printf("OK\n");
	return 0;
}

/* Opens the link in one process of the race once the gate is closed. */
static int
race_child(
	const char *link,
	int gate)
{
	char byte;
	ssize_t count;
	int descriptor;

	/* Waits until the parent closes the gate, which starts every process. */
	count = read(gate, &byte, 1);
	if (count != 0)
		return 1;

	/* Opens the end of the link, making it if no one else has. */
	descriptor = open(link, O_WRONLY | O_CREAT | O_APPEND, 0644);
	if (descriptor < 0) {
		fprintf(stderr, "open: %s\n", error_name(errno));
		return 1;
	}

	/* Leaves one line in the file. */
	count = write(descriptor, "line\n", 5);
	if (count != 5)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Lets many processes create the end of one link at the same moment. */
static int
run_race(
	const char *link,
	int count)
{
	pid_t children[RACE_MAX];
	pid_t waited;
	int gate[2];
	int error;
	int status;
	int failed;
	int i;

	/* Bounds the number of processes. */
	if (count < 1 || count > RACE_MAX) {
		fprintf(stderr, "COUNT is 1 to %d\n", RACE_MAX);
		return 2;
	}

	/* The processes wait on a pipe that gives nothing but its end. */
	error = pipe(gate);
	if (error != 0) {
		perror("pipe");
		return 2;
	}

	/* Starts the processes; one that cannot start counts as failed. */
	failed = 0;
	for (i = 0; i < count; i++) {
		children[i] = fork();
		if (children[i] == 0) {
			(void)close(gate[1]);
			status = race_child(link, gate[0]);
			_exit(status);
		}

		/* Goes on with the processes that did start. */
		if (children[i] < 0)
			failed++;
	}

	/* Opens the race and waits for every process. */
	(void)close(gate[0]);
	(void)close(gate[1]);
	for (i = 0; i < count; i++) {
		if (children[i] < 0)
			continue;
		status = 0;
		waited = waitpid(children[i], &status, 0);
		if (waited != children[i] || status != 0)
			failed++;
	}

	/* Reports how many opens failed. */
	if (failed != 0) {
		printf("%d of %d failed\n", failed, count);
		return 0;
	}

	/* Succeeded: every process opened the file. */
	printf("OK\n");
	return 0;
}
