/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Persists and restores networkd's runtime Wi-Fi policy intent (wifi-state.h).
 */

#include "userland/base/networkd/wifi-state.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utmpx.h>

/* Maximum valid numeric UID accepted by the state parser (excludes (uid_t)-1). */
#define WIFI_STATE_UID_MAX		0xfffffffeUL

/* Maximum path length for the temporary file beside the state file. */
#define WIFI_STATE_PATH_MAX		512U

/* Maximum login name buffer size copied from a utmpx record. */
#define WIFI_STATE_UTMP_FIELD_MAX	128U

static int parse_uid_token(const char *token, size_t length, uid_t *result);
static int parse_state_line(const char *line, size_t length, struct networkd_wifi_state *state, int *seen_enabled, int *seen_owner, int *seen_paused);
static int session_list_contains(const uid_t *sessions, size_t count, uid_t uid);
static int ensure_state_directory(const char *directory);
static int open_temp_file(const char *temp_path);
static int write_all_bytes(int descriptor, const char *buffer, size_t length);
static size_t bounded_copy_field(char *destination, size_t capacity, const char *source, size_t source_size);

/*
 * Initializes a runtime Wi-Fi state record to disabled with no sessions.
 */
void
networkd_wifi_state_init(
	struct networkd_wifi_state *state)
{
	/* Clears every field when a valid record is given. */
	if (state == NULL)
		return;
	memset(state, 0, sizeof(*state));
}

/*
 * Tells whether the policy is one the person left on and unconnected.
 *
 * During system sleep, the live policy is temporarily disconnected for sleep
 * rather than by the user, so the pre-sleep recorded state decides.  While a
 * wake resume back to automatic search is still pending, the policy is not
 * paused.  While a retirement is in flight, its destination state decides.
 */
int
networkd_wifi_state_is_paused(
	enum networkd_managed_wlan_state state,
	enum networkd_managed_wlan_state retire_target,
	int asleep,
	enum networkd_managed_wlan_state recorded,
	int search_due)
{
	/* While asleep, the recorded pre-sleep state holds the user's intent. */
	if (asleep) {
		if (recorded == NETWORKD_WLAN_MANUAL_DISCONNECTED)
			return 1;
		return 0;
	}

	/* A pending resume to automatic search means automatic joining is active. */
	if (search_due)
		return 0;

	/* A retirement in flight follows the idle state it is transitioning into. */
	if (state == NETWORKD_WLAN_RETIRING) {
		if (retire_target == NETWORKD_WLAN_MANUAL_DISCONNECTED)
			return 1;
		return 0;
	}

	/* Otherwise only an explicit manual-disconnect state is paused. */
	if (state == NETWORKD_WLAN_MANUAL_DISCONNECTED)
		return 1;

	/* Succeeded: automatic joining is not paused. */
	return 0;
}

/*
 * Formats a runtime Wi-Fi state record into newline-terminated text lines.
 */
int
networkd_wifi_state_format(
	const struct networkd_wifi_state *state,
	char *buffer,
	size_t capacity,
	size_t *length)
{
	size_t used;
	size_t index;
	int written;

	/* Rejects invalid pointers, flags, or session counts. */
	if (state == NULL || buffer == NULL || length == NULL) {
		errno = EINVAL;
		return -1;
	}
	if (state->enabled != 0 && state->enabled != 1) {
		errno = EINVAL;
		return -1;
	}
	if (state->paused != 0 && state->paused != 1) {
		errno = EINVAL;
		return -1;
	}
	if (state->session_count > NETWORKD_WIFI_STATE_SESSION_MAX) {
		errno = EINVAL;
		return -1;
	}

	/* Formats the enabled and owner lines. */
	used = 0U;
	written = snprintf(buffer,
			   capacity,
			   "enabled %d\nowner %lu\n",
			   state->enabled,
			   (unsigned long)state->owner_uid);
	if (written < 0 || (size_t)written >= capacity) {
		errno = EOVERFLOW;
		return -1;
	}
	used = (size_t)written;

	/* Emits the paused line only when automatic joining is paused. */
	if (state->paused != 0) {
		written = snprintf(buffer + used,
				   capacity - used,
				   "paused 1\n");
		if (written < 0 || (size_t)written >= capacity - used) {
			errno = EOVERFLOW;
			return -1;
		}
		used += (size_t)written;
	}

	/* Appends each distinct open session UID in oldest-first order. */
	for (index = 0U; index < state->session_count; index++) {
		written = snprintf(buffer + used,
				   capacity - used,
				   "session %lu\n",
				   (unsigned long)state->sessions[index]);
		if (written < 0 || (size_t)written >= capacity - used) {
			errno = EOVERFLOW;
			return -1;
		}
		used += (size_t)written;
	}

	/* Succeeded: reports the formatted byte length. */
	*length = used;
	return 0;
}

