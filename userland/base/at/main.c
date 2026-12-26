/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD at and batch userland commands.
 *
 * The command takes the options and operands of POSIX at: a job is queued
 * at a time given as timespec operands or a -t argument, listed with -l and
 * removed with -r.  batch is the same program queueing a job for now in
 * queue b with -m.  A queued job is a shell script that sets the umask, the
 * working directory and the environment of the caller before the commands
 * the caller wrote, so that cron can run it as it was submitted.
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
#include "userland/base/at/timespec.h"
#include "userland/base/common/allow.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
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
 * What the command line asked for.
 *
 * One instance is filled by parse_options and read by main to choose
 * between removing, listing and queueing a job.
 */
struct at_options {
	const char *file;
	const char *time_arg;
	char queue;
	int queue_given;
	int list;
	int remove;
	int mail;
};

/*
 * One block of text that grows as it is filled, in which the first part of
 * a job's script is built.  The text in it is always null-terminated.
 */
struct text_buffer {
	char *data;
	size_t used;
	size_t capacity;
};

/* One job as a listing shows it: its name and the time it is due. */
struct job_entry {
	long long when;
	char name[128];
};

/*
 * The jobs a listing has collected.
 *
 * The program's rights are needed only to read the spool, so the jobs are
 * kept here until they are given up and the jobs can be sorted and printed.
 */
struct job_list {
	struct job_entry *items;
	size_t count;
	size_t capacity;
};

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
static void usage(int is_batch);
static int parse_options(int argc, char **argv, int is_batch, struct at_options *options);
static int job_time(const struct at_options *options, int argc, char **argv, int first, time_t now, int is_batch, time_t *when);
static void format_time(time_t when, char *buffer, size_t size);
static void warn_about_shell(void);
static int privilege_drop(void);
static int privilege_raise(void);
static int spool_open(void);
static int list_jobs(int argc, char **argv, int first, char queue);
static int list_collect(int spool, const char *name, char queue, struct job_list *list);
static int list_add(struct job_list *list, long long when, const char *name);
static int list_compare(const void *left, const void *right);
static int job_name_parse(const char *name, long long *when, char *queue);
static int job_owned(int spool, const char *name);
static int remove_jobs(int argc, char **argv, int first);
static int read_job(FILE *input, char **text, size_t *size);
static int build_job_prefix(struct text_buffer *buffer, int mail, const char *user);
static int buffer_append(struct text_buffer *buffer, const char *text, size_t length);
static int buffer_append_string(struct text_buffer *buffer, const char *text);
static int buffer_append_quoted(struct text_buffer *buffer, const char *text, size_t length);
static int submit_job(const char *prefix, size_t prefix_size, const char *text, size_t size, time_t when, char queue);
static int write_all(int descriptor, const char *text, size_t size);

/*
 * Runs the at and batch commands.
 */
