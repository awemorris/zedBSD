/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD crontab userland command.
 *
 * The spool of cron tables belongs to root and nobody else may write it,
 * so the command is installed set-user-ID root.  It gives up root as soon
 * as it starts and takes it back only around the reads of the allow and
 * deny lists and the work on the caller's own table in the spool: making,
 * reading and removing the file named by the caller's user ID, which it
 * hands to the caller with mode 0600.  The table to install is opened and
 * read with the caller's own rights, before root is taken back.
 */

#include "userland/base/common/allow.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef CRON_SPOOL
#define CRON_SPOOL "/var/spool/cron"
#endif
#ifndef CRON_ALLOW
#define CRON_ALLOW "/etc/cron.allow"
#endif
#ifndef CRON_DENY
#define CRON_DENY "/etc/cron.deny"
#endif

/* The longest line a table may have, its end of line included. */
#define CRONTAB_LINE_MAX 1024

/* The largest table the command installs, so that one user cannot fill the spool's file system. */
#define CRONTAB_SIZE_MAX (256 * 1024)

/*
 * The caller's user and group IDs, and the user ID the program runs with.
 *
 * They are read once when the command starts.  The program's own user ID is
 * root when it is installed set-user-ID root, and the caller's otherwise.
 */
static uid_t caller_uid;
static gid_t caller_gid;
static uid_t program_uid;

static int privilege_drop(void);
static int privilege_raise(void);
static int table_name(char *name, size_t size);
static int spool_open(void);
static int table_list(void);
static int table_remove(void);
static int table_read(FILE *input, char **text, size_t *size);
static int table_install(const char *text, size_t size);
static int write_all(int descriptor, const char *text, size_t size);

/*
 * Runs the crontab command.
 */
int
main(
	int argc,
	char **argv)
{
	struct passwd *account;
	const char *user;
	FILE *input;
	char *text;
	size_t size;
	int allowed;
	int listing;
	int removing;
	int status;
	int error;

	/* Gives up the program's own rights until the spool is worked on. */
	caller_uid = getuid();
	caller_gid = getgid();
	program_uid = geteuid();
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "crontab: cannot give up privileges: %s\n", strerror(errno));
		return 1;
	}

	/* Refuses more than one operand. */
	if (argc > 2) {
		fprintf(stderr, "usage: crontab [-l|-r|file]\n");
		return 2;
	}

	/* Names the caller, whom the allow and deny lists know by name. */
	account = getpwuid(caller_uid);
	user = NULL;
	if (account != NULL)
		user = account->pw_name;

	/* Reads the allow and deny lists, which only root may be able to read. */
	error = privilege_raise();
	if (error != 0) {
		fprintf(stderr, "crontab: cannot take back privileges: %s\n", strerror(errno));
		return 1;
	}
	allowed = allow_check(CRON_ALLOW, CRON_DENY, caller_uid, user);
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "crontab: cannot give up privileges: %s\n", strerror(errno));
		return 1;
	}

	/* Refuses a user the lists do not let use cron. */
	if (!allowed) {
		fprintf(stderr, "crontab: you are not allowed to use cron\n");
		return 1;
	}

	/* Reads which operation the operand asks for: -l, -r or a file. */
	listing = 1;
	removing = 1;
	if (argc == 2) {
		listing = strcmp(argv[1], "-l");
		removing = strcmp(argv[1], "-r");
	}

	/* Shows the caller's table, and reports whether it could. */
	if (listing == 0) {
		status = table_list();
		return status;
	}

	/* Removes the caller's table, and reports whether it could. */
	if (removing == 0) {
		status = table_remove();
		return status;
	}

	/* Opens the new table with the caller's rights, from the file named or the standard input. */
	input = stdin;
	if (argc == 2) {
		input = fopen(argv[1], "r");
		if (input == NULL) {
			fprintf(stderr, "crontab: %s: %s\n", argv[1], strerror(errno));
			return 1;
		}
	}

	/* Reads the whole table before the spool is touched. */
	status = table_read(input, &text, &size);
	if (input != stdin)
		(void)fclose(input);
	if (status != 0)
		return status;

	/* Puts the table in the spool as the caller's. */
	status = table_install(text, size);
	free(text);
	if (status != 0)
		return status;

	/* Succeeded: the caller's table is installed. */
	return 0;
}

/* Runs with the caller's rights. */
static int
privilege_drop(
	void)
{
	int error;

	/* Takes the caller's user ID as the effective one. */
	error = seteuid(caller_uid);
	if (error != 0)
		return -1;

	/* Succeeded: the program has the caller's rights. */
	return 0;
}

/* Runs with the program's own rights, which the spool needs. */
static int
privilege_raise(
	void)
{
	int error;

	/* Takes the program's own user ID back as the effective one. */
	error = seteuid(program_uid);
	if (error != 0)
		return -1;

	/* Succeeded: the program has its own rights. */
	return 0;
}