/*
 * Parses runtime Wi-Fi state text strictly into a state structure.
 */
int
networkd_wifi_state_parse(
	const char *text,
	size_t length,
	struct networkd_wifi_state *state)
{
	struct networkd_wifi_state parsed;
	size_t offset;
	size_t line_start;
	size_t line_length;
	int seen_enabled;
	int seen_owner;
	int seen_paused;
	int line_ok;

	/* Rejects missing arguments or oversized inputs. */
	if (text == NULL || state == NULL) {
		errno = EINVAL;
		return -1;
	}
	networkd_wifi_state_init(state);
	if (length == 0U || length > NETWORKD_WIFI_STATE_FILE_MAX) {
		errno = EINVAL;
		return -1;
	}

	/* Parses every line and refuses embedded NUL bytes. */
	networkd_wifi_state_init(&parsed);
	seen_enabled = 0;
	seen_owner = 0;
	seen_paused = 0;
	offset = 0U;
	while (offset < length) {
		/* Rejects embedded NUL bytes inside the file. */
		if (text[offset] == '\0') {
			errno = EINVAL;
			return -1;
		}

		/* Finds the end of the current line. */
		line_start = offset;
		while (offset < length && text[offset] != '\n') {
			if (text[offset] == '\0') {
				errno = EINVAL;
				return -1;
			}
			offset++;
		}
		line_length = offset - line_start;

		/* Requires every line to end with a newline. */
		if (offset >= length || text[offset] != '\n') {
			errno = EINVAL;
			return -1;
		}
		offset++;

		/* Validates and applies the line. */
		line_ok = parse_state_line(text + line_start,
					   line_length,
					   &parsed,
					   &seen_enabled,
					   &seen_owner,
					   &seen_paused);
		if (line_ok != 0) {
			errno = EINVAL;
			return -1;
		}
	}

	/* Requires an enabled line, and an owner line whenever enabled is set. */
	if (!seen_enabled) {
		errno = EINVAL;
		return -1;
	}
	if (parsed.enabled != 0 && !seen_owner) {
		errno = EINVAL;
		return -1;
	}

	/* Succeeded: publishes the validated state. */
	*state = parsed;
	return 0;
}

/*
 * Writes a runtime Wi-Fi state file atomically inside directory with mode 0600.
 */
int
networkd_wifi_state_write_file(
	const char *directory,
	const char *path,
	const struct networkd_wifi_state *state)
{
	char payload[NETWORKD_WIFI_STATE_FILE_MAX];
	char temp_path[WIFI_STATE_PATH_MAX];
	size_t payload_length;
	int dir_ok;
	int formatted;
	int path_len;
	int descriptor;
	int wrote;
	int chmod_ok;
	int chown_ok;
	int closed;
	int renamed;
	int saved;

	/* Rejects missing paths or state. */
	if (directory == NULL || path == NULL || state == NULL) {
		errno = EINVAL;
		return -1;
	}

	/* Formats the record before touching the file system. */
	formatted = networkd_wifi_state_format(state,
					       payload,
					       sizeof(payload),
					       &payload_length);
	if (formatted != 0)
		return -1;

	/* Builds the temporary sibling pathname for atomic replacement. */
	path_len = snprintf(temp_path,
			    sizeof(temp_path),
			    "%s.tmp.%ld",
			    path,
			    (long)getpid());
	if (path_len < 0 || (size_t)path_len >= sizeof(temp_path)) {
		errno = ENAMETOOLONG;
		return -1;
	}

	/* Ensures the runtime directory exists and belongs exclusively to this UID. */
	dir_ok = ensure_state_directory(directory);
	if (dir_ok != 0)
		return -1;

	/* Creates the temporary file without following symlinks. */
	descriptor = open_temp_file(temp_path);
	if (descriptor < 0)
		return -1;

	/* Writes the entire record into the temporary file. */
	wrote = write_all_bytes(descriptor, payload, payload_length);
	if (wrote != 0) {
		saved = errno;
		(void)close(descriptor);
		(void)unlink(temp_path);
		errno = saved;
		return -1;
	}

	/* Enforces mode 0600 regardless of process umask. */
	chmod_ok = fchmod(descriptor, 0600);
	if (chmod_ok != 0) {
		saved = errno;
		(void)close(descriptor);
		(void)unlink(temp_path);
		errno = saved;
		return -1;
	}

	/* Sets root:wheel ownership when running as the superuser. */
	if (geteuid() == (uid_t)0) {
		chown_ok = fchown(descriptor, (uid_t)0, (gid_t)0);
		if (chown_ok != 0) {
			saved = errno;
			(void)close(descriptor);
			(void)unlink(temp_path);
			errno = saved;
			return -1;
		}
	}

	/* Closes the temporary file before publishing it. */
	closed = close(descriptor);
	if (closed != 0) {
		saved = errno;
		(void)unlink(temp_path);
		errno = saved;
		return -1;
	}

	/* Replaces the target path atomically. */
	renamed = rename(temp_path, path);
	if (renamed != 0) {
		saved = errno;
		(void)unlink(temp_path);
		errno = saved;
		return -1;
	}

	/* Succeeded: the runtime state is published atomically. */
	return 0;
}

