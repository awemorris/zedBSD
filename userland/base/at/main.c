/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD at userland command.
 *
 * The spool of at jobs belongs to root and nobody else may write it, so
 * the command is installed set-user-ID root.  It gives up root as soon as
 * it starts and takes it back only around the reads of the allow and deny
 * lists and the work on the caller's own jobs in the spool: making a job
 * file, which it hands to the caller with mode 0600, and listing and
 * removing the caller's jobs.  The commands of a new job are opened and
 * read with the caller's own rights, before root is taken back.
 */

#include "include/kern/os-name.h"
#include "userland/base/common/allow.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef AT_SPOOL
#define AT_SPOOL "/var/spool/at"
#endif
#ifndef AT_ALLOW
#define AT_ALLOW "/etc/at.allow"
#endif
#ifndef AT_DENY
#define AT_DENY "/etc/at.deny"
#endif

/* The largest job the command queues, so that one user cannot fill the spool's file system. */
#define AT_SIZE_MAX (1024 * 1024)

/*
 * The caller's user and group IDs, and the user ID the program runs with.
 *
 * They are read once when the command starts.  The program's own user ID is
 * root when it is installed set-user-ID root, and the caller's otherwise.
 */
static uid_t caller_uid;
static gid_t caller_gid;
static uid_t program_uid;

static const char *program_name(const char *path);
static int privilege_drop(void);
static int privilege_raise(void);
static int spool_open(void);
static int list_jobs(void);
static int job_owned(int spool, const char *name);
static int remove_jobs(int argc, char **argv, int first);
static int parse_time(int argc, char **argv, int first, time_t *result);
static int read_job(FILE *input, char **text, size_t *size);
static int submit_job(const char *text, size_t size, time_t when, char queue);
static int write_all(int descriptor, const char *text, size_t size);

/*
 * Runs the at command.
 */
int
main(
	int argc,
	char **argv)
{
	struct passwd *account;
	const char *name, *file, *user;
	char queue;
	FILE *input;
	char *text;
	size_t size;
	time_t when;
	int first, status;
	int allowed;
	int error;

	/* Gives up the program's own rights until the spool is worked on. */
	caller_uid = getuid();
	caller_gid = getgid();
	program_uid = geteuid();
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "at: cannot give up privileges: %s\n", strerror(errno));
		return 1;
	}

	name = program_name(argv[0]);
	file = NULL;
	queue = strcmp(name, "batch") == 0 ? 'b' : 'a';
	input = stdin;
	first = 1;

	/* Names the caller, whom the allow and deny lists know by name. */
	account = getpwuid(caller_uid);
	user = NULL;
	if (account != NULL)
		user = account->pw_name;

	/* Reads the allow and deny lists, which only root may be able to read. */
	error = privilege_raise();
	if (error != 0) {
		fprintf(stderr, "at: cannot take back privileges: %s\n", strerror(errno));
		return 1;
	}
	allowed = allow_check(AT_ALLOW, AT_DENY, caller_uid, user);
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "at: cannot give up privileges: %s\n", strerror(errno));
		return 1;
	}

	/* Refuses a user the lists do not let use at. */
	if (!allowed) {
		fprintf(stderr, "at: you are not allowed to use at\n");
		return 1;
	}

	/* Lists the caller's jobs when requested without operands. */
	if (first < argc && strcmp(argv[first], "-l") == 0) {
		/* Validates the command-line arguments. */
		if (first + 1 != argc) {
			/* Reports an invalid list request. */
			return 2;
		}

		status = list_jobs();

		/* Returns the listing status. */
		return status;
	}

	/* Removes the caller's selected jobs. */
	if (first < argc && strcmp(argv[first], "-r") == 0) {
		/* Validates the command-line arguments. */
		if (first + 1 == argc) {
			/* Reports a remove request without a job. */
			return 2;
		}

		status = remove_jobs(argc, argv, first + 1);

		/* Returns the removal status. */
		return status;
	}

	/* Selects the requested input file. */
	if (first + 1 < argc && strcmp(argv[first], "-f") == 0) {
		file = argv[first + 1];
		first += 2;
	}

	/* Parses the requested execution time. */
	if (parse_time(argc, argv, first, &when) != 0) {
		fprintf(stderr,
			"usage: %s [-f file] time | at -l | at -r job ...\n",
			name);

		/* Reports operation failure. */
		return 2;
	}

	/* Opens the requested input file with the caller's rights. */
	if (file != NULL && (input = fopen(file, "r")) == NULL) {
		fprintf(stderr, "at: %s: %s\n", file, strerror(errno));

		/* Reports operation failure. */
		return 1;
	}

	/* Reads the whole job before the spool is touched. */
	status = read_job(input, &text, &size);
	if (input != stdin)
		(void)fclose(input);
	if (status != 0)
		return status;

	/* Submits the completed job. */
	status = submit_job(text, size, when, queue);
	free(text);

	/* Propagates a failed submission. */
	if (status != 0)
		return status;

	/* Reports a successful submission. */
	return 0;
}