/* Writes the name of the caller's table in the spool: the caller's user ID. */
static int
table_name(
	char *name,
	size_t size)
{
	int length;

	/* Writes the user ID in decimal, the form cron reads. */
	length = snprintf(name, size, "%lu", (unsigned long)caller_uid);
	if (length < 0 || (size_t)length >= size)
		return -1;

	/* Succeeded: the name is written. */
	return 0;
}

/*
 * Opens the spool of cron tables, which has to be the program's own and
 * writable by nobody else.  The caller has taken the program's rights.
 */
static int
spool_open(
	void)
{
	struct stat status;
	int descriptor;
	int error;

	/* Makes the spool when it is missing, private to its owner. */
	(void)mkdir(CRON_SPOOL, 0700);

	/* Opens the spool itself, not a link put in its place. */
	descriptor = open(CRON_SPOOL, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0) {
		fprintf(stderr, "crontab: %s: %s\n", CRON_SPOOL, strerror(errno));
		return -1;
	}

	/* Examines what was opened. */
	error = fstat(descriptor, &status);
	if (error != 0) {
		fprintf(stderr, "crontab: %s: %s\n", CRON_SPOOL, strerror(errno));
		(void)close(descriptor);
		return -1;
	}

	/* Refuses a spool someone else could have put a table in. */
	if (status.st_uid != program_uid || (status.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
		fprintf(stderr, "crontab: %s is not private to its owner\n", CRON_SPOOL);
		(void)close(descriptor);
		return -1;
	}

	/* Succeeded: the caller works in the spool through the descriptor. */
	return descriptor;
}

/* Copies the caller's table to the standard output. */
static int
table_list(
	void)
{
	char name[32], buffer[4096];
	ssize_t count;
	int spool;
	int descriptor;
	int saved;
	int error;

	/* Names the caller's table. */
	error = table_name(name, sizeof(name));
	if (error != 0)
		return 1;

	/* Opens the table in the spool with the program's rights. */
	error = privilege_raise();
	if (error != 0) {
		fprintf(stderr, "crontab: cannot take back privileges: %s\n", strerror(errno));
		return 1;
	}
	spool = spool_open();
	descriptor = -1;
	saved = 0;
	if (spool >= 0) {
		descriptor = openat(spool, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
		saved = errno;
		(void)close(spool);
	}
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "crontab: cannot give up privileges: %s\n", strerror(errno));
		if (descriptor >= 0)
			(void)close(descriptor);
		return 1;
	}

	/* Reports a spool that could not be used, or a caller without a table. */
	if (spool < 0)
		return 1;
	if (descriptor < 0) {
		if (saved == ENOENT) {
			fprintf(stderr, "crontab: no crontab for this user\n");
		} else {
			fprintf(stderr, "crontab: %s/%s: %s\n", CRON_SPOOL, name, strerror(saved));
		}
		return 1;
	}

	/* Copies the table out with the caller's rights. */
	error = 0;
	for (;;) {
		count = read(descriptor, buffer, sizeof(buffer));
		if (count <= 0)
			break;

		/* Stops at an output that cannot be written. */
		error = write_all(STDOUT_FILENO, buffer, (size_t)count);
		if (error != 0)
			break;
	}
	(void)close(descriptor);

	/* Reports a table that could not be read or written out. */
	if (count < 0 || error != 0)
		return 1;

	/* Succeeded: the table has been shown. */
	return 0;
}

/* Removes the caller's table from the spool. */
static int
table_remove(
	void)
{
	char name[32];
	int spool;
	int removed;
	int saved;
	int error;

	/* Names the caller's table. */
	error = table_name(name, sizeof(name));
	if (error != 0)
		return 1;

	/* Removes the table with the program's rights. */
	error = privilege_raise();
	if (error != 0) {
		fprintf(stderr, "crontab: cannot take back privileges: %s\n", strerror(errno));
		return 1;
	}
	spool = spool_open();
	removed = -1;
	saved = 0;
	if (spool >= 0) {
		removed = unlinkat(spool, name, 0);
		saved = errno;
		(void)close(spool);
	}
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "crontab: cannot give up privileges: %s\n", strerror(errno));
		return 1;
	}

	/* Reports a spool that could not be used, or a table that could not be removed. */
	if (spool < 0)
		return 1;
	if (removed != 0) {
		if (saved == ENOENT) {
			fprintf(stderr, "crontab: no crontab for this user\n");
		} else {
			fprintf(stderr, "crontab: %s/%s: %s\n", CRON_SPOOL, name, strerror(saved));
		}
		return 1;
	}

	/* Succeeded: the caller has no table any more. */
	return 0;
}

/*
 * Reads a whole table into memory, refusing a line or a table longer than
 * the command takes.  The text is the caller's to free.
 */
