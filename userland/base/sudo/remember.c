/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The memory of an authentication: for a while after the caller gave the
 * password, sudo does not ask again from the same session on the same
 * controlling terminal; without a terminal, from the same parent process; with
 * !tty_tickets, from anywhere.
 *
 * One file for each, /run/sudo/UID.t.SESSION, UID.p.PARENT or UID.u.0, in a
 * directory only root can reach, on the memory file system that every boot
 * makes anew.  It holds no secret: who authenticated, the kind, the terminal,
 * the session or the parent, and when on the monotonic clock.  The password is
 * not in it, and nothing made from it.
 *
 * A record saves a question, so every doubt asks: a directory or a file that
 * is not root's own and private, a link, a size or a field that differs, a
 * time not in the past, a clock that cannot be read.  A failure to write is
 * not told; the next run only asks again.  A failure to remove is told to the
 * caller, who takes the record to be gone.
 *
 * A session is told by the process ID of its first process, a parent by its
 * own.  A process ID comes again only after about INT32_MAX processes have
 * been made, and the records are gone at a reboot.  Only the same user's
 * programs could wait for one to come again, and they can already use the
 * user's terminal, so the process's generation is not kept.
 */

#include "userland/base/sudo/sudo.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

/* Where the records are, and whose they must be; a test names its own. */
#ifndef REMEMBER_DIRECTORY
#define REMEMBER_DIRECTORY	"/run/sudo"
#endif
#ifndef REMEMBER_OWNER
#define REMEMBER_OWNER		0
#endif

/* The first word of a record; a change of its layout takes another. */
#define REMEMBER_MAGIC		0x53554432U

/* The bytes of a file name "UID.K.PROCESS". */
#define REMEMBER_NAME_MAX	32U

/* The file's layout is its size: any other size is no record. */
typedef char remember_record_size_check[sizeof(struct remember_record) == 32 ? 1 : -1];

static int remember_open_directory(int create, int private);
static int remember_open_record(int directory, const struct remember_key *key, int flags);
static int remember_file_good(int descriptor, struct stat *status);
static void remember_name(const struct remember_key *key, char *name, size_t size);
static int remember_clock(uint64_t *now);
static int remember_owned_name(const char *name, const char *prefix);

/*
 * Tells whether a record read is this key's and still holds at now.
 */
int
remember_record_good(
	const void *bytes,
	size_t size,
	const struct remember_key *key,
	uint64_t now,
	uint64_t timeout)
{
	struct remember_record record;

	/* Exactly one record. */
	if (size != sizeof(record))
		return 0;
	memcpy(&record, bytes, sizeof(record));

	/* This layout, this caller, this kind and this place. */
	if (record.magic != REMEMBER_MAGIC)
		return 0;
	if (record.uid != key->uid ||
	    record.kind != key->kind ||
	    record.terminal != key->terminal ||
	    record.process != key->process)
		return 0;

	/* A time not after now, and less than the timeout ago. */
	if (record.when > now)
		return 0;
	if (now - record.when >= timeout)
		return 0;

	/* Succeeded: the record holds. */
	return 1;
}

/*
 * Tells whether the key's record lets the caller go unasked.  Returns 1,
 * or 0: ask.
 */
int
remember_valid(
	const struct remember_key *key,
	uint64_t timeout)
{
	unsigned char bytes[sizeof(struct remember_record) + 1U];
	struct stat status;
	uint64_t now;
	ssize_t amount;
	int directory;
	int descriptor;
	int good;
	int error;

	/* The directory, private to root. */
	directory = remember_open_directory(1, 1);
	if (directory < 0)
		return 0;

	/* The key's file, root's own, one name, and no link. */
	descriptor = remember_open_record(directory, key, O_RDONLY);
	(void)close(directory);
	if (descriptor < 0)
		return 0;
	good = remember_file_good(descriptor, &status);
	if (!good || status.st_size != (off_t)sizeof(struct remember_record)) {
		(void)close(descriptor);
		return 0;
	}

	/* The whole of it, and no more. */
	amount = read(descriptor, bytes, sizeof(bytes));
	(void)close(descriptor);
	if (amount < 0)
		return 0;

	/* Judged at this moment. */
	error = remember_clock(&now);
	if (error != 0)
		return 0;
	good = remember_record_good(bytes, (size_t)amount, key, now, timeout);

	/* Succeeded: the answer is the record's. */
	return good;
}