/* Supports the program name operation. */
static const char *
program_name(
	const char *path)
{
	const char *slash;

	slash = strrchr(path, '/');

	/* Returns the computed result. */
	return slash != NULL ? slash + 1 : path;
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

/*
 * Opens the spool of at jobs, which has to be the program's own and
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
	(void)mkdir(AT_SPOOL, 0700);

	/* Opens the spool itself, not a link put in its place. */
	descriptor = open(AT_SPOOL, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0) {
		fprintf(stderr, "at: %s: %s\n", AT_SPOOL, strerror(errno));
		return -1;
	}

	/* Examines what was opened. */
	error = fstat(descriptor, &status);
	if (error != 0) {
		fprintf(stderr, "at: %s: %s\n", AT_SPOOL, strerror(errno));
		(void)close(descriptor);
		return -1;
	}

	/* Refuses a spool someone else could have put a job in. */
	if (status.st_uid != program_uid || (status.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
		fprintf(stderr, "at: %s is not private to its owner\n", AT_SPOOL);
		(void)close(descriptor);
		return -1;
	}

	/* Succeeded: the caller works in the spool through the descriptor. */
	return descriptor;
}

/* Lists the caller's jobs, or every job for root. */
static int
list_jobs(
	void)
{
	DIR *directory;
	struct dirent *entry;
	int spool;
	int owned;
	int error;

	/* Reads the spool with the program's rights. */
	error = privilege_raise();
	if (error != 0) {
		fprintf(stderr, "at: cannot take back privileges: %s\n", strerror(errno));
		return 1;
	}
	spool = spool_open();
	directory = NULL;
	if (spool >= 0) {
		directory = fdopendir(spool);
		if (directory == NULL)
			(void)close(spool);
	}

	/* Names each job of the caller's; a name with a leading dot is a job being written. */
	if (directory != NULL) {
		for (;;) {
			entry = readdir(directory);
			if (entry == NULL)
				break;
			if (entry->d_name[0] == '.')
				continue;

			/* Names a job of the caller's. */
			owned = job_owned(spool, entry->d_name);
			if (owned)
				puts(entry->d_name);
		}
		(void)closedir(directory);
	}

	/* Gives up the program's rights again. */
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "at: cannot give up privileges: %s\n", strerror(errno));
		return 1;
	}

	/* Reports a spool that could not be read. */
	if (directory == NULL)
		return 1;

	/* Succeeded: the caller's jobs are listed. */
	return 0;
}

/*
 * Tells whether a spool entry is a job of the caller's: a regular file the
 * caller owns, looked at without following a link, or any job for root.
 */
static int
job_owned(
	int spool,
	const char *name)
{
	struct stat status;
	int error;

	/* Refuses a name that would leave the spool, or a job being written. */
	if (strchr(name, '/') != NULL || name[0] == '.' || name[0] == '\0')
		return 0;

	/* Examines the entry itself, not what it may link to. */
	error = fstatat(spool, name, &status, AT_SYMLINK_NOFOLLOW);
	if (error != 0)
		return 0;

	/* Refuses a link or anything else that is not a job's file. */
	if (!S_ISREG(status.st_mode))
		return 0;

	/* Root may see and remove every job. */
	if (caller_uid == 0)
		return 1;

	/* Refuses a job of someone else's. */
	if (status.st_uid != caller_uid)
		return 0;

	/* Succeeded: the job is the caller's. */
	return 1;
}

