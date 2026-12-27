/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD C library account support.
 */

#include <pwd.h>
#include <grp.h>
#include <shadow.h>

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "account-internal.h"

#define ACCOUNT_LINE_INITIAL 256U
#define ACCOUNT_GROUP_MAX 16

/*
 * One growable decoding buffer backing the non-reentrant account lookups.
 *
 * Each thread keeps one instance per database.  It starts empty, allocates
 * ACCOUNT_RESULT_MAX bytes on first use, doubles only on ERANGE, and is
 * released on thread exit.
 */
struct account_buffer {
	char *data;
	size_t capacity;
};

static pthread_mutex_t account_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *passwd_stream, *group_stream, *shadow_stream;
static _Thread_local struct passwd passwd_result;
static _Thread_local struct group group_result;
static _Thread_local struct spwd shadow_result;
static _Thread_local struct account_buffer passwd_buffer;
static _Thread_local struct account_buffer group_buffer;
static _Thread_local struct account_buffer shadow_buffer;

void __account_thread_exit(void);
static int account_buffer_grow(struct account_buffer *buf);
static int account_buffer_ensure(struct account_buffer *buf);
static int account_read_line(FILE *stream, char **line_out, size_t *capacity_out, size_t *length_out);
static int passwd_lookup(const char *name, uid_t uid, int by_name, struct passwd *entry, char *buffer, size_t size, struct passwd **result);
static int passwd_parse(const char *line, struct passwd *entry, char *buffer, size_t size);
static unsigned split_fields(char *line, char **field, unsigned maximum);
static int parse_id(const char *text, uint32_t *value);
static int group_lookup(const char *name, gid_t gid, int by_name, struct group *entry, char *buffer, size_t size, struct group **result);
static int group_parse(const char *line, struct group *entry, char *buffer, size_t size);
static int shadow_parse(const char *line, struct spwd *entry, char *buffer, size_t size);
static long shadow_number(const char *s, unsigned long empty);
static long shadow_expire(const char *text);

/*
 * Implements the getpwnam r operation.
 */
int
getpwnam_r(
	const char *name,
	struct passwd *entry,
	char *buffer,
	size_t size,
	struct passwd **result)
{
	int function_result;

	/* Handles the name availability. */
	if (name == NULL || entry == NULL || buffer == NULL || result == NULL)
		return EINVAL;

	/* Obtains the passwd lookup result. */
	function_result = passwd_lookup(name, 0, 1, entry, buffer, size, result);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getpwuid r operation.
 */
int
getpwuid_r(
	uid_t uid,
	struct passwd *entry,
	char *buffer,
	size_t size,
	struct passwd **result)
{
	int function_result;

	/* Handles the entry availability. */
	if (entry == NULL || buffer == NULL || result == NULL)
		return EINVAL;