/*
 * Reads and validates a runtime Wi-Fi state file without following symlinks.
 */
int
networkd_wifi_state_read_file(
	const char *path,
	struct networkd_wifi_state *state)
{
	char buffer[NETWORKD_WIFI_STATE_FILE_MAX + 1U];
	struct stat file_stat;
	size_t used;
	ssize_t count;
	int descriptor;
	int stat_ok;
	int parsed;
	int saved;

	/* Rejects missing arguments. */
	if (path == NULL || state == NULL) {
		errno = EINVAL;
		return -1;
	}
	networkd_wifi_state_init(state);

	/* Opens the regular file without following a symbolic link. */
	descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0)
		return -1;

	/* Verifies that the file is regular, owner-private, and bounded in size. */
	stat_ok = fstat(descriptor, &file_stat);
	if (stat_ok != 0) {
		saved = errno;
		(void)close(descriptor);
		errno = saved;
		return -1;
	}
	if (!S_ISREG(file_stat.st_mode)) {
		(void)close(descriptor);
		errno = EINVAL;
		return -1;
	}
	if (file_stat.st_uid != geteuid() ||
	    (file_stat.st_mode & 0077U) != 0U) {
		(void)close(descriptor);
		errno = EPERM;
		return -1;
	}
	if (file_stat.st_size < 0 ||
	    file_stat.st_size > (off_t)NETWORKD_WIFI_STATE_FILE_MAX) {
		(void)close(descriptor);
		errno = EINVAL;
		return -1;
	}

	/* Reads the full file up to one byte past the limit to detect growth. */
	used = 0U;
	while (used < sizeof(buffer)) {
		count = read(descriptor, buffer + used, sizeof(buffer) - used);
		if (count < 0) {
			if (errno == EINTR)
				continue;
			saved = errno;
			(void)close(descriptor);
			errno = saved;
			return -1;
		}
		if (count == 0)
			break;
		used += (size_t)count;
	}
	(void)close(descriptor);

	/* Refuses a file that grew past the allowed size. */
	if (used > NETWORKD_WIFI_STATE_FILE_MAX) {
		errno = EINVAL;
		return -1;
	}

	/* Parses the file bytes strictly. */
	parsed = networkd_wifi_state_parse(buffer, used, state);
	if (parsed != 0)
		return -1;

	/* Succeeded: state holds the validated runtime record. */
	return 0;
}

/*
 * Tests whether one utmpx entry is an active seat0 USER_PROCESS for target_uid.
 */
int
networkd_wifi_state_utmpx_matches(
	short ut_type,
	const char *ut_line,
	size_t ut_line_size,
	const char *ut_user,
	size_t ut_user_size,
	uid_t target_uid,
	networkd_wifi_state_uid_lookup_fn lookup,
	void *context)
{
	char line_copy[WIFI_STATE_UTMP_FIELD_MAX];
	char user_copy[WIFI_STATE_UTMP_FIELD_MAX];
	size_t line_length;
	size_t user_length;
	uid_t resolved_uid;
	int found;

	/* Accepts only active USER_PROCESS records with valid fields and resolver. */
	if (ut_type != USER_PROCESS)
		return 0;
	if (ut_line == NULL || ut_user == NULL || lookup == NULL)
		return 0;

	/* Copies ut_line into a NUL-terminated buffer and checks for seat0. */
	line_length = bounded_copy_field(line_copy,
					 sizeof(line_copy),
					 ut_line,
					 ut_line_size);
	if (line_length == 0U)
		return 0;
	if (strcmp(line_copy, NETWORKD_WIFI_STATE_SEAT_LINE) != 0)
		return 0;

	/* Copies ut_user into a NUL-terminated buffer and resolves it to a UID. */
	user_length = bounded_copy_field(user_copy,
					 sizeof(user_copy),
					 ut_user,
					 ut_user_size);
	if (user_length == 0U)
		return 0;
	resolved_uid = (uid_t)0;
	found = lookup(user_copy, &resolved_uid, context);
	if (!found)
		return 0;

	/* Matches only when the resolved UID equals the requested session UID. */
	if (resolved_uid != target_uid)
		return 0;

	/* Succeeded: this utmpx entry confirms the active seat0 session. */
	return 1;
}