/* Removes the caller's selected jobs. */
static int
remove_jobs(
	int argc,
	char **argv,
	int first)
{
	int failed, index;
	int spool;
	int owned;
	int error;

	/* Works on the spool with the program's rights. */
	error = privilege_raise();
	if (error != 0) {
		fprintf(stderr, "at: cannot take back privileges: %s\n", strerror(errno));
		return 1;
	}
	spool = spool_open();

	/* Removes each named job that is the caller's. */
	failed = 0;
	for (index = first; index < argc; index++) {
		/* Refuses every job when the spool could not be opened. */
		if (spool < 0) {
			failed = 1;
			break;
		}

		/* Refuses a job that is not the caller's. */
		owned = job_owned(spool, argv[index]);
		if (!owned) {
			fprintf(stderr, "at: cannot remove %s\n", argv[index]);
			failed = 1;
			continue;
		}

		/* Removes the job. */
		error = unlinkat(spool, argv[index], 0);
		if (error != 0) {
			fprintf(stderr, "at: cannot remove %s\n", argv[index]);
			failed = 1;
		}
	}
	if (spool >= 0)
		(void)close(spool);

	/* Gives up the program's rights again. */
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "at: cannot give up privileges: %s\n", strerror(errno));
		return 1;
	}

	/* Returns the computed result. */
	return failed;
}

/* Supports the parse time operation. */
static int
parse_time(
	int argc,
	char **argv,
	int first,
	time_t *result)
{
	char *end_local;
	char text_local[32], *colon_local, *end_local1;
	long count, scale;
	unsigned long hour, minute;
	struct tm broken;
	time_t now;

	now = time(NULL);

	/* Validates the command-line arguments. */
	if (first == argc) {
		*result = now;
		/* Reports successful completion. */
		return 0;
	}

	/* Handles the selected command-line operation. */
	if (strcmp(argv[first], "now") == 0) {
		/* Validates the command-line arguments. */
		if (first + 1 == argc) {
			*result = now;
			/* Reports successful completion. */
			return 0;
		}

		/* Handles the selected command-line operation. */
		if (first + 4 == argc && strcmp(argv[first + 1], "+") == 0) {
			count = strtol(argv[first + 2], &end_local, 10);
			scale =
			    strcmp(argv[first + 3], "hours") == 0 ||
				    strcmp(argv[first + 3], "hour") == 0
				? 3600
				: 60;

			/* Validates the command-line arguments. */
			if (*end_local == '\0' && count >= 0 &&
			    (strstr(argv[first + 3], "minute") != NULL ||
			     strstr(argv[first + 3], "hour") != NULL)) {
				*result = now + count * scale;
				/* Reports successful completion. */
				return 0;
			}
		}
	}

	/* Validates the command-line arguments. */
	if (first + 1 != argc || strlen(argv[first]) >= sizeof(text_local))
		return -1;
	strcpy(text_local, argv[first]);
	colon_local = strchr(text_local, ':');

	/* Handles the colon local availability. */
	if (colon_local == NULL)
		return -1;
	*colon_local++ = '\0';
	hour = strtoul(text_local, &end_local1, 10);

	/* Handles the text local condition. */
	if (*text_local == '\0' || *end_local1 != '\0')
		return -1;
	minute = strtoul(colon_local, &end_local1, 10);

	/* Handles a failed localtime r operation. */
	if (*colon_local == '\0' || *end_local1 != '\0' || hour > 23 ||
	    minute > 59 || localtime_r(&now, &broken) == NULL)

		/* Reports operation failure. */
		return -1;
	broken.tm_hour = (int)hour;
	broken.tm_min = (int)minute;
	broken.tm_sec = 0;
	*result = mktime(&broken);
	/* Checks the operation result. */
	if (*result < now)
		*result += 24 * 60 * 60;
	/* Returns the computed result. */
	return *result == (time_t)-1 ? -1 : 0;
}


/*
 * Reads a whole job into memory, refusing one larger than the command
 * queues.  The text is the caller's to free.
 */