	/* Obtains the passwd lookup result. */
	function_result = passwd_lookup(NULL, uid, 0, entry, buffer, size, result);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getpwnam operation.
 */
struct passwd *
getpwnam(
	const char *name)
{
	struct passwd *result;
	int error;

	result = NULL;

	/* Ensures the thread's passwd buffer is allocated and grows it on ERANGE. */
	error = account_buffer_ensure(&passwd_buffer);
	while (error == 0) {
		error = getpwnam_r(name, &passwd_result, passwd_buffer.data,
				   passwd_buffer.capacity, &result);
		if (error != ERANGE)
			break;
		error = account_buffer_grow(&passwd_buffer);
	}

	/* Reports any lookup or allocation failure via errno. */
	if (error != 0) {
		errno = error;
		return NULL;
	}

	/* Returns the matching entry or NULL if not found. */
	return result;
}

/*
 * Implements the getpwuid operation.
 */
struct passwd *
getpwuid(
	uid_t uid)
{
	struct passwd *result;
	int error;

	result = NULL;

	/* Ensures the thread's passwd buffer is allocated and grows it on ERANGE. */
	error = account_buffer_ensure(&passwd_buffer);
	while (error == 0) {
		error = getpwuid_r(uid, &passwd_result, passwd_buffer.data,
				   passwd_buffer.capacity, &result);
		if (error != ERANGE)
			break;
		error = account_buffer_grow(&passwd_buffer);
	}

	/* Reports any lookup or allocation failure via errno. */
	if (error != 0) {
		errno = error;
		return NULL;
	}

	/* Returns the matching entry or NULL if not found. */
	return result;
}

/*
 * Implements the setpwent operation.
 */
void
setpwent(
	void)
{
	pthread_mutex_lock(&account_lock);

	/* Handles the passwd stream availability. */
	if (passwd_stream != NULL)
		fclose(passwd_stream);
	passwd_stream = fopen("/etc/passwd", "r");
	pthread_mutex_unlock(&account_lock);
}

/*
 * Implements the getpwent operation.
 */
struct passwd *
getpwent(
	void)
{
	char *line;
	size_t capacity;
	size_t length;
	struct passwd *result;
	int status;
	int error;
	int saved_errno;

	line = NULL;
	capacity = 0;
	result = NULL;
	saved_errno = 0;
	pthread_mutex_lock(&account_lock);

	/* Opens the passwd stream on first read. */
	if (passwd_stream == NULL)
		passwd_stream = fopen("/etc/passwd", "r");

	/* Reads complete lines until one parses as a passwd entry. */
	while (passwd_stream != NULL) {
		status = account_read_line(passwd_stream, &line, &capacity, &length);
		if (status < 0) {
			saved_errno = errno;
			break;
		}
		if (status == 0)
			break;
		if (line[0] == '#' || line[0] == '\n')
			continue;

		/* Decodes the line into the thread's passwd buffer, growing on ERANGE. */
		error = account_buffer_ensure(&passwd_buffer);
		while (error == 0) {
			error = passwd_parse(line, &passwd_result, passwd_buffer.data,
					     passwd_buffer.capacity);
			if (error != ERANGE)
				break;
			error = account_buffer_grow(&passwd_buffer);
		}
		if (error == 0) {
			result = &passwd_result;
			break;
		}
		if (error != EINVAL) {
			saved_errno = error;
			break;
		}
	}
	pthread_mutex_unlock(&account_lock);
	free(line);

	/* Restores any read or allocation error for the caller. */
	if (saved_errno != 0)
		errno = saved_errno;

	/* Returns the next entry or NULL at end of file or on error. */
	return result;
}

/*
 * Implements the endpwent operation.
 */
void
endpwent(
	void)
{
	pthread_mutex_lock(&account_lock);

	/* Handles the passwd stream availability. */
	if (passwd_stream != NULL)
		fclose(passwd_stream);
	passwd_stream = NULL;
	pthread_mutex_unlock(&account_lock);
}

/*
 * Implements the getgrnam r operation.
 */
int
getgrnam_r(
	const char *n,
	struct group *g,
	char *b,
	size_t z,
	struct group **r)
{
	int function_result;

	/* Checks the current item count. */
	if (!n || !g || !b || !r)
		return EINVAL;

	/* Obtains the group lookup result. */
	function_result = group_lookup(n, 0, 1, g, b, z, r);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getgrgid r operation.
 */
int
getgrgid_r(
	gid_t id,
	struct group *g,
	char *b,
	size_t z,
	struct group **r)
{
	int function_result;

	/* Handles the g condition. */
	if (!g || !b || !r)
		return EINVAL;