static int
table_read(
	FILE *input,
	char **text,
	size_t *size)
{
	char line[CRONTAB_LINE_MAX];
	char *grown;
	char *buffer;
	char *fetched;
	char *newline;
	size_t used;
	size_t length;
	int ended;
	int failed;

	/* Starts with an empty table, which an empty input installs. */
	buffer = malloc(1);
	if (buffer == NULL) {
		fprintf(stderr, "crontab: out of memory\n");
		return 1;
	}

	/* Collects the lines one at a time. */
	used = 0;
	for (;;) {
		fetched = fgets(line, sizeof(line), input);
		if (fetched == NULL)
			break;

		/* Refuses a line that does not fit, unless it is the last one without an end. */
		newline = strchr(line, '\n');
		ended = feof(input);
		if (newline == NULL && !ended) {
			fprintf(stderr, "crontab: line too long\n");
			free(buffer);
			return 1;
		}

		/* Refuses a table larger than the command installs. */
		length = strlen(line);
		if (used + length > CRONTAB_SIZE_MAX) {
			fprintf(stderr, "crontab: table too large\n");
			free(buffer);
			return 1;
		}

		/* Appends the line. */
		grown = realloc(buffer, used + length + 1);
		if (grown == NULL) {
			fprintf(stderr, "crontab: out of memory\n");
			free(buffer);
			return 1;
		}
		buffer = grown;
		memcpy(buffer + used, line, length);
		used += length;
	}

	/* Refuses an input that could not be read to its end. */
	failed = ferror(input);
	if (failed) {
		fprintf(stderr, "crontab: cannot read the table\n");
		free(buffer);
		return 1;
	}

	/* Succeeded: hands the table to the caller. */
	*text = buffer;
	*size = used;
	return 0;
}

/*
 * Installs a table as the caller's: written under a name cron does not read,
 * handed to the caller with mode 0600, and renamed over the caller's table.
 */
static int
table_install(
	const char *text,
	size_t size)
{
	char name[32], temporary[64];
	int spool;
	int descriptor;
	int length;
	int failed;
	int error;

	/* Names the caller's table and the file it is written in first. */
	error = table_name(name, sizeof(name));
	if (error != 0)
		return 1;
	length = snprintf(temporary, sizeof(temporary), "%s.tmp.%ld", name, (long)getpid());
	if (length < 0 || (size_t)length >= sizeof(temporary))
		return 1;

	/* Takes the program's rights, which the spool needs. */
	error = privilege_raise();
	if (error != 0) {
		fprintf(stderr, "crontab: cannot take back privileges: %s\n", strerror(errno));
		return 1;
	}

	/* Opens the spool. */
	spool = spool_open();
	if (spool < 0) {
		(void)privilege_drop();
		return 1;
	}

	/* Makes the new file, which nothing else has. */
	descriptor = openat(spool, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (descriptor < 0) {
		fprintf(stderr, "crontab: %s/%s: %s\n", CRON_SPOOL, temporary, strerror(errno));
		(void)close(spool);
		(void)privilege_drop();
		return 1;
	}

	/*
	 * Writes the table, gives the file to the caller, writable by the owner
	 * alone as cron requires, and puts it on the disk before it takes the
	 * place of the old table.
	 */
	failed = 0;
	error = write_all(descriptor, text, size);
	if (error != 0)
		failed = 1;
	if (!failed) {
		error = fchown(descriptor, caller_uid, caller_gid);
		if (error != 0)
			failed = 1;
	}
	if (!failed) {
		error = fchmod(descriptor, 0600);
		if (error != 0)
			failed = 1;
	}
	if (!failed) {
		error = fsync(descriptor);
		if (error != 0)
			failed = 1;
	}
	if (failed)
		fprintf(stderr, "crontab: %s/%s: %s\n", CRON_SPOOL, temporary, strerror(errno));

	/* Closes the new file, reporting a failure the writes did not. */
	error = close(descriptor);
	if (error != 0 && !failed) {
		fprintf(stderr, "crontab: %s/%s: %s\n", CRON_SPOOL, temporary, strerror(errno));
		failed = 1;
	}

	/* Replaces the caller's table with the new one. */
	if (!failed) {
		error = renameat(spool, temporary, spool, name);
		if (error != 0) {
			fprintf(stderr, "crontab: %s/%s: %s\n", CRON_SPOOL, name, strerror(errno));
			failed = 1;
		}
	}

	/* Removes the new file when it did not become the table. */
	if (failed)
		(void)unlinkat(spool, temporary, 0);
	(void)close(spool);

	/* Gives up the program's rights again. */
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "crontab: cannot give up privileges: %s\n", strerror(errno));
		return 1;
	}

	/* Reports a table that could not be installed. */
	if (failed)
		return 1;

	/* Succeeded: the new table is the caller's. */
	return 0;
}

/* Writes a whole buffer, however many writes it takes. */
static int
write_all(
	int descriptor,
	const char *text,
	size_t size)
{
	ssize_t written;
	size_t done;

	/* Writes until everything is out, retrying an interrupted write. */
	done = 0;
	while (done < size) {
		written = write(descriptor, text + done, size - done);
		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0)
			return -1;

		/* Moves past what was written. */
		done += (size_t)written;
	}

	/* Succeeded: the whole buffer is written. */
	return 0;
}