int
main(
	int argc,
	char **argv)
{
	struct at_options options;
	struct text_buffer prefix;
	struct passwd *account;
	const char *name, *user;
	FILE *input;
	char *text;
	size_t size;
	time_t now, when;
	char queue;
	int is_batch;
	int status;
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

	/* Uses the caller's locale for job times, its files read with the caller's rights. */
	(void)setlocale(LC_ALL, "");

	/* Tells whether the program was started as batch, which takes no arguments. */
	name = program_name(argv[0]);
	is_batch = 0;
	status = strcmp(name, "batch");
	if (status == 0)
		is_batch = 1;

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

	/* Reads the options and operands. */
	status = parse_options(argc, argv, is_batch, &options);
	if (status == 2)
		usage(is_batch);

	/* Stops on a use of the command that is none of its forms, or an error. */
	if (status != 0)
		return status;

	/* Removes the caller's selected jobs. */
	if (options.remove) {
		status = remove_jobs(argc, argv, optind);

		/* Reports whether every job was removed. */
		return status;
	}

	/* Lists the caller's jobs, those named or those of one queue. */
	if (options.list) {
		queue = '\0';
		if (options.queue_given)
			queue = options.queue;

		/* Lists the jobs asked for. */
		status = list_jobs(argc, argv, optind, queue);

		/* Reports whether every listing was made. */
		return status;
	}

	/* Works out when the job is due. */
	now = time(NULL);
	status = job_time(&options, argc, argv, optind, now, is_batch, &when);
	if (status != 0)
		return 1;

	/* Opens the requested input file with the caller's rights. */
	input = stdin;
	if (options.file != NULL) {
		input = fopen(options.file, "r");
		if (input == NULL) {
			fprintf(stderr, "at: %s: %s\n", options.file, strerror(errno));

			/* Reports the input that could not be opened. */
			return 1;
		}
	}

	/* Reads the whole job before the spool is touched. */
	status = read_job(input, &text, &size);
	if (input != stdin)
		(void)fclose(input);

	/* Stops when the job could not be read. */
	if (status != 0)
		return status;

	/* Builds the part of the script that restores the caller's surroundings. */
	warn_about_shell();
	memset(&prefix, 0, sizeof(prefix));
	status = build_job_prefix(&prefix, options.mail, user);
	if (status != 0) {
		free(prefix.data);
		free(text);
		return 1;
	}

	/* Submits the completed job. */
	status = submit_job(prefix.data, prefix.used, text, size, when, options.queue);
	free(prefix.data);
	free(text);

	/* Propagates a failed submission. */
	if (status != 0)
		return status;

	/* Reports a successful submission. */
	return 0;
}

/* Gives the last component of a path. */
static const char *
program_name(
	const char *path)
{
	const char *slash;

	/* Finds the last slash, after which the name starts. */
	slash = strrchr(path, '/');
	if (slash != NULL)
		return slash + 1;

	/* A path without a slash is the name. */
	return path;
}

/* Writes the synopsis of the command to the standard error. */
static void
usage(
	int is_batch)
{
	/* batch has no options. */
	if (is_batch) {
		fprintf(stderr, "usage: batch\n");
		return;
	}

	/* Lists the forms of at. */
	fprintf(stderr, "usage: at [-m] [-f file] [-q queuename] -t time_arg\n");
	fprintf(stderr, "       at [-m] [-f file] [-q queuename] timespec...\n");
	fprintf(stderr, "       at -r at_job_id...\n");
	fprintf(stderr, "       at -l -q queuename\n");
	fprintf(stderr, "       at -l [at_job_id...]\n");
}

/*
 * Reads the options and checks that they and the operands make one of the
 * forms of at.  Returns 0 to go on, 2 for a use of the command that is none
 * of its forms (the caller prints the usage), or 1 for an error reported here.
 */
static int
parse_options(
	int argc,
	char **argv,
	int is_batch,
	struct at_options *options)
{
	int option;
	int operands;

	/* Starts from the defaults: queue a, no mail. */
	memset(options, 0, sizeof(*options));
	options->queue = 'a';

	/* batch is at -q b -m now, and takes neither options nor operands. */
	if (is_batch) {
		if (argc != 1)
			return 2;

		/* Makes batch the same as at -q b -m. */
		options->queue = 'b';
		options->queue_given = 1;
		options->mail = 1;
		return 0;
	}

	/* Reads each option. */
	for (;;) {
		option = getopt(argc, argv, "f:lmq:rt:");
		if (option == -1)
			break;

		/* Records the option. */
		switch (option) {
		case 'f':
			options->file = optarg;
			break;
		case 'l':
			options->list = 1;
			break;
		case 'm':
			options->mail = 1;
			break;
		case 'q':
			/* A queue is named by one letter from a to z. */
			if (optarg[0] < 'a' || optarg[0] > 'z' || optarg[1] != '\0') {
				fprintf(stderr, "at: invalid queue name\n");
				return 1;
			}

			/* Takes the queue. */
			options->queue = optarg[0];
			options->queue_given = 1;
			break;
		case 'r':
			options->remove = 1;
			break;
		case 't':
			options->time_arg = optarg;
			break;
		default:
			return 2;
		}
	}