	/* Obtains the group lookup result. */
	function_result = group_lookup(NULL, id, 0, g, b, z, r);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the getgrnam operation.
 */
struct group *
getgrnam(
	const char *n)
{
	struct group *r;
	int e;

	r = NULL;

	/* Ensures the thread's group buffer is allocated and grows it on ERANGE. */
	e = account_buffer_ensure(&group_buffer);
	while (e == 0) {
		e = getgrnam_r(n, &group_result, group_buffer.data,
			       group_buffer.capacity, &r);
		if (e != ERANGE)
			break;
		e = account_buffer_grow(&group_buffer);
	}

	/* Reports any lookup or allocation failure via errno. */
	if (e != 0) {
		errno = e;
		return NULL;
	}

	/* Returns the matching entry or NULL if not found. */
	return r;
}

/*
 * Implements the getgrgid operation.
 */
struct group *
getgrgid(
	gid_t id)
{
	struct group *r;
	int e;

	r = NULL;

	/* Ensures the thread's group buffer is allocated and grows it on ERANGE. */
	e = account_buffer_ensure(&group_buffer);
	while (e == 0) {
		e = getgrgid_r(id, &group_result, group_buffer.data,
			       group_buffer.capacity, &r);
		if (e != ERANGE)
			break;
		e = account_buffer_grow(&group_buffer);
	}

	/* Reports any lookup or allocation failure via errno. */
	if (e != 0) {
		errno = e;
		return NULL;
	}

	/* Returns the matching entry or NULL if not found. */
	return r;
}

/*
 * Implements the setgrent operation.
 */
void
setgrent(
	void)
{
	pthread_mutex_lock(&account_lock);

	/* Handles the group stream condition. */
	if (group_stream)
		fclose(group_stream);
	group_stream = fopen("/etc/group", "r");
	pthread_mutex_unlock(&account_lock);
}

/*
 * Implements the getgrent operation.
 */
struct group *
getgrent(
	void)
{
	char *line;
	size_t capacity;
	size_t length;
	struct group *r;
	int status;
	int error;
	int saved_errno;

	line = NULL;
	capacity = 0;
	r = NULL;
	saved_errno = 0;
	pthread_mutex_lock(&account_lock);

	/* Opens the group stream on first read. */
	if (!group_stream)
		group_stream = fopen("/etc/group", "r");

	/* Reads complete lines until one parses as a group entry. */
	while (group_stream) {
		status = account_read_line(group_stream, &line, &capacity, &length);
		if (status < 0) {
			saved_errno = errno;
			break;
		}
		if (status == 0)
			break;
		if (line[0] == '#' || line[0] == '\n')
			continue;

		/* Decodes the line into the thread's group buffer, growing on ERANGE. */
		error = account_buffer_ensure(&group_buffer);
		while (error == 0) {
			error = group_parse(line, &group_result, group_buffer.data,
					    group_buffer.capacity);
			if (error != ERANGE)
				break;
			error = account_buffer_grow(&group_buffer);
		}
		if (error == 0) {
			r = &group_result;
			break;
		}
		if (error != EINVAL) {
			saved_errno = error;
			break;
		}
	}
	pthread_mutex_unlock(&account_lock);
	free(line);

	/* Restores any read or allocation error for the caller. */
	if (saved_errno != 0)
		errno = saved_errno;

	/* Returns the next entry or NULL at end of file or on error. */
	return r;
}

/*
 * Implements the endgrent operation.
 */
void
endgrent(
	void)
{
	pthread_mutex_lock(&account_lock);

	/* Handles the group stream condition. */
	if (group_stream)
		fclose(group_stream);
	group_stream = NULL;
	pthread_mutex_unlock(&account_lock);
}

/*
 * Implements the initgroups operation.
 */
int
initgroups(
	const char *user,
	gid_t primary)
{
	int function_result;
	unsigned i;
	int duplicate;
	int matched;
	int status;
	int saved_errno;
	FILE *stream;
	char *line;
	size_t capacity;
	size_t length;
	char *field[4];
	char *member;
	char *comma;
	uint32_t gid;
	gid_t groups[ACCOUNT_GROUP_MAX];
	size_t count;

	count = 1;
	line = NULL;
	capacity = 0;

	/* Refuses a missing user name. */
	if (!user) {
		errno = EINVAL;
		return -1;
	}
	groups[0] = primary;
	stream = fopen("/etc/group", "r");

	/* Fails if the group database cannot be opened. */
	if (!stream)
		return -1;

	/* Scans every complete line of the group database for memberships. */
	for (;;) {
		status = account_read_line(stream, &line, &capacity, &length);
		if (status < 0) {
			saved_errno = errno;
			free(line);
			fclose(stream);
			errno = saved_errno;
			return -1;
		}
		if (status == 0)
			break;

		/* A comment line or an empty line names no group, as in getgrent. */
		if (line[0] == '#' || line[0] == '\n')
			continue;

		/* Skips malformed group lines. */
		if (split_fields(line, field, 4) != 4 || parse_id(field[2], &gid))
			continue;

		/* Checks whether user appears in the comma-separated member list. */
		matched = 0;
		member = field[3];
		if (*member != '\0') {
			for (;;) {
				comma = strchr(member, ',');
				if (comma != NULL)
					*comma = '\0';
				if (strcmp(member, user) == 0) {
					matched = 1;
					break;
				}
				if (comma == NULL)
					break;
				member = comma + 1;
			}
		}

		/* Skips groups that do not list this user. */
		if (!matched)
			continue;

		/* Avoids adding a group ID already present in the list. */
		duplicate = 0;
		for (i = 0; i < count; i++) {
			if (groups[i] == (gid_t)gid)
				duplicate = 1;
		}

		/* Appends a newly matched group ID. */
		if (!duplicate) {
			if (count == ACCOUNT_GROUP_MAX) {
				free(line);
				fclose(stream);
				errno = E2BIG;
				return -1;
			}
			groups[count++] = (gid_t)gid;
		}
	}
	free(line);
	fclose(stream);

	/* Installs the collected supplementary group list. */
	function_result = setgroups(count, groups);

	/* Returns the setgroups status. */
	return function_result;
}

/*
 * Implements the getspnam r operation.
 */
int
getspnam_r(
	const char *name,
	struct spwd *entry,
	char *buffer,
	size_t size,
	struct spwd **result)
{
	FILE *stream;
	char *line;
	char *field[9];
	size_t capacity;
	size_t length;
	int status;
	int error;

