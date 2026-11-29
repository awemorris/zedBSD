/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD cron userland command.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#ifndef CRON_SPOOL
#define CRON_SPOOL "/var/spool/cron"
#endif
#ifndef AT_SPOOL
#define AT_SPOOL "/var/spool/at"
#endif
#ifndef OUTPUT_SPOOL
#define OUTPUT_SPOOL "/var/spool/cron-output"
#endif

/* How many refused cron tables one pass remembers, so that each is logged once. */
#define CRON_REFUSED_MAX 64

/*
 * Why a spool entry was or was not read.
 *
 * Only root may write the spools, but a spool that was once open to
 * everyone, or a file root copied in, may still hold anyone's file, so the
 * daemon reads an entry only when its owner is the user the entry's name
 * says the job belongs to and nobody else can have written it.
 */
enum spool_verdict {
	SPOOL_TRUSTED,
	SPOOL_GONE,
	SPOOL_NOT_REGULAR,
	SPOOL_LINKED,
	SPOOL_WRITABLE,
	SPOOL_WRONG_OWNER,
	SPOOL_REPLACED
};

/*
 * One cron table that a pass over the spool refused, as it was then.
 *
 * The identity changes when the file is replaced, and the change time when
 * it is written, renamed or has its owner or mode changed, so a table that
 * matches is one already reported.
 */
struct refused_table {
	dev_t device;
	ino_t inode;
	time_t changed;
};

static volatile sig_atomic_t stopping;

/*
 * The cron tables the previous pass refused.
 *
 * Only the main loop's pass over the spool reads and replaces them: a pass
 * logs a refused table that is not here, and at its end this list becomes
 * what that pass refused.  A table the list had no room for is logged again
 * by the next pass.
 */
static struct refused_table refused_tables[CRON_REFUSED_MAX];
static size_t refused_count;

/*
 * The cron tables the current pass has refused so far.
 *
 * It is emptied when a pass starts and copied to refused_tables when the
 * pass ends.
 */
static struct refused_table refused_next[CRON_REFUSED_MAX];
static size_t refused_next_count;

static void spool_prepare(const char *path);
static void run_periodic(time_t current);
static void run_crontab(FILE *stream, uid_t uid, const struct tm *now);
static int field_matches(const char *field, int value);
static void execute_job(uid_t uid, const char *command, const char *job_id);
static void run_at_jobs(time_t current);
static int at_job_name(const char *name, long long *when, uid_t *uid);
static int spool_uid_parse(const char *text, const char **end, uid_t *uid);
static enum spool_verdict spool_open(int directory, const char *name, uid_t expected, struct stat *status, FILE **stream);
static void spool_refuse(const char *spool, const char *name, enum spool_verdict verdict, const struct stat *status, uid_t expected);
static int refused_before(const struct stat *status);
static void refused_remember(const struct stat *status);
static void stop(int number);

/*
 * Runs the cron command.
 */
int
main(
	void)
{
	time_t now;
	time_t last_minute;

	(void)signal(SIGTERM, stop);
	(void)signal(SIGINT, stop);

	/* Names the daemon in what it logs about the spools. */
	openlog("cron", LOG_PID, LOG_CRON);

	/*
	 * Makes the spools the daemon's own and private, whatever an older
	 * system or the file creation mask left them as.
	 */
	(void)mkdir("/var/spool", 0755);
	spool_prepare(CRON_SPOOL);
	spool_prepare(AT_SPOOL);
	(void)mkdir(OUTPUT_SPOOL, 0700);

	/* Continue while the operation condition remains true. */
	last_minute = (time_t)-1;
	while (!stopping) {
		now = time(NULL);

		/* Handles the now condition. */
		if (now / 60 != last_minute) {
			last_minute = now / 60;
			run_periodic(now);
		}
		run_at_jobs(now);
		sleep(1);
	}

	/* Reports successful completion. */
	return 0;
}

/*
 * Makes a spool, or puts it right: a directory owned by the daemon's user
 * and group with mode 0700, so that only crontab and at, which are
 * set-user-ID root, put files in it.  A link in the spool's place is not
 * followed; it is reported and the spool is left to the administrator.
 */