	/* Counts what follows the options. */
	operands = argc - optind;

	/* -r takes job names and nothing else. */
	if (options->remove) {
		if (options->list || options->mail || options->file != NULL)
			return 2;

		/* Refuses a time or a queue, which a removal does not take. */
		if (options->time_arg != NULL || options->queue_given)
			return 2;

		/* Refuses a removal that names no job. */
		if (operands < 1)
			return 2;

		/* Succeeded: the options make a removal. */
		return 0;
	}

	/* -l takes job names, or a queue without job names. */
	if (options->list) {
		if (options->mail || options->file != NULL || options->time_arg != NULL)
			return 2;

		/* Refuses a queue together with job names. */
		if (options->queue_given && operands > 0)
			return 2;

		/* Succeeded: the options make a listing. */
		return 0;
	}

	/* A new job needs the time from -t or from the operands, one of the two. */
	if (options->time_arg != NULL && operands > 0)
		return 2;

	/* Refuses a new job that has no time. */
	if (options->time_arg == NULL && operands == 0)
		return 2;

	/* Succeeded: the options and operands make a new job. */
	return 0;
}

/* Works out when a new job is due, from batch, -t or the timespec operands; reports a bad time itself. */
static int
job_time(
	const struct at_options *options,
	int argc,
	char **argv,
	int first,
	time_t now,
	int is_batch,
	time_t *when)
{
	char text[512];
	size_t used;
	size_t length;
	int index;
	int status;

	/* batch is due now. */
	if (is_batch) {
		*when = now;
		return 0;
	}

	/* Reads the time of -t, which has the form of touch -t. */
	if (options->time_arg != NULL) {
		status = at_touch_time_parse(options->time_arg, now, when);
		if (status != 0) {
			fprintf(stderr, "at: bad time specification\n");
			return -1;
		}

		/* Succeeded: the time of -t is read. */
		return 0;
	}

	/* Joins the timespec operands with a space between them. */
	used = 0;
	text[0] = '\0';
	for (index = first; index < argc; index++) {
		length = strlen(argv[index]);
		if (used + length + 2 > sizeof(text)) {
			fprintf(stderr, "at: bad time specification\n");
			return -1;
		}

		/* Separates this operand from the one before it. */
		if (index > first) {
			text[used] = ' ';
			used++;
		}

		/* Copies the operand. */
		memcpy(text + used, argv[index], length);
		used += length;
		text[used] = '\0';
	}

	/* Reads the timespec. */
	status = at_timespec_parse(text, now, when);
	if (status != 0) {
		fprintf(stderr, "at: bad time specification\n");
		return -1;
	}

	/* Succeeded: *when is the time the job is due. */
	return 0;
}

/* Writes a time as the date utility's %a %b %e %T %Y shows it, in the caller's zone. */
static void
format_time(
	time_t when,
	char *buffer,
	size_t size)
{
	struct tm fields;
	struct tm *local;
	size_t length;

	/* Takes the zone from TZ. */
	tzset();
	local = localtime_r(&when, &fields);
	if (local == NULL) {
		snprintf(buffer, size, "%lld", (long long)when);
		return;
	}

	/* Formats the time. */
	length = strftime(buffer, size, "%a %b %e %T %Y", &fields);
	if (length == 0)
		snprintf(buffer, size, "%lld", (long long)when);
}