	line = NULL;
	capacity = 0;
	error = 0;

	/* Validates required output arguments. */
	if (!name || !entry || !buffer || !result)
		return EINVAL;
	*result = NULL;
	stream = fopen("/etc/shadow", "r");

	/* Fails if the shadow database cannot be opened. */
	if (!stream)
		return errno;

	/* Reads complete lines, matching the account name before copying to buffer. */
	for (;;) {
		status = account_read_line(stream, &line, &capacity, &length);
		if (status < 0) {
			error = errno;
			break;
		}
		if (status == 0)
			break;
		if (line[0] == '#' || line[0] == '\n')
			continue;
		if (split_fields(line, field, 9) != 9)
			continue;
		if (strcmp(field[0], name) != 0)
			continue;

		/* Copies only the matched record into the caller's buffer. */
		if (length + 1U > size) {
			error = ERANGE;
			break;
		}
		memcpy(buffer, line, length + 1U);
		entry->sp_namp = buffer + (size_t)(field[0] - line);
		entry->sp_pwdp = buffer + (size_t)(field[1] - line);
		entry->sp_lstchg = shadow_number(field[2], (unsigned long)-1L);
		entry->sp_min = shadow_number(field[3], (unsigned long)-1L);
		entry->sp_max = shadow_number(field[4], (unsigned long)-1L);
		entry->sp_warn = shadow_number(field[5], (unsigned long)-1L);
		entry->sp_inact = shadow_number(field[6], (unsigned long)-1L);
		entry->sp_expire = shadow_expire(field[7]);
		entry->sp_flag = (unsigned long)shadow_number(field[8], ~0UL);
		*result = entry;
		break;
	}
	free(line);
	fclose(stream);

	/* Returns 0 on completion or the error code. */
	return error;
}

/*
 * Implements the getspnam operation.
 */
struct spwd *
getspnam(
	const char *n)
{
	struct spwd *r;
	int e;

	r = NULL;

	/* Ensures the thread's shadow buffer is allocated and grows it on ERANGE. */
	e = account_buffer_ensure(&shadow_buffer);
	while (e == 0) {
		e = getspnam_r(n, &shadow_result, shadow_buffer.data,
			       shadow_buffer.capacity, &r);
		if (e != ERANGE)
			break;
		e = account_buffer_grow(&shadow_buffer);
	}

	/* Reports any lookup or allocation failure via errno. */
	if (e != 0) {
		errno = e;
		return NULL;
	}

	/* Returns the matching entry or NULL if not found. */
	return r;
}

/*
 * Implements the setspent operation.
 */
void
setspent(
	void)
{
	pthread_mutex_lock(&account_lock);

	/* Handles the shadow stream condition. */
	if (shadow_stream)
		fclose(shadow_stream);
	shadow_stream = fopen("/etc/shadow", "r");
	pthread_mutex_unlock(&account_lock);
}

/*
 * Implements the getspent operation.
 */
struct spwd *
getspent(
	void)
{
	char *line;
	size_t capacity;
	size_t length;
	struct spwd *r;
	int status;
	int error;
	int saved_errno;

	line = NULL;
	capacity = 0;
	r = NULL;
	saved_errno = 0;
	pthread_mutex_lock(&account_lock);

	/* Opens the shadow stream on first read. */
	if (!shadow_stream)
		shadow_stream = fopen("/etc/shadow", "r");

	/* Reads complete lines until one parses as a shadow entry. */
	while (shadow_stream) {
		status = account_read_line(shadow_stream, &line, &capacity, &length);
		if (status < 0) {
			saved_errno = errno;
			break;
		}
		if (status == 0)
			break;
		if (line[0] == '#' || line[0] == '\n')
			continue;

		/* Decodes the line into the thread's shadow buffer, growing on ERANGE. */
		error = account_buffer_ensure(&shadow_buffer);
		while (error == 0) {
			error = shadow_parse(line, &shadow_result, shadow_buffer.data,
					     shadow_buffer.capacity);
			if (error != ERANGE)
				break;
			error = account_buffer_grow(&shadow_buffer);
		}
		if (error == 0) {
			r = &shadow_result;
			break;
		}
		if (error != EINVAL) {
			saved_errno = error;
			break;
		}
	}
	pthread_mutex_unlock(&account_lock);
	free(line);

	/* Restores any read or allocation error for the caller. */
	if (saved_errno != 0)
		errno = saved_errno;

	/* Returns the next entry or NULL at end of file or on error. */
	return r;
}

/*
 * Implements the endspent operation.
 */
void
endspent(
	void)
{
	pthread_mutex_lock(&account_lock);

	/* Handles the shadow stream condition. */
	if (shadow_stream)
		fclose(shadow_stream);
	shadow_stream = NULL;
	pthread_mutex_unlock(&account_lock);
}

/*
 * Releases the calling thread's dynamic account lookup buffers.
 *
 * Called via a weak reference from pthread_exit() after all thread-local
 * object and key destructors have finished.
 */
void
__account_thread_exit(
	void)
{
	/* Releases each database buffer and resets it so later calls reallocate cleanly. */
	free(passwd_buffer.data);
	passwd_buffer.data = NULL;
	passwd_buffer.capacity = 0;

	free(group_buffer.data);
	group_buffer.data = NULL;
	group_buffer.capacity = 0;

	free(shadow_buffer.data);
	shadow_buffer.data = NULL;
	shadow_buffer.capacity = 0;
}

/* Allocates a larger decoding buffer, freeing the old block only after success. */
static int
account_buffer_grow(
	struct account_buffer *buf)
{
	size_t next_capacity;
	char *next;

