/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD C library utmpx support.
 *
 * The user accounting database is a file of fixed-size records.  The reading
 * functions go forward through it from a position that setutxent resets, and
 * pututxline looks for the record to replace as getutxid would, from the
 * current position forward, and appends the record when there is none.
 *
 * Limits of this implementation:
 * - pututxline searches from the current position onward, as the
 *   specification says "as if by getutxid".  A caller that has read past a
 *   record with the same id does not replace it but appends a second one;
 *   call setutxent first to search the whole file.
 */

#include <utmpx.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/*
 * Serializes every use of the file descriptor, the position and the result.
 */
static pthread_mutex_t utmp_lock = PTHREAD_MUTEX_INITIALIZER;

/* The open descriptor of the database, or -1 when it is closed. */
static int utmp_fd = -1;

/* Whether utmp_fd was opened for writing as well as reading. */
static int utmp_writable;

/* The file offset of the next record getutxent reads. */
static off_t utmp_offset;

/*
 * Whether the last getutxent, getutxid or getutxline found a record, so that
 * the record just before utmp_offset is the one it returned.
 *
 * pututxline replaces that record without searching when it matches.  It is
 * cleared by a failed read, by setutxent, endutxent and pututxline.
 */
static int utmp_last_valid;

#if defined(KERN_DYNAMIC_LIBC) || defined(KERN_STATIC_TLS)
/* The record the reading functions return, which the next call overwrites. */
static _Thread_local struct utmpx utmp_result;
#else
/*
 * The utmpx interfaces return implementation-owned storage and this file
 * serializes access with utmp_lock.  Static executables intentionally use the
 * shared object because their linker contract does not include PT_TLS.
 */
static struct utmpx utmp_result;
#endif

static int utmp_open(int writing);
static int utmp_record_read(off_t offset, struct utmpx *entry);
static int utmp_matches(const struct utmpx *entry, const struct utmpx *key);
static int utmp_store(const struct utmpx *record);

/*
 * Rewinds the database to its first record.
 */
void
setutxent(
	void)
{
	/* Moves the reading position to the start. */
	pthread_mutex_lock(&utmp_lock);

	utmp_offset = 0;
	utmp_last_valid = 0;

	pthread_mutex_unlock(&utmp_lock);
}

/*
 * Reads the next record of the database.
 *
 * It returns a pointer to a record that the next call overwrites, or NULL at
 * the end of the file or on an error.
 */
struct utmpx *
getutxent(
	void)
{
	int status;
	int opened;

	/* Reads the record at the current position and moves past it. */
	pthread_mutex_lock(&utmp_lock);

	opened = utmp_open(0);
	status = -1;
	if (opened == 0) {
		status = utmp_record_read(utmp_offset, &utmp_result);
	}

	/* A record that was read becomes the one pututxline may replace. */
	utmp_last_valid = 0;
	if (status == 1) {
		utmp_offset += (off_t)sizeof(utmp_result);
		utmp_last_valid = 1;
	}

	pthread_mutex_unlock(&utmp_lock);

	/* No record: the database cannot be opened, the file ended or a read failed. */
	if (status != 1)
		return NULL;

	/* Succeeded: the record that was read. */
	return &utmp_result;
}

/*
 * Closes the database and rewinds it.
 */
void
endutxent(
	void)
{
	/* Closes the descriptor when one is open and forgets the position. */
	pthread_mutex_lock(&utmp_lock);

	if (utmp_fd >= 0) {
		close(utmp_fd);
	}

	/* Forgets the descriptor and the position. */
	utmp_fd = -1;
	utmp_writable = 0;
	utmp_offset = 0;
	utmp_last_valid = 0;

	pthread_mutex_unlock(&utmp_lock);
}

/*
 * Reads forward to the next record that has the type and id of the key.
 *
 * It returns that record, or NULL when there is none.
 */