static void
spool_prepare(
	const char *path)
{
	struct stat status;
	uid_t owner;
	gid_t group;
	int descriptor;
	int error;

	/* Makes the spool when it is missing. */
	(void)mkdir(path, 0700);

	/* Opens the spool itself, not a link put in its place. */
	descriptor = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0) {
		syslog(LOG_WARNING, "cannot open the spool %s: %s", path, strerror(errno));
		return;
	}

	/* Examines what was opened. */
	error = fstat(descriptor, &status);
	if (error != 0) {
		syslog(LOG_WARNING, "cannot examine the spool %s: %s", path, strerror(errno));
		(void)close(descriptor);
		return;
	}

	/* Gives the spool to the daemon's user and group. */
	owner = geteuid();
	group = getegid();
	if (status.st_uid != owner || status.st_gid != group) {
		error = fchown(descriptor, owner, group);
		if (error != 0)
			syslog(LOG_WARNING, "cannot change the owner of the spool %s: %s", path, strerror(errno));
	}

	/* Closes the spool to everyone else. */
	if ((status.st_mode & 07777) != 0700) {
		error = fchmod(descriptor, 0700);
		if (error != 0)
			syslog(LOG_WARNING, "cannot change the mode of the spool %s: %s", path, strerror(errno));
	}

	(void)close(descriptor);
}

/* Runs this minute's jobs from every cron table its user owns. */
static void
run_periodic(
	time_t current)
{
	struct dirent *entry;
	struct stat status;
	struct tm now;
	struct tm *local;
	enum spool_verdict verdict;
	const char *end;
	FILE *stream;
	DIR *directory;
	uid_t uid;
	int descriptor;
	int parsed;
	int known;

	/* Opens the spool of cron tables, not a link put in its place. */
	descriptor = open(CRON_SPOOL, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0)
		return;
	directory = fdopendir(descriptor);
	if (directory == NULL) {
		(void)close(descriptor);
		return;
	}

	/* Breaks the minute down into the fields a table is matched against. */
	local = localtime_r(&current, &now);
	if (local == NULL) {
		(void)closedir(directory);
		return;
	}

	/* Starts this pass's list of refused tables afresh. */
	refused_next_count = 0;

	/* Runs the due jobs of each table, which is named by its user's ID. */
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;

		/* Skips an entry not named by a user ID alone, such as a table being written. */
		parsed = spool_uid_parse(entry->d_name, &end, &uid);
		if (!parsed)
			continue;
		if (*end != '\0')
			continue;

		/* Opens the table only when the user it is named by owns it. */
		verdict = spool_open(descriptor, entry->d_name, uid, &status, &stream);
		if (verdict == SPOOL_GONE)
			continue;
		if (verdict != SPOOL_TRUSTED) {
			/* Reports a refused table once, not every minute. */
			known = refused_before(&status);
			if (!known)
				spool_refuse(CRON_SPOOL, entry->d_name, verdict, &status, uid);
			refused_remember(&status);
			continue;
		}

		/* Runs the table's due jobs as its owner. */
		run_crontab(stream, uid, &now);
		(void)fclose(stream);
	}

	/* Keeps what this pass refused, for the next pass to compare with. */
	memcpy(refused_tables, refused_next, refused_next_count * sizeof(refused_next[0]));
	refused_count = refused_next_count;

	(void)closedir(directory);
}

/* Runs the jobs of one opened cron table that are due this minute. */
static void
run_crontab(
	FILE *stream,
	uid_t uid,
	const struct tm *now)
{
	char *fields[5], *cursor, *command, job_id[128];
	int index;
	char line[2048];
	unsigned line_number;

	line_number = 0;

	/* Process input until it is exhausted. */
	while (fgets(line, sizeof(line), stream) != NULL) {
		cursor = line;
		line_number++;

		/* Continue while the operation condition remains true. */
		while (*cursor == ' ' || *cursor == '\t')
			cursor++;

		/* Checks the current cursor position. */
		if (*cursor == '#' || *cursor == '\n' || *cursor == '\0')
			continue;

		/* Process each remaining element. */
		for (index = 0; index < 5; index++) {
			fields[index] =
			    strtok(index == 0 ? cursor : NULL, " \t\r\n");

			/* Handles the fields condition. */
			if (fields[index] == NULL)
				break;
		}
		command = strtok(NULL, "\r\n");

		/* Handles a failed field matches operation. */
		if (index != 5 || command == NULL ||
		    !field_matches(fields[0], now->tm_min) ||
		    !field_matches(fields[1], now->tm_hour) ||
		    !field_matches(fields[2], now->tm_mday) ||
		    !field_matches(fields[3], now->tm_mon + 1) ||
		    !field_matches(fields[4], now->tm_wday))
			continue;
		snprintf(job_id, sizeof(job_id), "cron.%lu.%u",
			 (unsigned long)uid, line_number);
		execute_job(uid, command, job_id);
	}
}