	/* Starts at ACCOUNT_RESULT_MAX and doubles on each subsequent growth. */
	if (buf->capacity == 0) {
		next_capacity = ACCOUNT_RESULT_MAX;
	} else if (buf->capacity > SIZE_MAX / 2U) {
		return ENOMEM;
	} else {
		next_capacity = buf->capacity * 2U;
	}

	/* Allocates the new block before releasing the previous one. */
	next = (char *)malloc(next_capacity);
	if (next == NULL)
		return ENOMEM;

	free(buf->data);
	buf->data = next;
	buf->capacity = next_capacity;

	/* Reports successful growth. */
	return 0;
}

/* Ensures a decoding buffer has been allocated at least once. */
static int
account_buffer_ensure(
	struct account_buffer *buf)
{
	int error;

	/* Reuses an existing allocation when present. */
	if (buf->data != NULL)
		return 0;

	/* Allocates the initial buffer on first use. */
	error = account_buffer_grow(buf);
	if (error != 0)
		return error;

	/* Reports an available buffer. */
	return 0;
}

/* Reads the next complete line without embedded NUL bytes into a growable buffer. */
static int
account_read_line(
	FILE *stream,
	char **line_out,
	size_t *capacity_out,
	size_t *length_out)
{
	size_t length;
	size_t next_capacity;
	char *grown;
	int ch;
	int has_nul;
	int failed;

	/* Repeats if a line contains an embedded NUL byte so it is skipped completely. */
	for (;;) {
		length = 0;
		has_nul = 0;

		/* Reads bytes up to the terminating newline or end of file. */
		for (;;) {
			ch = fgetc(stream);
			if (ch == EOF) {
				failed = ferror(stream);
				if (failed != 0) {
					errno = EIO;
					return -1;
				}
				if (length == 0)
					return 0;
				break;
			}

			/* Marks lines containing an embedded NUL byte to discard them. */
			if (ch == '\0')
				has_nul = 1;

			/* Stores bytes for valid lines, growing the buffer as needed. */
			if (!has_nul) {
				if (length + 2U > *capacity_out) {
					if (*capacity_out == 0) {
						next_capacity = ACCOUNT_LINE_INITIAL;
					} else if (*capacity_out > SIZE_MAX / 2U) {
						errno = ENOMEM;
						return -1;
					} else {
						next_capacity = *capacity_out * 2U;
					}
					grown = (char *)realloc(*line_out, next_capacity);
					if (grown == NULL) {
						errno = ENOMEM;
						return -1;
					}
					*line_out = grown;
					*capacity_out = next_capacity;
				}
				(*line_out)[length] = (char)ch;
			}
			length++;

			/* Ends the line at a newline character. */
			if (ch == '\n')
				break;
		}

		/* Discards any line that contained an embedded NUL byte. */
		if (has_nul)
			continue;

		/* Terminates and returns the complete line. */
		(*line_out)[length] = '\0';
		*length_out = length;
		return 1;
	}
}

/* Supports the passwd lookup operation. */
static int
passwd_lookup(
	const char *name,
	uid_t uid,
	int by_name,
	struct passwd *entry,
	char *buffer,
	size_t size,
	struct passwd **result)
{
	FILE *stream;
	char *line;
	char *field[7];
	size_t capacity;
	size_t length;
	uint32_t parsed_uid;
	uint32_t parsed_gid;
	int status;
	int error;