/*
 * Writes the key's record, with the time of now.  Without create it only
 * renews one that is there, writing into it: a record removed meanwhile, as by
 * -k, stays removed.
 */
void
remember_store(
	const struct remember_key *key,
	int create)
{
	struct remember_record record;
	struct stat status;
	uint64_t now;
	int directory;
	int descriptor;
	int good;
	int flags;
	int error;

	/* The time the record stands for. */
	error = remember_clock(&now);
	if (error != 0)
		return;

	/* The directory, private to root. */
	directory = remember_open_directory(create, 1);
	if (directory < 0)
		return;

	/* The key's file, made when there is none only if create says. */
	flags = O_WRONLY;
	if (create)
		flags |= O_CREAT;
	descriptor = remember_open_record(directory, key, flags);
	(void)close(directory);
	if (descriptor < 0)
		return;
	good = remember_file_good(descriptor, &status);
	if (!good) {
		(void)close(descriptor);
		return;
	}

	/* One record, in one write; two runs of one key differ only in the time. */
	memset(&record, 0, sizeof(record));
	record.magic = REMEMBER_MAGIC;
	record.uid = key->uid;
	record.kind = key->kind;
	record.terminal = key->terminal;
	record.process = key->process;
	record.when = now;
	error = ftruncate(descriptor, (off_t)sizeof(record));
	if (error == 0)
		(void)pwrite(descriptor, &record, sizeof(record), 0);
	(void)close(descriptor);
}

/*
 * Removes the key's record.  Returns 0 when there is none left, or an errno
 * value when there may be one that could not be removed.
 */
int
remember_forget(
	const struct remember_key *key)
{
	char name[REMEMBER_NAME_MAX];
	int directory;
	int failure;
	int error;

	/*
	 * Removing only makes the next run ask, so root's directory is enough.
	 * No directory, no record.
	 */
	directory = remember_open_directory(0, 0);
	if (directory < 0) {
		if (errno == ENOENT)
			return 0;
		return errno;
	}

	/* The key's file; one not there is as good as removed. */
	remember_name(key, name, sizeof(name));
	failure = 0;
	error = unlinkat(directory, name, 0);
	if (error != 0 && errno != ENOENT)
		failure = errno;
	(void)close(directory);

	/* Succeeded or not: the failure says. */
	return failure;
}

/*
 * Removes every record of a user, of every kind, trying each of them.
 * Returns 0 when none is left, or an errno value when some may be.
 */
int
remember_forget_all(
	uid_t uid)
{
	char prefix[REMEMBER_NAME_MAX];
	struct dirent *entry;
	DIR *stream;
	int directory;
	int removed;
	int owned;
	int failure;
	int error;

	/* The directory, read from its start.  No directory, no record. */
	directory = remember_open_directory(0, 0);
	if (directory < 0) {
		if (errno == ENOENT)
			return 0;
		return errno;
	}
	stream = fdopendir(directory);
	if (stream == NULL) {
		failure = errno;
		(void)close(directory);
		return failure;
	}
	(void)snprintf(prefix, sizeof(prefix), "%u.", (unsigned)uid);

	/*
	 * Passes until one removes nothing, since a removal may move the names not
	 * read yet; the last one tells what could not be removed.
	 */
	do {
		removed = 0;
		failure = 0;
		rewinddir(stream);
		for (;;) {
			errno = 0;
			entry = readdir(stream);
			if (entry == NULL)
				break;

			/* Only this user's records, by their names. */
			owned = remember_owned_name(entry->d_name, prefix);
			if (!owned)
				continue;
			error = unlinkat(directory, entry->d_name, 0);
			if (error == 0)
				removed = 1;
			else if (errno != ENOENT)
				failure = errno;
		}

		/* A listing cut short may have left records. */
		if (errno != 0)
			failure = errno;
	} while (removed);
	(void)closedir(stream);

	/* Succeeded or not: the failure says. */
	return failure;
}

/*
 * Opens the directory of the records, making it first when create says.  It
 * must be root's and no link; private also asks that no one else may reach it.
 * Returns the descriptor, or -1 with errno saying why (ENOENT: there is none).
 */