/* Supports the field matches operation. */
static int
field_matches(
	const char *field,
	int value)
{
	char *end;
	long expected;

	/* Selects the matching value. */
	if (strcmp(field, "*") == 0)
		return 1;
	expected = strtol(field, &end, 10);

	/* Returns the computed result. */
	return *field != '\0' && *end == '\0' && expected == value;
}

/* Supports the execute job operation. */
static void
execute_job(
	uid_t uid,
	const char *command,
	const char *job_id)
{
	struct passwd account, *found;
	char account_buffer[2048], output_path[320];
	pid_t child;
	int output, status;
	char *arguments[] = {"sh", "-c", (char *)command, NULL};

	snprintf(output_path, sizeof(output_path), "%s/%s", OUTPUT_SPOOL,
		 job_id);
	output = open(output_path, O_WRONLY | O_CREAT | O_APPEND, 0600);

	/* Handles a failed getpwuid r operation. */
	if (output < 0 ||
	    getpwuid_r(uid, &account, account_buffer, sizeof(account_buffer),
		       &found) != 0 ||
	    found == NULL) {
		/* Handles the output condition. */
		if (output >= 0)
			close(output);

		/* Returns the computed result. */
		return;
	}
	child = fork();

	/* Checks the child process state. */
	if (child == 0) {
		(void)setpgid(0, 0);

		/* Handles a failed initgroups operation. */
		if (initgroups(account.pw_name, account.pw_gid) != 0 ||
		    setgid(account.pw_gid) != 0 || setuid(account.pw_uid) != 0)
			_exit(126);
		(void)chdir(account.pw_dir[0] != '\0' ? account.pw_dir : "/");
		(void)dup2(output, STDOUT_FILENO);
		(void)dup2(output, STDERR_FILENO);

		/* Handles the output condition. */
		if (output > STDERR_FILENO)
			close(output);
		execv("/bin/sh", arguments);
		_exit(127);
	}
	close(output);

	/* Checks the child process state. */
	if (child > 0)
		(void)waitpid(child, &status, 0);
}

/* Runs every due at job whose submitter owns it, and removes it. */
static void
run_at_jobs(
	time_t current)
{
	char claimed[320], command[4096];
	char *line;
	struct dirent *entry;
	struct stat status;
	enum spool_verdict verdict;
	long long when;
	FILE *stream;
	size_t used;
	DIR *directory;
	uid_t uid;
	int descriptor;
	int length;
	int parsed;
	int error;

	/* Opens the spool of at jobs, not a link put in its place. */
	descriptor = open(AT_SPOOL, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0)
		return;
	directory = fdopendir(descriptor);
	if (directory == NULL) {
		(void)close(descriptor);
		return;
	}

	/* Runs each job that is due. */
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;

		/* Skips an entry that is not a job, or a job that is not due yet. */
		parsed = at_job_name(entry->d_name, &when, &uid);
		if (!parsed)
			continue;
		if (when > (long long)current)
			continue;

		/*
		 * Claims the job under a name that is not a job's, so that it
		 * is run once even if the daemon stops before removing it.
		 */
		length = snprintf(claimed, sizeof(claimed), "%s.run", entry->d_name);
		if (length < 0 || (size_t)length >= sizeof(claimed))
			continue;
		error = renameat(descriptor, entry->d_name, descriptor, claimed);
		if (error != 0)
			continue;

		/* Opens the job only when the user it is named by owns it. */
		verdict = spool_open(descriptor, claimed, uid, &status, &stream);
		if (verdict == SPOOL_TRUSTED) {
			/* Joins the job's lines, without its comments, into one command. */
			used = 0;
			for (;;) {
				line = fgets(command + used, sizeof(command) - used, stream);
				if (line == NULL)
					break;

				/* Keeps a line that is not a comment. */
				if (command[used] != '#')
					used += strlen(command + used);

				/* Stops at a command that fills the buffer. */
				if (used + 1 >= sizeof(command))
					break;
			}
			(void)fclose(stream);
			command[used] = '\0';

			/* Runs the job as the user who submitted it. */
			execute_job(uid, command, entry->d_name);
		} else if (verdict != SPOOL_GONE) {
			/* Reports a job it will not run; the job is removed below. */
			spool_refuse(AT_SPOOL, claimed, verdict, &status, uid);
		}

		/* Removes the claimed job, run or refused; a directory stays under its claimed name. */
		(void)unlinkat(descriptor, claimed, 0);
	}

	(void)closedir(directory);
}