	line = NULL;
	capacity = 0;
	error = 0;

	*result = NULL;
	stream = fopen("/etc/passwd", "r");

	/* Fails if the passwd database cannot be opened. */
	if (stream == NULL)
		return errno;

	/* Reads complete lines, matching the key before copying into buffer. */
	for (;;) {
		status = account_read_line(stream, &line, &capacity, &length);
		if (status < 0) {
			error = errno;
			break;
		}
		if (status == 0)
			break;
		if (line[0] == '#' || line[0] == '\n')
			continue;
		if (split_fields(line, field, 7) != 7 ||
		    parse_id(field[2], &parsed_uid) ||
		    parse_id(field[3], &parsed_gid))
			continue;

		/* Skips records that do not match the requested name or uid. */
		if (by_name) {
			if (strcmp(field[0], name) != 0)
				continue;
		} else {
			if ((uid_t)parsed_uid != uid)
				continue;
		}

		/* Copies only the matched record into the caller's buffer. */
		if (length + 1U > size) {
			error = ERANGE;
			break;
		}
		memcpy(buffer, line, length + 1U);
		entry->pw_name = buffer + (size_t)(field[0] - line);
		entry->pw_passwd = buffer + (size_t)(field[1] - line);
		entry->pw_uid = (uid_t)parsed_uid;
		entry->pw_gid = (gid_t)parsed_gid;
		entry->pw_gecos = buffer + (size_t)(field[4] - line);
		entry->pw_dir = buffer + (size_t)(field[5] - line);
		entry->pw_shell = buffer + (size_t)(field[6] - line);
		*result = entry;
		break;
	}
	free(line);
	fclose(stream);

	/* Returns 0 on completion or the error code. */
	return error;
}

/* Supports the passwd parse operation. */
static int
passwd_parse(
	const char *line,
	struct passwd *entry,
	char *buffer,
	size_t size)
{
	char *field[7];
	size_t length;
	uint32_t uid, gid;

	length = strlen(line) + 1U;

	/* Checks the current data length. */
	if (length > size)
		return ERANGE;
	memcpy(buffer, line, length);

	/* Handles a failed split fields operation. */
	if (split_fields(buffer, field, 7) != 7 || parse_id(field[2], &uid) ||
	    parse_id(field[3], &gid))

		/* Returns the computed result. */
		return EINVAL;
	entry->pw_name = field[0];
	entry->pw_passwd = field[1];
	entry->pw_uid = (uid_t)uid;
	entry->pw_gid = (gid_t)gid;
	entry->pw_gecos = field[4];
	entry->pw_dir = field[5];
	entry->pw_shell = field[6];

	/* Reports successful completion. */
	return 0;
}

/* Supports the split fields operation. */
static unsigned
split_fields(
	char *line,
	char **field,
	unsigned maximum)
{
	unsigned count;
	char *cursor;

	count = 0;
	cursor = line;

	/* Process each remaining element. */
	while (count < maximum) {
		field[count++] = cursor;
		cursor = strchr(cursor, ':');

		/* Handles the cursor availability. */
		if (cursor == NULL)
			break;
		*cursor++ = '\0';
	}

	/* Handles the cursor availability. */
	if (cursor != NULL)
		return 0;

	/* Checks the remaining item count. */
	if (count != 0) {
		/* Continue while the operation condition remains true. */
		cursor = field[count - 1];
		while (*cursor != '\0' && *cursor != '\r' && *cursor != '\n')
			cursor++;
		*cursor = '\0';
	}

	/* Returns the computed result. */
	return count;
}

/* Parses a decimal unsigned user or group ID, rejecting signs, blanks, and UINT32_MAX. */
static int
parse_id(
	const char *text,
	uint32_t *value)
{
	const char *cursor;
	uint32_t number;
	uint32_t digit;

	/* Refuses a missing or empty ID field. */
	if (text == NULL || *text == '\0')
		return EINVAL;

	/* Accepts ASCII decimal digits only and rejects overflow or UINT32_MAX. */
	number = 0;
	for (cursor = text; *cursor != '\0'; cursor++) {
		if (*cursor < '0' || *cursor > '9')
			return EINVAL;
		digit = (uint32_t)(*cursor - '0');
		if (number > (UINT32_MAX - 1U - digit) / 10U)
			return EINVAL;
		number = number * 10U + digit;
	}

	*value = number;

	/* Reports a valid ID. */
	return 0;
}

/* Supports the group lookup operation. */
static int
group_lookup(
	const char *name,
	gid_t gid,
	int by_name,
	struct group *entry,
	char *buffer,
	size_t size,
	struct group **result)
{
	FILE *stream;
	char *line;
	char *field[4];
	char *cursor;
	char **members;
	size_t capacity;
	size_t length;
	size_t strings;
	size_t misaligned;
	size_t aligned;
	size_t slots;
	unsigned index;
	uint32_t parsed_gid;
	int status;
	int error;