/* Says that the job will run under /bin/sh when the caller's SHELL is another shell. */
static void
warn_about_shell(void)
{
	const char *shell;
	const char *base;
	int different;

	/* An unset or empty SHELL means sh already. */
	shell = getenv("SHELL");
	if (shell == NULL || shell[0] == '\0')
		return;

	/* Compares the last component of SHELL with sh. */
	base = program_name(shell);
	different = strcmp(base, "sh");
	if (different != 0)
		fprintf(stderr, "at: warning: commands will be executed using /bin/sh\n");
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
spool_open(void)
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

/*
 * Lists the caller's jobs, or every job for root: the jobs named by the
 * operands in the order named, or else the jobs of one queue (every queue
 * when it is the null character) in the order they are due.  One line a
 * job: its name, a tab and the time it is due.
 */
static int
list_jobs(
	int argc,
	char **argv,
	int first,
	char queue)
{
	struct job_list list;
	DIR *directory;
	struct dirent *entry;
	char stamp[64];
	size_t index;
	int spool;
	int named;
	int operand;
	int failed;
	int status;
	int error;

	/* Starts with no jobs collected. */
	memset(&list, 0, sizeof(list));
	failed = 0;
	named = 0;
	if (first < argc)
		named = 1;

	/* Reads the spool with the program's rights. */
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

	/* Looks up each named job, saying which of them are not the caller's. */
	if (named) {
		for (operand = first; operand < argc; operand++) {
			status = list_collect(spool, argv[operand], '\0', &list);
			if (status < 0) {
				fprintf(stderr, "at: out of memory\n");
				failed = 1;
				break;
			}

			/* Names a job that is not the caller's. */
			if (status > 0) {
				fprintf(stderr, "at: %s: no such job\n", argv[operand]);
				failed = 1;
			}
		}

		/* Closes the spool, in which the names were looked up. */
		(void)close(spool);
	} else {
		/* Collects each job of the caller's in the queue asked for. */
		directory = fdopendir(spool);
		if (directory == NULL) {
			(void)close(spool);
			failed = 1;
		} else {
			for (;;) {
				entry = readdir(directory);
				if (entry == NULL)
					break;

				/* Collects the entry when it is a job of the caller's in the queue asked for. */
				status = list_collect(spool, entry->d_name, queue, &list);
				if (status < 0) {
					fprintf(stderr, "at: out of memory\n");
					failed = 1;
					break;
				}
			}

			/* Closes the spool along with its directory stream. */
			(void)closedir(directory);
		}
	}

	/* Gives up the program's rights again. */
	error = privilege_drop();
	if (error != 0) {
		fprintf(stderr, "at: cannot give up privileges: %s\n", strerror(errno));
		free(list.items);
		return 1;
	}

	/* Puts the jobs of a whole listing in the order they are due. */
	if (!named && list.count > 1)
		qsort(list.items, list.count, sizeof(list.items[0]), list_compare);

	/* Writes each job's name and due time. */
	for (index = 0; index < list.count; index++) {
		format_time((time_t)list.items[index].when, stamp, sizeof(stamp));
		printf("%s\t%s\n", list.items[index].name, stamp);
	}

	/* Frees the collected jobs. */
	free(list.items);

	/* Reports a listing that could not be made in full. */
	if (failed)
		return 1;

	/* Succeeded: the jobs asked for are listed. */
	return 0;
}

/*
 * Adds a spool entry to the list when it is a job of the caller's in the
 * queue wanted (any queue for the null character).  Returns 0 when it was
 * added, 1 when it is not such a job and -1 when memory ran out.
 */
static int
list_collect(
	int spool,
	const char *name,
	char queue,
	struct job_list *list)
{
	long long when;
	char entry_queue;
	int owned;
	int status;

	/* Refuses an entry that is not the caller's. */
	owned = job_owned(spool, name);
	if (!owned)
		return 1;

	/* Refuses an entry whose name is not a job's. */
	status = job_name_parse(name, &when, &entry_queue);
	if (status != 0)
		return 1;

	/* Refuses a job of another queue than the one asked for. */
	if (queue != '\0' && entry_queue != queue)
		return 1;

	/* Keeps the job. */
	status = list_add(list, when, name);
	if (status != 0)
		return -1;

	/* Succeeded: the job is in the list. */
	return 0;
}

/* Appends a job to a list, growing the list as it fills; returns 0, or -1 when memory ran out. */
static int
list_add(
	struct job_list *list,
	long long when,
	const char *name)
{
	struct job_entry *grown;
	size_t capacity;
	size_t length;

	/* Refuses a name that does not fit an entry. */
	length = strlen(name);
	if (length >= sizeof(list->items[0].name))
		return -1;

	/* Makes room for one more entry. */
	if (list->count >= list->capacity) {
		capacity = list->capacity * 2;
		if (capacity == 0)
			capacity = 16;

		/* Grows the array to the new capacity. */
		grown = realloc(list->items, capacity * sizeof(list->items[0]));
		if (grown == NULL)
			return -1;

		/* Takes the grown array. */
		list->items = grown;
		list->capacity = capacity;
	}

	/* Fills the entry. */
	list->items[list->count].when = when;
	memcpy(list->items[list->count].name, name, length + 1);
	list->count++;

	/* Succeeded: the entry is in the list. */
	return 0;
}

/* Orders two job entries by the time they are due, then by name, for qsort. */
static int
list_compare(
	const void *left,
	const void *right)
{
	const struct job_entry *first;
	const struct job_entry *second;
	int order;

	/* Reads the entries qsort passes as untyped pointers. */
	first = (const struct job_entry *)left;
	second = (const struct job_entry *)right;

	/* The one due sooner comes first. */
	if (first->when < second->when)
		return -1;

	/* The one due later comes last. */
	if (first->when > second->when)
		return 1;

	/* Jobs due together are in the order of their names. */
	order = strcmp(first->name, second->name);

	/* Reports which name comes first. */
	return order;
}

/*
 * Reads the parts of a job's name, which is the due time, the submitter's
 * user ID, the submitting process's ID and a queue letter, joined by dots.
 * Returns 0 and the time and queue, or -1 when the name has another form.
 */
static int
job_name_parse(
	const char *name,
	long long *when,
	char *queue)
{
	const char *cursor;
	char *end;

	/* Reads the due time, which starts with a digit. */
	cursor = name;
	if (*cursor < '0' || *cursor > '9')
		return -1;

	/* Reads the due time. */
	*when = strtoll(cursor, &end, 10);
	if (*end != '.')
		return -1;

	/* Skips the submitter's user ID. */
	cursor = end + 1;
	if (*cursor < '0' || *cursor > '9')
		return -1;

	/* Skips the user ID. */
	(void)strtoul(cursor, &end, 10);
	if (*end != '.')
		return -1;

	/* Skips the submitting process's ID. */
	cursor = end + 1;
	if (*cursor < '0' || *cursor > '9')
		return -1;

	/* Skips the process ID. */
	(void)strtoul(cursor, &end, 10);
	if (*end != '.')
		return -1;

	/* Reads the queue letter, which ends the name. */
	cursor = end + 1;
	if (cursor[0] < 'a' || cursor[0] > 'z' || cursor[1] != '\0')
		return -1;

	/* Takes the queue letter. */
	*queue = cursor[0];

	/* Succeeded: the name is a job's. */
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

	/* Reports whether every named job was removed. */
	return failed;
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
 * Builds the first part of a job's script: the shell that runs it, who
 * submitted it, whether to mail the output, and the caller's umask, working
 * directory and environment, so that the commands that follow run as they
 * would have where the caller stood.  The cron daemon reads the two comment
 * lines that begin "at-".  SHELL is not carried over, because the job always
 * runs under /bin/sh.
 */
static int
build_job_prefix(
	struct text_buffer *buffer,
	int mail,
	const char *user)
{
	char directory[4096];
	char line[64];
	char **variable;
	const char *equals;
	const char *working;
	size_t name_length;
	size_t index;
	mode_t mask;
	char character;
	int valid;
	int is_shell;
	int different;
	int status;

	/* Writes the first lines, which name the interpreter and the job. */
	status = buffer_append_string(buffer, "#!/bin/sh\n# " ZEDBSD_OS_NAME " at job\n");
	if (status != 0)
		return -1;

	/* Writes whether the output goes by mail. */
	if (mail)
		status = buffer_append_string(buffer, "# at-mail: yes\n");
	else
		status = buffer_append_string(buffer, "# at-mail: no\n");

	/* Refuses a buffer that could not grow. */
	if (status != 0)
		return -1;

	/* Writes the submitter, by name when the user database knows it and else by number. */
	if (user != NULL) {
		snprintf(line, sizeof(line), "# at-user: %s\n", user);
	} else {
		snprintf(line, sizeof(line), "# at-user: %lu\n", (unsigned long)caller_uid);
	}

	/* Appends the line that names the submitter. */
	status = buffer_append_string(buffer, line);
	if (status != 0)
		return -1;

	/* Writes the file creation mask, which umask can only be read by setting it. */
	mask = umask(0);
	(void)umask(mask);
	snprintf(line, sizeof(line), "umask %03o\n", (unsigned int)mask);
	status = buffer_append_string(buffer, line);
	if (status != 0)
		return -1;

	/* Writes the move to the working directory, which the job stops at if it is gone. */
	working = getcwd(directory, sizeof(directory));
	if (working == NULL) {
		fprintf(stderr, "at: cannot get the working directory\n");
		return -1;
	}

	/* Starts the line that moves to the working directory. */
	status = buffer_append_string(buffer, "cd ");
	if (status != 0)
		return -1;

	/* Writes the directory, quoted. */
	status = buffer_append_quoted(buffer, directory, strlen(directory));
	if (status != 0)
		return -1;

	/* Ends the line, so that the job stops if the directory is gone. */
	status = buffer_append_string(buffer, " || exit 1\n");
	if (status != 0)
		return -1;

	/* Writes each variable of the environment that a shell can have, except SHELL. */
	for (variable = environ; variable != NULL && *variable != NULL; variable++) {
		equals = strchr(*variable, '=');
		if (equals == NULL)
			continue;

		/* Measures the name before the equals sign. */
		name_length = (size_t)(equals - *variable);
		if (name_length == 0)
			continue;

		/* Leaves out SHELL, which the job does not keep. */
		is_shell = 0;
		if (name_length == 5) {
			different = strncmp(*variable, "SHELL", 5);
			if (different == 0)
				is_shell = 1;
		}

		/* Skips SHELL. */
		if (is_shell)
			continue;

		/* Skips a name that is not a shell name: letters, digits and underscores, not starting with a digit. */
		valid = 1;
		for (index = 0; index < name_length; index++) {
			character = (*variable)[index];
			if (character == '_')
				continue;

			/* Accepts a lower-case letter. */
			if (character >= 'a' && character <= 'z')
				continue;

			/* Accepts an upper-case letter. */
			if (character >= 'A' && character <= 'Z')
				continue;

			/* Accepts a digit that is not the first character. */
			if (character >= '0' && character <= '9' && index > 0)
				continue;

			/* Rejects any other character. */
			valid = 0;
			break;
		}

		/* Skips a name a shell cannot have. */
		if (!valid)
			continue;

		/* Writes NAME='value'; export NAME. */
		status = buffer_append(buffer, *variable, name_length);
		if (status != 0)
			return -1;

		/* Writes the equals sign. */
		status = buffer_append_string(buffer, "=");
		if (status != 0)
			return -1;

		/* Writes the value, quoted. */
		status = buffer_append_quoted(buffer, equals + 1, strlen(equals + 1));
		if (status != 0)
			return -1;

		/* Writes the export of the name. */
		status = buffer_append_string(buffer, "; export ");
		if (status != 0)
			return -1;

		/* Writes the name to export. */
		status = buffer_append(buffer, *variable, name_length);
		if (status != 0)
			return -1;

		/* Ends the line. */
		status = buffer_append_string(buffer, "\n");
		if (status != 0)
			return -1;
	}

	/* Succeeded: the buffer holds the part of the script before the commands. */
	return 0;
}

/* Appends bytes to a text buffer, growing it as it fills; returns 0, or -1 when memory ran out. */
static int
buffer_append(
	struct text_buffer *buffer,
	const char *text,
	size_t length)
{
	char *grown;
	size_t capacity;

	/* Nothing to add. */
	if (length == 0)
		return 0;

	/* Makes room for the bytes and a null that ends the text. */
	if (buffer->used + length + 1 > buffer->capacity) {
		capacity = buffer->capacity * 2;
		if (capacity < buffer->used + length + 1)
			capacity = buffer->used + length + 1 + 1024;

		/* Grows the buffer. */
		grown = realloc(buffer->data, capacity);
		if (grown == NULL) {
			fprintf(stderr, "at: out of memory\n");
			return -1;
		}

		/* Takes the grown block. */
		buffer->data = grown;
		buffer->capacity = capacity;
	}

	/* Copies the bytes. */
	memcpy(buffer->data + buffer->used, text, length);
	buffer->used += length;
	buffer->data[buffer->used] = '\0';

	/* Succeeded: the bytes are in the buffer. */
	return 0;
}

/* Appends a null-terminated string to a text buffer; returns 0, or -1 when memory ran out. */
static int
buffer_append_string(
	struct text_buffer *buffer,
	const char *text)
{
	int status;

	/* Appends the string without its null. */
	status = buffer_append(buffer, text, strlen(text));
	if (status != 0)
		return -1;

	/* Succeeded: the string is in the buffer. */
	return 0;
}

/*
 * Appends text between single quotes, which a shell takes literally; a
 * single quote in the text is written as '\'' (close, escaped quote, open).
 * Returns 0, or -1 when memory ran out.
 */
static int
buffer_append_quoted(
	struct text_buffer *buffer,
	const char *text,
	size_t length)
{
	size_t index;
	size_t run;
	int status;

	/* Opens the quotes. */
	status = buffer_append(buffer, "'", 1);
	if (status != 0)
		return -1;

	/* Writes the text, breaking out of the quotes around each single quote in it. */
	run = 0;
	for (index = 0; index < length; index++) {
		if (text[index] != '\'')
			continue;

		/* Writes the text before the quote. */
		status = buffer_append(buffer, text + run, index - run);
		if (status != 0)
			return -1;

		/* Writes a quote as '\'' (close, escaped quote, open). */
		status = buffer_append(buffer, "'\\''", 4);
		if (status != 0)
			return -1;

		/* Starts the next run after the quote. */
		run = index + 1;
	}

	/* Writes the text after the last quote. */
	status = buffer_append(buffer, text + run, length - run);
	if (status != 0)
		return -1;

	/* Closes the quotes. */
	status = buffer_append(buffer, "'", 1);
	if (status != 0)
		return -1;

	/* Succeeded: the text is quoted in the buffer. */
	return 0;
}

/*
 * Queues a job as the caller's: written under a name cron does not read,
 * handed to the caller with mode 0600, and renamed to the job's name.  The
 * job is the prefix that restores the caller's surroundings and then the
 * commands the caller wrote.  Once it is queued, its name and due time are
 * written to the standard error.
 */
static int
submit_job(
	const char *prefix,
	size_t prefix_size,
	const char *text,
	size_t size,
	time_t when,
	char queue)
{
	struct stat status;
	char name[128], temporary[128];
	char stamp[64];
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
	error = write_all(descriptor, prefix, prefix_size);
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

	/* Tells the caller the job's name and when it is due; the exit status does not depend on it. */
	format_time(when, stamp, sizeof(stamp));
	fprintf(stderr, "job %s at %s\n", name, stamp);

	/* Succeeded: the job is queued as the caller's. */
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