/*
 * Reads an at job's name: when it is due, the submitter's user ID, the
 * submitting process's ID and a one-letter queue, joined by dots.
 */
static int
at_job_name(
	const char *name,
	long long *when,
	uid_t *uid)
{
	const char *cursor;
	char *end;
	int parsed;

	/* The time the job is due, in seconds since the epoch, with no sign. */
	if (name[0] < '0' || name[0] > '9')
		return 0;
	*when = strtoll(name, &end, 10);
	if (*end != '.')
		return 0;

	/* The user who submitted it. */
	parsed = spool_uid_parse(end + 1, &cursor, uid);
	if (!parsed)
		return 0;
	if (*cursor != '.')
		return 0;

	/* The submitting process's ID, which made the name unique. */
	cursor++;
	if (cursor[0] < '0' || cursor[0] > '9')
		return 0;
	(void)strtol(cursor, &end, 10);
	if (*end != '.')
		return 0;

	/* The queue's letter, which ends the name. */
	end++;
	if (end[0] == '\0')
		return 0;
	if (end[1] != '\0')
		return 0;

	/* Succeeded: the name is a job's. */
	return 1;
}

/*
 * Reads a user ID written the way crontab and at write one: decimal digits
 * with no sign, no leading zero and no more than a uid_t holds.  The end is
 * set to the first character after the digits.
 */
static int
spool_uid_parse(
	const char *text,
	const char **end,
	uid_t *uid)
{
	const char *cursor;
	unsigned long value;
	unsigned long digit;
	unsigned long highest;

	/* Refuses a name that does not start with a digit. */
	if (text[0] < '0' || text[0] > '9')
		return 0;

	/* Refuses a leading zero, so that one user has one name. */
	if (text[0] == '0' && text[1] >= '0' && text[1] <= '9')
		return 0;

	/* Adds up the digits, refusing a number larger than a user ID. */
	highest = (unsigned long)(uid_t)-1;
	value = 0;
	cursor = text;
	while (*cursor >= '0' && *cursor <= '9') {
		digit = (unsigned long)(*cursor - '0');

		/* Refuses a number that would not fit. */
		if (value > (highest - digit) / 10)
			return 0;

		/* Appends the digit. */
		value = value * 10 + digit;
		cursor++;
	}

	/* Succeeded: reports the user ID and where it ends. */
	*uid = (uid_t)value;
	*end = cursor;
	return 1;
}

/*
 * Opens a spool entry when the daemon can trust whose it is.
 *
 * The entry has to be a regular file that is not reached through a link,
 * has no other name, can be written by no one but its owner, and is owned by
 * the expected user.  Otherwise the reason is reported and nothing is left
 * open.  The status describes the entry whenever it could be examined, for
 * the caller's report.
 */