	line = NULL;
	capacity = 0;
	stream = fopen("/etc/group", "r");
	error = 0;
	*result = NULL;

	/* Fails if the group database cannot be opened. */
	if (stream == NULL)
		return errno;

	/* Reads complete lines, matching the key before copying into buffer. */
	for (;;) {
		status = account_read_line(stream, &line, &capacity, &length);
		if (status < 0) {
			error = errno;
			break;
		}
		if (status == 0)
			break;
		if (line[0] == '#' || line[0] == '\n')
			continue;
		if (split_fields(line, field, 4) != 4 ||
		    parse_id(field[2], &parsed_gid))
			continue;

		/* Skips records that do not match the requested name or gid. */
		if (by_name) {
			if (strcmp(field[0], name) != 0)
				continue;
		} else {
			if ((gid_t)parsed_gid != gid)
				continue;
		}

		/* Counts member pointers needed after the copied string bytes. */
		slots = 1U;
		for (cursor = field[3]; *cursor != '\0'; cursor++) {
			if (*cursor == ',')
				slots++;
		}
		if (field[3][0] == '\0')
			slots = 0;

		/* Computes the aligned offset of the member pointer array in buffer. */
		strings = length + 1U;
		misaligned = (size_t)(((uintptr_t)buffer + strings) & (sizeof(char *) - 1U));
		aligned = strings;
		if (misaligned != 0U)
			aligned += sizeof(char *) - misaligned;

		/* Refuses a caller buffer too small for the matched record. */
		if (strings > size || aligned > size ||
		    (slots + 1U) > (size - aligned) / sizeof(char *)) {
			error = ERANGE;
			break;
		}

		/* Copies the matched record and splits its member list inside buffer. */
		memcpy(buffer, line, strings);
		members = (char **)(void *)(buffer + aligned);
		if (slots != 0) {
			index = 0;
			cursor = buffer + (size_t)(field[3] - line);
			while (1) {
				members[index++] = cursor;
				cursor = strchr(cursor, ',');
				if (cursor == NULL)
					break;
				*cursor++ = '\0';
			}
			members[index] = NULL;
		} else {
			members[0] = NULL;
		}
		entry->gr_name = buffer + (size_t)(field[0] - line);
		entry->gr_passwd = buffer + (size_t)(field[1] - line);
		entry->gr_gid = (gid_t)parsed_gid;
		entry->gr_mem = members;
		*result = entry;
		break;
	}
	free(line);
	fclose(stream);