static int
read_job(
	FILE *input,
	char **text,
	size_t *size)
{
	char *buffer;
	char *grown;
	size_t used;
	size_t count;
	size_t capacity;
	int failed;

	/* Starts with room for a short job. */
	capacity = 4096;
	buffer = malloc(capacity);
	if (buffer == NULL) {
		fprintf(stderr, "at: out of memory\n");
		return 1;
	}

	/* Reads until the input ends, growing the buffer as it fills. */
	used = 0;
	for (;;) {
		count = fread(buffer + used, 1, capacity - used, input);
		used += count;
		if (used < capacity)
			break;

		/* Refuses a job larger than the command queues. */
		if (capacity >= AT_SIZE_MAX) {
			fprintf(stderr, "at: job too large\n");
			free(buffer);
			return 1;
		}

		/* Doubles the room. */
		grown = realloc(buffer, capacity * 2);
		if (grown == NULL) {
			fprintf(stderr, "at: out of memory\n");
			free(buffer);
			return 1;
		}
		buffer = grown;
		capacity *= 2;
	}

	/* Refuses an input that could not be read to its end. */
	failed = ferror(input);
	if (failed) {
		fprintf(stderr, "at: cannot read the job\n");
		free(buffer);
		return 1;
	}

	/* Succeeded: hands the job to the caller. */
	*text = buffer;
	*size = used;
	return 0;
}

/*
 * Queues a job as the caller's: written under a name cron does not read,
 * handed to the caller with mode 0600, and renamed to the job's name.
 */
static int
submit_job(
	const char *text,
	size_t size,
	time_t when,
	char queue)
{
	static const char header[] = "# " ZEDBSD_OS_NAME " at job\n";
	struct stat status;
	char name[128], temporary[128];
	int spool;
	int descriptor;
	int length;
	int failed;
	int error;

	/* Names the job and the file it is written in first. */
	length = snprintf(name, sizeof(name), "%lld.%lu.%ld.%c", (long long)when, (unsigned long)caller_uid, (long)getpid(), queue);
	if (length < 0 || (size_t)length >= sizeof(name))
		return 1;
	length = snprintf(temporary, sizeof(temporary), ".%s.new", name);
	if (length < 0 || (size_t)length >= sizeof(temporary))
		return 1;

	/* Takes the program's rights, which the spool needs. */
	error = privilege_raise();
	if (error != 0) {
		fprintf(stderr, "at: cannot take back privileges: %s\n", strerror(errno));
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
		fprintf(stderr, "at: %s/%s: %s\n", AT_SPOOL, temporary, strerror(errno));
		(void)close(spool);
		(void)privilege_drop();
		return 1;
	}

	/*
	 * Writes the job, gives the file to the caller, writable by the owner
	 * alone as cron requires, and puts it on the disk before it is queued.
	 */
	failed = 0;
	error = write_all(descriptor, header, sizeof(header) - 1);
	if (error != 0)
		failed = 1;
	if (!failed) {
		error = write_all(descriptor, text, size);
		if (error != 0)
			failed = 1;
	}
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
		fprintf(stderr, "at: %s/%s: %s\n", AT_SPOOL, temporary, strerror(errno));

	/* Closes the new file, reporting a failure the writes did not. */
	error = close(descriptor);
	if (error != 0 && !failed) {
		fprintf(stderr, "at: %s/%s: %s\n", AT_SPOOL, temporary, strerror(errno));
		failed = 1;
	}

	/* Refuses to put the job in the place of one already queued under its name. */
	if (!failed) {
		error = fstatat(spool, name, &status, AT_SYMLINK_NOFOLLOW);
		if (error == 0) {
			fprintf(stderr, "at: %s/%s: %s\n", AT_SPOOL, name, strerror(EEXIST));
			failed = 1;
		}
	}

	/* Queues the job under its name, where cron finds it. */
	if (!failed) {
		error = renameat(spool, temporary, spool, name);
		if (error != 0) {
			fprintf(stderr, "at: %s/%s: %s\n", AT_SPOOL, name, strerror(errno));
			failed = 1;
		}
	}

	/* Removes the new file when it did not become the job. */
	if (failed)
		(void)unlinkat(spool, temporary, 0);
	(void)close(spool);

	/* Gives up the program's rights again. */
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "at: cannot give up privileges: %s\n", strerror(errno));
		return 1;
	}

	/* Reports a job that could not be queued. */
	if (failed)
		return 1;

	/* Succeeded: the job is queued as the caller's. */
	printf("job %s at %lld\n", name, (long long)when);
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