static enum spool_verdict
spool_open(
	int directory,
	const char *name,
	uid_t expected,
	struct stat *status,
	FILE **stream)
{
	struct stat named;
	FILE *opened;
	int descriptor;
	int error;

	*stream = NULL;

	/* Examines the entry itself, not what it may link to. */
	error = fstatat(directory, name, &named, AT_SYMLINK_NOFOLLOW);
	if (error != 0)
		return SPOOL_GONE;
	*status = named;

	/* Refuses a symbolic link, a directory or a device without opening it. */
	if (!S_ISREG(named.st_mode))
		return SPOOL_NOT_REGULAR;

	/*
	 * Opens the file without following a link and without waiting, in case
	 * something else has been put under the name since it was examined.
	 */
	descriptor = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0) {
		/* A file removed in the meantime has no job to run. */
		if (errno == ENOENT)
			return SPOOL_GONE;

		/* Anything else under the name is not the file examined. */
		return SPOOL_REPLACED;
	}

	/* Examines what was opened, which is what will be read. */
	error = fstat(descriptor, status);
	if (error != 0) {
		(void)close(descriptor);
		return SPOOL_REPLACED;
	}

	/* Refuses a file other than the one examined. */
	if (status->st_dev != named.st_dev || status->st_ino != named.st_ino) {
		(void)close(descriptor);
		return SPOOL_REPLACED;
	}

	/* Refuses a file with another name, which could be anyone's file linked in. */
	if (status->st_nlink != 1) {
		(void)close(descriptor);
		return SPOOL_LINKED;
	}

	/* Refuses a file that someone other than its owner may have written. */
	if ((status->st_mode & (S_IWGRP | S_IWOTH)) != 0) {
		(void)close(descriptor);
		return SPOOL_WRITABLE;
	}

	/* Refuses a file not owned by the user its name gives. */
	if (status->st_uid != expected) {
		(void)close(descriptor);
		return SPOOL_WRONG_OWNER;
	}

	/* Reads the file through a stream. */
	opened = fdopen(descriptor, "r");
	if (opened == NULL) {
		(void)close(descriptor);
		return SPOOL_GONE;
	}

	/* Succeeded: the caller reads and closes the stream. */
	*stream = opened;
	return SPOOL_TRUSTED;
}

/* Logs that a spool entry was not read, and why. */
static void
spool_refuse(
	const char *spool,
	const char *name,
	enum spool_verdict verdict,
	const struct stat *status,
	uid_t expected)
{
	const char *reason;

	/* Names the reason in words. */
	switch (verdict) {
	case SPOOL_NOT_REGULAR:
		reason = "not a regular file";
		break;
	case SPOOL_LINKED:
		reason = "has more than one link";
		break;
	case SPOOL_WRITABLE:
		reason = "writable by its group or others";
		break;
	case SPOOL_WRONG_OWNER:
		reason = "not owned by the user it is named for";
		break;
	case SPOOL_REPLACED:
		reason = "changed while it was opened";
		break;
	default:
		reason = "unreadable";
		break;
	}

	/* Logs the entry, whom it was for, and what it is. */
	syslog(LOG_WARNING,
	       "%s/%s ignored, %s (for uid %lu, owner %lu, mode %04lo)",
	       spool,
	       name,
	       reason,
	       (unsigned long)expected,
	       (unsigned long)status->st_uid,
	       (unsigned long)(status->st_mode & 07777));
}

/* Tells whether the previous pass refused this cron table unchanged. */
static int
refused_before(
	const struct stat *status)
{
	size_t index;

	/* Looks for the table among those refused last time. */
	for (index = 0; index < refused_count; index++) {
		if (refused_tables[index].device != status->st_dev)
			continue;
		if (refused_tables[index].inode != status->st_ino)
			continue;
		if (refused_tables[index].changed != status->st_ctime)
			continue;

		/* Found: it has been reported already. */
		return 1;
	}

	/* Not found: the refusal is new. */
	return 0;
}

/* Adds a cron table to the ones this pass refused. */
static void
refused_remember(
	const struct stat *status)
{
	struct refused_table *table;

	/* Leaves out a table there is no room for; the next pass reports it again. */
	if (refused_next_count >= CRON_REFUSED_MAX)
		return;

	/* Records the table as it is now. */
	table = &refused_next[refused_next_count];
	table->device = status->st_dev;
	table->inode = status->st_ino;
	table->changed = status->st_ctime;
	refused_next_count++;
}

/* Supports the stop operation. */
static void
stop(
	int number)
{
	(void)number;
	stopping = 1;
}