/*
 * Evaluates a runtime Wi-Fi state file, /var/db/wifi-off, and active sessions.
 */
int
networkd_wifi_state_plan_restore(
	const char *state_path,
	const char *wifi_off_path,
	networkd_wifi_state_session_active_fn session_active,
	void *session_context,
	struct networkd_wifi_restore_plan *plan)
{
	struct networkd_wifi_state state;
	size_t index;
	int loaded;
	int active;
	int owner_left;
	int off_present;

	/* Rejects missing paths or plan output. */
	if (state_path == NULL || plan == NULL) {
		errno = EINVAL;
		return -1;
	}
	memset(plan, 0, sizeof(*plan));

	/* Loads and validates the runtime state file. */
	loaded = networkd_wifi_state_read_file(state_path, &state);
	if (loaded != 0)
		return -1;

	/* Keeps only recorded sessions that still match an active seat0 session. */
	owner_left = 0;
	for (index = 0U; index < state.session_count; index++) {
		active = 0;
		if (session_active != NULL)
			active = session_active(state.sessions[index], session_context);
		if (active != 0) {
			plan->sessions[plan->session_count] = state.sessions[index];
			plan->session_count++;
		} else if (state.sessions[index] == state.owner_uid &&
			   state.owner_uid != (uid_t)0) {
			owner_left = 1;
		}
	}

	/* Restores enabled Wi-Fi only when enabled is 1 and /var/db/wifi-off is absent. */
	if (state.enabled != 0) {
		off_present = 0;
		if (wifi_off_path != NULL) {
			if (access(wifi_off_path, F_OK) == 0) {
				off_present = 1;
			} else if (errno != ENOENT) {
				off_present = 1;
			}
		}
		if (!off_present) {
			plan->restore_enable = 1;
			if (owner_left) {
				plan->owner_uid = (uid_t)0;
				plan->paused = 0;
			} else {
				plan->owner_uid = state.owner_uid;
				plan->paused = state.paused;
			}
		}
	}

	/* Succeeded: plan holds the validated restoration actions. */
	return 0;
}

/* Parses an unsigned decimal UID token without signs, spaces, or overflow. */
static int
parse_uid_token(
	const char *token,
	size_t length,
	uid_t *result)
{
	unsigned long value;
	unsigned long digit;
	size_t index;

	/* Rejects an empty token. */
	if (token == NULL || length == 0U || result == NULL)
		return -1;

	/* Accumulates decimal digits while guarding against overflow. */
	value = 0UL;
	for (index = 0U; index < length; index++) {
		if (token[index] < '0' || token[index] > '9')
			return -1;
		digit = (unsigned long)(token[index] - '0');
		if (value > (WIFI_STATE_UID_MAX - digit) / 10UL)
			return -1;
		value = value * 10UL + digit;
	}

	/* Succeeded: reports the parsed UID. */
	*result = (uid_t)value;
	return 0;
}