static int
remember_open_directory(
	int create,
	int private)
{
	static int reported;
	struct stat status;
	int descriptor;
	int reason;
	int error;

	/* Made private; a directory already there is judged as it is. */
	if (create)
		(void)mkdir(REMEMBER_DIRECTORY, 0700);
	descriptor = open(REMEMBER_DIRECTORY, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0 && errno != ELOOP && errno != ENOTDIR)
		return -1;

	/* A link, a file, another owner, or one others may reach is not used, and said once. */
	reason = errno;
	error = 1;
	if (descriptor >= 0) {
		error = fstat(descriptor, &status);
		reason = error == 0 ? EPERM : errno;
	}
	if (error != 0 || !S_ISDIR(status.st_mode) || status.st_uid != (uid_t)REMEMBER_OWNER ||
	    (private && (status.st_mode & 077) != 0)) {
		if (descriptor >= 0)
			(void)close(descriptor);
		if (private && !reported)
			syslog(LOG_NOTICE, "%s is not private; nothing is remembered", REMEMBER_DIRECTORY);
		reported = 1;
		errno = reason;
		return -1;
	}

	/* Succeeded: the directory is the one to use. */
	return descriptor;
}

/* Opens the key's file, never through a link, never waiting.  Returns the descriptor, or -1. */
static int
remember_open_record(
	int directory,
	const struct remember_key *key,
	int flags)
{
	char name[REMEMBER_NAME_MAX];
	int descriptor;

	/* The name says whose, which kind and which place. */
	remember_name(key, name, sizeof(name));
	descriptor = openat(directory, name, flags | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);

	/* Succeeded or not: the descriptor says. */
	return descriptor;
}

/* Tells whether an open file is a regular one of root's, with one name, that others may not reach. */
static int
remember_file_good(
	int descriptor,
	struct stat *status)
{
	int error;

	/* What was opened, not what the name says now. */
	error = fstat(descriptor, status);
	if (error != 0)
		return 0;
	if (!S_ISREG(status->st_mode) ||
	    status->st_uid != (uid_t)REMEMBER_OWNER ||
	    status->st_nlink != 1 ||
	    (status->st_mode & 077) != 0)
		return 0;

	/* Succeeded: the file is sudo's own. */
	return 1;
}

/* Writes "UID.K.PROCESS", K the kind's letter. */
static void
remember_name(
	const struct remember_key *key,
	char *name,
	size_t size)
{
	char letter;

	/* t: a terminal's session; p: a parent; u: the user. */
	letter = 'u';
	if (key->kind == REMEMBER_TERMINAL)
		letter = 't';
	else if (key->kind == REMEMBER_PARENT)
		letter = 'p';

	/* Two numbers of 32 bits, a letter and two dots always fit. */
	(void)snprintf(name, size, "%u.%c.%u", (unsigned)key->uid, letter, (unsigned)key->process);
}

/* The monotonic clock in nanoseconds, which no setting of the date moves.  Returns 0, or an errno value. */
static int
remember_clock(
	uint64_t *now)
{
	struct timespec time;
	int error;

	/* A time that cannot be read judges nothing. */
	error = clock_gettime(CLOCK_MONOTONIC, &time);
	if (error != 0)
		return errno;

	/* Succeeded: the time. */
	*now = (uint64_t)time.tv_sec * 1000000000U + (uint64_t)time.tv_nsec;
	return 0;
}

/* Tells whether a name is prefix ("UID."), a kind's letter, "." and then digits alone. */
static int
remember_owned_name(
	const char *name,
	const char *prefix)
{
	const char *cursor;
	size_t length;
	int differs;

	/* The user's prefix. */
	length = strlen(prefix);
	differs = strncmp(name, prefix, length);
	if (differs != 0)
		return 0;

	/* A kind of memory. */
	cursor = name + length;
	if ((cursor[0] != 't' && cursor[0] != 'p' && cursor[0] != 'u') || cursor[1] != '.')
		return 0;
	cursor += 2;

	/* A number, and nothing else. */
	if (*cursor == '\0')
		return 0;
	for (; *cursor != '\0'; cursor++) {
		if (*cursor < '0' || *cursor > '9')
			return 0;
	}

	/* Succeeded: the name is one of the user's records. */
	return 1;
}