	/* Returns 0 on completion or the error code. */
	return error;
}

/* Supports the group parse operation. */
static int
group_parse(
	const char *line,
	struct group *entry,
	char *buffer,
	size_t size)
{
	unsigned index;
	char *field[4], *cursor;
	char **members;
	size_t length, strings, misaligned, aligned, slots;
	uint32_t gid;

	length = strlen(line) + 1U;
	slots = 1U;

	/* Checks the current data length. */
	if (length > size)
		return ERANGE;
	memcpy(buffer, line, length);

	/* Handles a failed split fields operation. */
	if (split_fields(buffer, field, 4) != 4 || parse_id(field[2], &gid))
		return EINVAL;

	/* Process each element required by the operation. */
	for (cursor = field[3]; *cursor != '\0'; cursor++) {
		/* Checks the current cursor position. */
		if (*cursor == ',')
			slots++;
	}

	/* Handles the field condition. */
	if (field[3][0] == '\0')
		slots = 0;

	/* The member pointers follow the line at the next address that suits a pointer; the caller's buffer may start at any. */
	strings = length;
	misaligned = (size_t)(((uintptr_t)buffer + strings) & (sizeof(char *) - 1U));
	aligned = strings;
	if (misaligned != 0U)
		aligned += sizeof(char *) - misaligned;

	/* Handles the aligned condition. */
	if (aligned > size || (slots + 1U) > (size - aligned) / sizeof(char *))
		return ERANGE;
	members = (char **)(void *)(buffer + aligned);

	/* Handles the slots condition. */
	if (slots != 0) {
		/* Continue until the operation reaches a terminal state. */
		index = 0;
		cursor = field[3];
		while (1) {
			members[index++] = cursor;
			cursor = strchr(cursor, ',');

			/* Handles the cursor availability. */
			if (cursor == NULL)
				break;
			*cursor++ = '\0';
		}
		members[index] = NULL;
	} else {
		members[0] = NULL;
	}
	entry->gr_name = field[0];
	entry->gr_passwd = field[1];
	entry->gr_gid = (gid_t)gid;
	entry->gr_mem = members;

	/* Reports successful completion. */
	return 0;
}

/* Supports the shadow parse operation. */
static int
shadow_parse(
	const char *line,
	struct spwd *entry,
	char *buffer,
	size_t size)
{
	char *field[9];
	size_t length;

	length = strlen(line) + 1U;

	/* Checks the current data length. */
	if (length > size)
		return ERANGE;
	memcpy(buffer, line, length);

	/* Handles a failed split fields operation. */
	if (split_fields(buffer, field, 9) != 9)
		return EINVAL;
	entry->sp_namp = field[0];
	entry->sp_pwdp = field[1];
	entry->sp_lstchg = shadow_number(field[2], (unsigned long)-1L);
	entry->sp_min = shadow_number(field[3], (unsigned long)-1L);
	entry->sp_max = shadow_number(field[4], (unsigned long)-1L);
	entry->sp_warn = shadow_number(field[5], (unsigned long)-1L);
	entry->sp_inact = shadow_number(field[6], (unsigned long)-1L);
	entry->sp_expire = shadow_expire(field[7]);
	entry->sp_flag = (unsigned long)shadow_number(field[8], ~0UL);

	/* Reports successful completion. */
	return 0;
}

/* Supports the shadow number operation. */
static long
shadow_number(
	const char *s,
	unsigned long empty)
{
	char *end;
	long value;

	/* Checks the current string state. */
	if (!s || !*s)
		return (long)empty;
	errno = 0;
	value = strtol(s, &end, 10);

	/* Returns the computed result. */
	return errno || *end ? -1L : value;
}

/*
 * Reads the day an account expires: -1 for an empty field, else the
 * number.  A field that is not a decimal number (a date such as 2026-12-25,
 * a number with a blank after it) was meant to end the account, so it reads
 * as day 1, a day long past, and never as "no expiry".  The line is kept
 * rather than skipped: a skipped line would make the account look like one
 * without a shadow entry, or let a later line of the same name answer.  A
 * number too large for a long is a day that never comes (or, below zero, no
 * expiry), which is what strtol() makes of it.
 */
static long
shadow_expire(
	const char *text)
{
	const char *digits;
	size_t count;
	long day;

	/* No expiry. */
	if (text[0] == '\0')
		return -1L;

	/* Digits to the end, after at most one minus sign. */
	digits = text;
	if (digits[0] == '-')
		digits++;
	count = strspn(digits, "0123456789");
	if (count == 0U || digits[count] != '\0')
		return 1L;

	/* Succeeded: the day. */
	day = strtol(text, NULL, 10);
	return day;
}

void __account_fork_lock(void);
void __account_fork_unlock(void);

/*
 * Acquires the account database cursor mutex before fork().
 */
void
__account_fork_lock(
	void)
{
	/* Holds account_lock across fork() before environment_lock and heap_lock. */
	(void)pthread_mutex_lock(&account_lock);
}

/*
 * Releases the account database cursor mutex after fork().
 */
void
__account_fork_unlock(
	void)
{
	/* Gives account_lock back in both parent and child. */
	(void)pthread_mutex_unlock(&account_lock);
}