struct utmpx *
getutxid(
	const struct utmpx *key)
{
	struct utmpx *entry;
	int matches;

	/* Refuses a missing key. */
	if (key == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Reads records until one matches the key. */
	entry = getutxent();
	while (entry != NULL) {
		matches = utmp_matches(entry, key);
		if (matches != 0)
			return entry;

		/* Reads the next record. */
		entry = getutxent();
	}

	/* No further record matches. */
	return NULL;
}

/*
 * Reads forward to the next login or user record on the line of the key.
 *
 * It returns that record, or NULL when there is none.
 */
struct utmpx *
getutxline(
	const struct utmpx *key)
{
	struct utmpx *entry;
	int different;

	/* Refuses a missing key. */
	if (key == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Reads records until a login or user record has the same line. */
	entry = getutxent();
	while (entry != NULL) {
		if (entry->ut_type == LOGIN_PROCESS || entry->ut_type == USER_PROCESS) {
			different = strncmp(entry->ut_line, key->ut_line,
					    sizeof(entry->ut_line));
			if (different == 0)
				return entry;
		}

		/* Reads the next record. */
		entry = getutxent();
	}

	/* No further record is on that line. */
	return NULL;
}

/*
 * Writes a record into the database.
 *
 * The record replaces the one that getutxid would find for it, or is appended
 * when there is none.  It returns a pointer to a copy of the record, or NULL
 * on an error.
 */
struct utmpx *
pututxline(
	const struct utmpx *entry)
{
	struct flock lock;
	struct utmpx record;
	int saved_errno;
	int error;
	int opened;
	int locked;

	/* Refuses a missing record. */
	if (entry == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Copies the record, since entry may be the static result that the search overwrites. */
	record = *entry;

	/* Opens the database for writing and locks it against other writers. */
	pthread_mutex_lock(&utmp_lock);

	opened = utmp_open(1);
	locked = -1;
	if (opened == 0) {
		memset(&lock, 0, sizeof(lock));
		lock.l_type = F_WRLCK;
		lock.l_whence = SEEK_SET;
		locked = fcntl(utmp_fd, F_SETLKW, &lock);
	}

	/* The database could not be opened for writing or could not be locked. */
	if (locked != 0) {
		saved_errno = errno;
		pthread_mutex_unlock(&utmp_lock);
		errno = saved_errno;
		return NULL;
	}

	/* Finds the record to replace and writes the new one there. */
	error = utmp_store(&record);
	saved_errno = errno;

	/* Lets other writers in and publishes the record that was written. */
	lock.l_type = F_UNLCK;
	fcntl(utmp_fd, F_SETLK, &lock);
	if (error == 0) {
		utmp_result = record;
	}

	pthread_mutex_unlock(&utmp_lock);

	/* The record could not be written; the store's error is kept. */
	if (error != 0) {
		errno = saved_errno;
		return NULL;
	}

	/* Succeeded: the record that was written. */
	return &utmp_result;
}

/*
 * Opens the database, for writing as well when asked.
 *
 * An open descriptor that cannot write is replaced by one that can, and the
 * reading position is kept.  It returns 0, or -1 with errno set.
 */
static int
utmp_open(
	int writing)
{
	int descriptor;

	/* A descriptor that is open and good enough is used as it is. */
	if (utmp_fd >= 0 && (writing == 0 || utmp_writable != 0))
		return 0;

	/* Opens the file for reading and writing, creating it when it is missing. */
	if (writing != 0) {
		descriptor = open(_PATH_UTMP, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
	} else {
		descriptor = open(_PATH_UTMP, O_RDONLY | O_CLOEXEC);
	}

	/* The file cannot be opened. */
	if (descriptor < 0)
		return -1;

	/* Replaces a read-only descriptor, keeping the reading position. */
	if (utmp_fd >= 0) {
		close(utmp_fd);
	} else {
		utmp_offset = 0;
		utmp_last_valid = 0;
	}

	/* Remembers the new descriptor and what it can do. */
	utmp_fd = descriptor;
	utmp_writable = writing;

	/* Succeeded: the database is open. */
	return 0;
}

/*
 * Reads the record at an offset.
 *
 * It returns 1 for a record, 0 at the end of the file and -1 on an error;
 * a record cut short by the end of the file is the error EIO.
 */
static int
utmp_record_read(
	off_t offset,
	struct utmpx *entry)
{
	ssize_t count;

	/* Reads one whole record. */
	count = pread(utmp_fd, entry, sizeof(*entry), offset);

	/* The end of the file. */
	if (count == 0)
		return 0;

	/* A short record or a failed read. */
	if (count != (ssize_t)sizeof(*entry)) {
		if (count >= 0) {
			errno = EIO;
		}

		/* The read failed. */
		return -1;
	}

	/* Succeeded: a whole record was read. */
	return 1;
}

/*
 * Tells whether a record is the one a key asks for.
 *
 * A key of type BOOT_TIME, OLD_TIME or NEW_TIME matches a record of the same
 * type.  A key of type INIT_PROCESS, LOGIN_PROCESS, USER_PROCESS or
 * DEAD_PROCESS matches a record of any of those four types with the same id.
 * Any other key matches nothing.
 */
static int
utmp_matches(
	const struct utmpx *entry,
	const struct utmpx *key)
{
	int same_id;

	/* A key that names a system time matches by type alone. */
	if (key->ut_type == BOOT_TIME || key->ut_type == OLD_TIME ||
	    key->ut_type == NEW_TIME) {
		if (entry->ut_type == key->ut_type)
			return 1;

		/* The record is of another type. */
		return 0;
	}

	/* Only a process key remains; any other type asks for nothing. */
	if (key->ut_type != INIT_PROCESS && key->ut_type != LOGIN_PROCESS &&
	    key->ut_type != USER_PROCESS && key->ut_type != DEAD_PROCESS)
		return 0;

	/* The record must be a process record too. */
	if (entry->ut_type != INIT_PROCESS && entry->ut_type != LOGIN_PROCESS &&
	    entry->ut_type != USER_PROCESS && entry->ut_type != DEAD_PROCESS)
		return 0;

	/* The two process records are the same when their ids are. */
	same_id = memcmp(entry->ut_id, key->ut_id, sizeof(entry->ut_id));
	if (same_id == 0)
		return 1;

	/* The ids differ. */
	return 0;
}

/*
 * Writes a record in place of the one it matches, or at the end.
 *
 * The database is open for writing and locked.  The record just read is
 * tried first; otherwise the search goes forward from the current position.
 * It returns 0, or -1 with errno set.
 */
static int
utmp_store(
	const struct utmpx *record)
{
	struct utmpx current;
	off_t target;
	int status;
	int matches;
	ssize_t written;

	/* Tries the record that the last read returned. */
	target = -1;
	if (utmp_last_valid != 0) {
		status = utmp_record_read(utmp_offset - (off_t)sizeof(current), &current);
		if (status < 0)
			return -1;

		/* The record just read is the one to replace. */
		matches = 0;
		if (status == 1) {
			matches = utmp_matches(&current, record);
		}

		/* A match is replaced in place. */
		if (matches != 0) {
			target = utmp_offset - (off_t)sizeof(current);
		}
	}

	/* Searches forward from the current position, ending at the end of the file. */
	if (target < 0) {
		target = utmp_offset;
		status = utmp_record_read(target, &current);
		while (status == 1) {
			matches = utmp_matches(&current, record);
			if (matches != 0)
				break;

			/* Moves on to the next record. */
			target += (off_t)sizeof(current);
			status = utmp_record_read(target, &current);
		}

		/* A read error ends the search. */
		if (status < 0)
			return -1;
	}

	/* Writes the record there, which is the end of the file when nothing matched. */
	written = pwrite(utmp_fd, record, sizeof(*record), target);
	if (written != (ssize_t)sizeof(*record)) {
		if (written >= 0) {
			errno = EIO;
		}

		/* The record was not written. */
		return -1;
	}

	/* Makes the record durable before other programs read it. */
	fsync(utmp_fd);

	/* Leaves the position just after the record written. */
	utmp_offset = target + (off_t)sizeof(*record);
	utmp_last_valid = 0;

	/* Succeeded: the record is in the database. */
	return 0;
}

void __utmpx_fork_lock(void);
void __utmpx_fork_unlock(void);

/*
 * Acquires the utmpx database mutex before fork().
 */
void
__utmpx_fork_lock(
	void)
{
	/* Holds utmp_lock across fork() so the child sees a consistent fd and offset. */
	(void)pthread_mutex_lock(&utmp_lock);
}

/*
 * Releases the utmpx database mutex after fork().
 */
void
__utmpx_fork_unlock(
	void)
{
	/* Gives utmp_lock back in both parent and child. */
	(void)pthread_mutex_unlock(&utmp_lock);
}