/* Parses and validates one line of the runtime Wi-Fi state file. */
static int
parse_state_line(
	const char *line,
	size_t length,
	struct networkd_wifi_state *state,
	int *seen_enabled,
	int *seen_owner,
	int *seen_paused)
{
	uid_t uid;
	int parsed;
	int duplicate;

	/* Parses "enabled 0" or "enabled 1", accepted at most once. */
	if (length == 9U && memcmp(line, "enabled ", 8U) == 0) {
		if (*seen_enabled)
			return -1;
		if (line[8] == '0') {
			state->enabled = 0;
		} else if (line[8] == '1') {
			state->enabled = 1;
		} else {
			return -1;
		}
		*seen_enabled = 1;
		return 0;
	}

	/* Parses "owner <uid>", accepted at most once. */
	if (length > 6U && memcmp(line, "owner ", 6U) == 0) {
		if (*seen_owner)
			return -1;
		parsed = parse_uid_token(line + 6U, length - 6U, &uid);
		if (parsed != 0)
			return -1;
		state->owner_uid = uid;
		*seen_owner = 1;
		return 0;
	}

	/* Parses "paused 0" or "paused 1", accepted at most once. */
	if (length == 8U && memcmp(line, "paused ", 7U) == 0) {
		if (*seen_paused)
			return -1;
		if (line[7] == '0') {
			state->paused = 0;
		} else if (line[7] == '1') {
			state->paused = 1;
		} else {
			return -1;
		}
		*seen_paused = 1;
		return 0;
	}

	/* Parses "session <uid>", bounded and without duplicates. */
	if (length > 8U && memcmp(line, "session ", 8U) == 0) {
		if (state->session_count >= NETWORKD_WIFI_STATE_SESSION_MAX)
			return -1;
		parsed = parse_uid_token(line + 8U, length - 8U, &uid);
		if (parsed != 0)
			return -1;
		duplicate = session_list_contains(state->sessions,
						  state->session_count,
						  uid);
		if (duplicate != 0)
			return -1;
		state->sessions[state->session_count] = uid;
		state->session_count++;
		return 0;
	}

	/* Refuses any unknown or malformed line. */
	return -1;
}

/* Reports whether uid already appears in sessions[0..count - 1]. */
static int
session_list_contains(
	const uid_t *sessions,
	size_t count,
	uid_t uid)
{
	size_t index;

	/* Scans recorded sessions for a duplicate UID. */
	for (index = 0U; index < count; index++) {
		if (sessions[index] == uid)
			return 1;
	}

	/* Not present in the list. */
	return 0;
}

/* Creates the runtime directory if needed and verifies its type, owner, and mode. */
static int
ensure_state_directory(
	const char *directory)
{
	struct stat dir_stat;
	int made;
	int stat_ok;

	/* Creates the directory with owner-only permissions when absent. */
	made = mkdir(directory, 0700);
	if (made != 0 && errno != EEXIST)
		return -1;

	/* Verifies that the path is a real directory owned privately by this UID. */
	stat_ok = lstat(directory, &dir_stat);
	if (stat_ok != 0)
		return -1;
	if (!S_ISDIR(dir_stat.st_mode)) {
		errno = ENOTDIR;
		return -1;
	}
	if (dir_stat.st_uid != geteuid() ||
	    (dir_stat.st_mode & 0077U) != 0U) {
		errno = EPERM;
		return -1;
	}

	/* Succeeded: the directory is safe for atomic file creation. */
	return 0;
}

/* Opens a fresh temporary file with O_EXCL and O_NOFOLLOW, removing a stale one once. */
static int
open_temp_file(
	const char *temp_path)
{
	int descriptor;
	int removed;

	/* Creates the temporary file exclusively so no symlink is followed. */
	descriptor = open(temp_path,
			  O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
			  0600);
	if (descriptor >= 0)
		return descriptor;

	/* Retries once after clearing a leftover temp file from an earlier run. */
	if (errno != EEXIST)
		return -1;
	removed = unlink(temp_path);
	if (removed != 0 && errno != ENOENT)
		return -1;
	descriptor = open(temp_path,
			  O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
			  0600);
	if (descriptor < 0)
		return -1;

	/* Succeeded: returns the fresh temporary file descriptor. */
	return descriptor;
}

/* Writes every byte of buffer to descriptor, retrying interrupted writes. */
static int
write_all_bytes(
	int descriptor,
	const char *buffer,
	size_t length)
{
	size_t offset;
	ssize_t written;

	/* Writes until the full buffer has been transferred. */
	offset = 0U;
	while (offset < length) {
		written = write(descriptor, buffer + offset, length - offset);
		if (written < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (written == 0) {
			errno = EIO;
			return -1;
		}
		offset += (size_t)written;
	}

	/* Succeeded: all bytes were written. */
	return 0;
}

/* Copies a fixed-width utmpx string field into a NUL-terminated buffer. */
static size_t
bounded_copy_field(
	char *destination,
	size_t capacity,
	const char *source,
	size_t source_size)
{
	size_t limit;
	size_t length;

	/* Bounds the copy to fit a trailing NUL inside destination. */
	if (capacity == 0U)
		return 0U;
	limit = source_size;
	if (limit >= capacity)
		limit = capacity - 1U;

	/* Copies bytes up to the first NUL or the bounded width. */
	length = 0U;
	while (length < limit && source[length] != '\0') {
		destination[length] = source[length];
		length++;
	}
	destination[length] = '\0';

	/* Reports the copied string length. */
	return length;
}
