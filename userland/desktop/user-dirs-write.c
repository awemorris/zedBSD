/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The writing of the desktop folder's lines in the user's directories' file
 * (user-dirs-write.h says what the three lines mean).
 *
 * A change takes the lock, reads the whole file, replaces or removes only
 * the lines of the three keys, and renames a new file over the old one when
 * the text differs.  A link is followed, so that the link stays and its
 * target is written.  A file larger than the limit is left as it is.
 */

#include "userland/desktop/user-dirs-write.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

/* The largest file read and written; a larger one is not touched. */
#define WRITE_LIMIT	(64U * 1024U)

/* The keys of the lines a change writes, in the order they are added. */
enum write_key {
	WRITE_FOLDER,
	WRITE_ACCOUNT,
	WRITE_LOCAL,
	WRITE_KEYS
};

/* What a change does with a key's lines: nothing, one line with a new text, or no line. */
enum write_act {
	WRITE_KEEP,
	WRITE_SET,
	WRITE_REMOVE
};

/* The change asked for. */
enum write_kind {
	WRITE_ON,
	WRITE_MOVE,
	WRITE_OFF
};

/*
 * What the three keys' lines of a text say, the last line of each counting:
 * whether an account's line is there and its account (empty when the value
 * is none), and for the desktop's folder and this computer's the folder and
 * the characters between the quotes (empty when no line names a folder).
 */
struct write_lines {
	int account_line;
	char account[USER_DIRS_ACCOUNT];
	char folder[USER_DIRS_ROOM];
	char folder_raw[USER_DIRS_ROOM];
	char local[USER_DIRS_ROOM];
	char local_raw[USER_DIRS_ROOM];
};

/* The start of each key's line, by enum write_key. */
static const char *const write_names[WRITE_KEYS] = {
	"XDG_DESKTOP_DIR=",
	"KEILAND_DESKTOP_ACCOUNT=",
	"KEILAND_DESKTOP_LOCAL="
};

static int write_change(const char *home, enum write_kind kind, const char *account, const char *raw);
static int write_apply(const char *home, const char *path, enum write_kind kind, const char *account, const char *raw);
static int write_config(const char *home, char *config, size_t size);
static int write_lock(const char *config, int *lock);
static int write_target(const char *path, char *target, size_t size);
static int write_load(const char *path, char **text, size_t *length, mode_t *mode);
static int write_replace(const char *path, const char *text, size_t length, mode_t mode);
static int write_key_of(const char *line, size_t length);
static size_t write_line_end(const char *text, size_t length, size_t at);
static int write_quoted(const char *line, size_t length, size_t *start, size_t *end);
static void write_scan(const char *home, const char *text, size_t length, struct write_lines *lines);
static void write_scan_folder(const char *home, const char *raw, char *folder, char *kept);
static int write_account_valid(const char *account);
static int write_folder_raw(const char *home, const char *folder, char *raw, size_t size);
static int write_render(const char *text, size_t length, const enum write_act *acts, char values[WRITE_KEYS][USER_DIRS_ROOM], char *out, size_t *out_length);
static size_t write_replaced(const char *line, size_t length, const char *value, char *out);
static size_t write_added(const enum write_act *acts, const size_t *last, char values[WRITE_KEYS][USER_DIRS_ROOM], char *out, size_t used);

/*
 * Reads what the file says of the desktop's folder: on with the account,
 * its folder and this computer's, or off with the folder user_dirs_desktop
 * gives, also without a file or with one that names no account.
 */
int
user_dirs_cloud_read(
	const char *home,
	struct user_dirs_cloud *cloud)
{
	struct write_lines lines;
	char config[USER_DIRS_ROOM];
	char path[USER_DIRS_ROOM];
	char *text;
	size_t length;
	mode_t mode;
	int written;
	int error;

	/* Off until the lines say otherwise, with the folder the desktop has either way. */
	memset(cloud, 0, sizeof(*cloud));
	error = user_dirs_desktop(home, cloud->folder, sizeof(cloud->folder));
	if (error != 0)
		return error;
	memcpy(cloud->local, cloud->folder, sizeof(cloud->local));

	/* The file; one that cannot be read is no account's. */
	error = write_config(home, config, sizeof(config));
	if (error != 0)
		return 0;
	written = snprintf(path, sizeof(path), "%s/user-dirs.dirs", config);
	if (written < 0 || (size_t)written >= sizeof(path))
		return 0;
	error = write_load(path, &text, &length, &mode);
	if (error != 0)
		return 0;

	/* What its lines say. */
	write_scan(home, text, length, &lines);
	free(text);

	/* On only with an account and a line that names its folder. */
	if (lines.account_line == 0)
		return 0;
	if (lines.account[0] == '\0' || lines.folder[0] == '\0')
		return 0;
	cloud->on = 1;
	memcpy(cloud->account, lines.account, sizeof(cloud->account));
	memcpy(cloud->folder, lines.folder, sizeof(cloud->folder));

	/* This computer's folder, the usual one when its line names none. */
	memcpy(cloud->local, lines.local, sizeof(cloud->local));
	if (cloud->local[0] == '\0') {
		error = user_dirs_desktop_home(home, cloud->local, sizeof(cloud->local));
		if (error != 0)
			return error;
	}

	/* Succeeded: the account's folder and this computer's are told. */
	return 0;
}

/*
 * Makes the desktop's folder an account's.  This computer's folder is kept
 * from the first time, so that a second account does not take the first's
 * folder for it.
 */
int
user_dirs_cloud_on(
	const char *home,
	const char *account,
	const char *folder)
{
	char raw[USER_DIRS_ROOM];
	int valid;
	int error;

	/* Only an account's id and a folder the file can name. */
	valid = write_account_valid(account);
	if (valid == 0)
		return EINVAL;
	error = write_folder_raw(home, folder, raw, sizeof(raw));
	if (error != 0)
		return error;

	/* Writes the three lines. */
	error = write_change(home, WRITE_ON, account, raw);
	if (error != 0)
		return error;

	/* Succeeded: the desktop's folder is the account's. */
	return 0;
}

/*
 * Moves the folder of the account that is on; ENOENT when that account is
 * not on.
 */
int
user_dirs_cloud_move(
	const char *home,
	const char *account,
	const char *folder)
{
	char raw[USER_DIRS_ROOM];
	int valid;
	int error;

	/* Only an account's id and a folder the file can name. */
	valid = write_account_valid(account);
	if (valid == 0)
		return EINVAL;
	error = write_folder_raw(home, folder, raw, sizeof(raw));
	if (error != 0)
		return error;

	/* Writes the desktop folder's line. */
	error = write_change(home, WRITE_MOVE, account, raw);
	if (error != 0)
		return error;

	/* Succeeded: the account's folder is the new one. */
	return 0;
}

/*
 * Puts this computer's folder back: account NULL for whichever is on, else
 * only that account's (ENOENT for another).  Nothing is written when no
 * account is on.
 */
int
user_dirs_cloud_off(
	const char *home,
	const char *account)
{
	int error;

	/* Puts this computer's line back and takes the account's two lines out. */
	error = write_change(home, WRITE_OFF, account, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the desktop's folder is this computer's. */
	return 0;
}

/* Carries out a change under the lock, on the file the link (if any) leads to. */
static int
write_change(
	const char *home,
	enum write_kind kind,
	const char *account,
	const char *raw)
{
	char config[USER_DIRS_ROOM];
	char path[USER_DIRS_ROOM];
	char target[USER_DIRS_ROOM];
	int written;
	int lock;
	int error;

	/* The configuration directory and the file in it. */
	error = write_config(home, config, sizeof(config));
	if (error != 0)
		return error;
	written = snprintf(path, sizeof(path), "%s/user-dirs.dirs", config);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;

	/* Held from the reading to the writing, so that another writer waits. */
	lock = -1;
	error = write_lock(config, &lock);
	if (error != 0)
		return error;

	/* Reads, decides and writes on the file itself. */
	error = write_target(path, target, sizeof(target));
	if (error == 0)
		error = write_apply(home, target, kind, account, raw);

	/* Let go; closing the file releases the lock. */
	(void)close(lock);

	/* Reports why the change was not made. */
	if (error != 0)
		return error;

	/* Succeeded: the file holds the change. */
	return 0;
}

/* Reads the file, decides what each key's lines become and writes the result when it differs. */
static int
write_apply(
	const char *home,
	const char *path,
	enum write_kind kind,
	const char *account,
	const char *raw)
{
	struct write_lines lines;
	enum write_act acts[WRITE_KEYS];
	char values[WRITE_KEYS][USER_DIRS_ROOM];
	const char *local;
	char *text;
	char *out;
	size_t length;
	size_t out_length;
	mode_t mode;
	int differs;
	int written;
	int error;

	/* The file as it is now. */
	error = write_load(path, &text, &length, &mode);
	if (error != 0)
		return error;
	write_scan(home, text, length, &lines);

	/* Nothing is changed but what the kind of change asks. */
	acts[WRITE_FOLDER] = WRITE_KEEP;
	acts[WRITE_ACCOUNT] = WRITE_KEEP;
	acts[WRITE_LOCAL] = WRITE_KEEP;

	/* Moving and turning off need the account that is on to be the one named. */
	if (kind != WRITE_ON && account != NULL) {
		differs = strcmp(lines.account, account);
		if (lines.account_line == 0 || differs != 0) {
			free(text);
			if (kind == WRITE_OFF && lines.account_line == 0)
				return 0;
			return ENOENT;
		}
	}

	/* Turning off with no account on leaves the file. */
	if (kind == WRITE_OFF && lines.account_line == 0) {
		free(text);
		return 0;
	}

	/* The desktop folder's line: the account's folder, or this computer's again. */
	acts[WRITE_FOLDER] = WRITE_SET;
	local = lines.local_raw;
	if (local[0] == '\0')
		local = "$HOME/Desktop";
	if (kind == WRITE_OFF)
		raw = local;
	written = snprintf(values[WRITE_FOLDER], sizeof(values[0]), "%s\"%s\"", write_names[WRITE_FOLDER], raw);
	if (written < 0 || (size_t)written >= sizeof(values[0])) {
		free(text);
		return EINVAL;
	}

	/* The account's two lines: written at the first turning on, gone when it is turned off. */
	if (kind == WRITE_ON) {
		acts[WRITE_ACCOUNT] = WRITE_SET;
		(void)snprintf(values[WRITE_ACCOUNT], sizeof(values[0]), "%s\"%s\"", write_names[WRITE_ACCOUNT], account);
		if (lines.account_line == 0) {
			local = lines.folder_raw;
			if (local[0] == '\0')
				local = "$HOME/Desktop";
			acts[WRITE_LOCAL] = WRITE_SET;
			written = snprintf(values[WRITE_LOCAL], sizeof(values[0]), "%s\"%s\"", write_names[WRITE_LOCAL], local);
			if (written < 0 || (size_t)written >= sizeof(values[0])) {
				free(text);
				return EINVAL;
			}
		}
	} else if (kind == WRITE_OFF) {
		acts[WRITE_ACCOUNT] = WRITE_REMOVE;
		acts[WRITE_LOCAL] = WRITE_REMOVE;
	}

	/* The new text, with room for each line it may add. */
	out = malloc(length + (size_t)WRITE_KEYS * (USER_DIRS_ROOM + 2U) + 1U);
	if (out == NULL) {
		free(text);
		return ENOMEM;
	}
	error = write_render(text, length, acts, values, out, &out_length);

	/* A file that says the same already is left alone. */
	if (error == 0) {
		differs = 1;
		if (out_length == length)
			differs = memcmp(out, text, length);
		if (differs != 0)
			error = write_replace(path, out, out_length, mode);
	}
	free(out);
	free(text);

	/* Reports why the new file did not take the old one's place. */
	if (error != 0)
		return error;

	/* Succeeded: the file says what was asked. */
	return 0;
}

/* Finds the configuration directory (user-dirs.h's rule): an absolute XDG_CONFIG_HOME, else .config in the home. */
static int
write_config(
	const char *home,
	char *config,
	size_t size)
{
	const char *set;
	int written;

	/* The directory the user set counts only as an absolute path. */
	set = getenv("XDG_CONFIG_HOME");
	if (set != NULL && set[0] == '/') {
		written = snprintf(config, size, "%s", set);
	} else {
		written = snprintf(config, size, "%s/.config", home);
	}
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the directory is named. */
	return 0;
}

/* Takes the lock of the writers, making keiland in the configuration directory when it is not there. */
static int
write_lock(
	const char *config,
	int *lock)
{
	char folder[USER_DIRS_ROOM];
	char path[USER_DIRS_ROOM];
	int written;
	int result;
	int descriptor;
	int error;

	/* The directory of the lock, and the configuration directory above it. */
	written = snprintf(folder, sizeof(folder), "%s/keiland", config);
	if (written < 0 || (size_t)written >= sizeof(folder))
		return ENAMETOOLONG;
	(void)mkdir(config, 0700);
	result = mkdir(folder, 0700);
	if (result != 0 && errno != EEXIST)
		return errno;

	/* The lock's file, which stays. */
	written = snprintf(path, sizeof(path), "%s/desktop-dir.lock", folder);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	descriptor = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return errno;

	/* Waits for another writer to finish. */
	do {
		result = flock(descriptor, LOCK_EX);
	} while (result != 0 && errno == EINTR);
	if (result != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* Succeeded: the caller holds the lock until it closes the file. */
	*lock = descriptor;
	return 0;
}

/* Gives the file to write: the path, or where its link leads (a link to nowhere is an error). */
static int
write_target(
	const char *path,
	char *target,
	size_t size)
{
	char resolved[PATH_MAX];
	struct stat status;
	const char *named;
	char *real;
	int result;
	int written;

	/* A file not there yet is written at its path. */
	named = path;
	result = lstat(path, &status);
	if (result != 0 && errno != ENOENT)
		return errno;

	/* A link is followed, so that it stays a link. */
	if (result == 0 && S_ISLNK(status.st_mode)) {
		real = realpath(path, resolved);
		if (real == NULL)
			return errno;
		named = resolved;
	}

	/* The name, whole or not at all. */
	written = snprintf(target, size, "%s", named);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the file to write is named. */
	return 0;
}

/*
 * Reads a whole file into a new buffer (the caller frees it), with its
 * mode; a file not there is an empty text of the mode 0600.
 */
static int
write_load(
	const char *path,
	char **text,
	size_t *length,
	mode_t *mode)
{
	struct stat status;
	char *buffer;
	size_t total;
	ssize_t got;
	int descriptor;
	int result;
	int error;

	/* Room for the limit and one byte over it, which tells a larger file. */
	buffer = malloc(WRITE_LIMIT + 1U);
	if (buffer == NULL)
		return ENOMEM;
	*text = buffer;
	*length = 0U;
	*mode = 0600;

	/* A file not there is an empty one; a pipe in its place must not hold up the caller. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0 && errno == ENOENT)
		return 0;
	if (descriptor < 0) {
		error = errno;
		free(buffer);
		return error;
	}

	/* Only a regular file is a directories' file. */
	error = 0;
	result = fstat(descriptor, &status);
	if (result != 0)
		error = errno;
	else if (!S_ISREG(status.st_mode))
		error = EINVAL;

	/* The whole file, up to one byte over the limit. */
	total = 0U;
	while (error == 0 && total <= WRITE_LIMIT) {
		got = read(descriptor, buffer + total, WRITE_LIMIT + 1U - total);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			error = errno;
		if (got <= 0)
			break;
		total += (size_t)got;
	}
	(void)close(descriptor);

	/* A larger file is not read in part. */
	if (error == 0 && total > WRITE_LIMIT)
		error = EFBIG;
	if (error != 0) {
		free(buffer);
		return error;
	}

	/* Succeeded: the text and the mode to keep. */
	*length = total;
	*mode = status.st_mode & 07777;
	return 0;
}

/*
 * Writes a text to a new file beside a path and renames it over it; the old
 * file is as it was after a failure, and the new one is left.
 */
static int
write_replace(
	const char *path,
	const char *text,
	size_t length,
	mode_t mode)
{
	char fresh[USER_DIRS_ROOM + 8U];
	size_t done;
	ssize_t put;
	int descriptor;
	int result;
	int written;
	int error;

	/* The new file, the user's alone until it is whole. */
	written = snprintf(fresh, sizeof(fresh), "%s.new", path);
	if (written < 0 || (size_t)written >= sizeof(fresh))
		return ENAMETOOLONG;
	descriptor = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return errno;

	/* The whole text. */
	error = 0;
	done = 0U;
	while (done < length) {
		put = write(descriptor, text + done, length - done);
		if (put < 0 && errno == EINTR)
			continue;
		if (put <= 0) {
			error = EIO;
			if (put < 0)
				error = errno;
			break;
		}
		done += (size_t)put;
	}

	/* The old file's mode, and the text on the disk before it takes the name. */
	if (error == 0) {
		result = fchmod(descriptor, mode);
		if (result != 0)
			error = errno;
	}
	if (error == 0) {
		result = fsync(descriptor);
		if (result != 0)
			error = errno;
	}
	result = close(descriptor);
	if (result != 0 && error == 0)
		error = errno;
	if (error != 0)
		return error;

	/* It takes the old one's place at once. */
	result = rename(fresh, path);
	if (result != 0)
		return errno;

	/* Succeeded: the file is the new one. */
	return 0;
}

/* Gives the key of a line by its start, after the blanks; -1 for another line. */
static int
write_key_of(
	const char *line,
	size_t length)
{
	size_t at;
	size_t size;
	int key;
	int differs;

	/* The blanks before the name. */
	at = 0U;
	while (at < length && (line[at] == ' ' || line[at] == '\t'))
		at++;

	/* Which of the three names begins the rest. */
	for (key = 0; key < WRITE_KEYS; key++) {
		size = strlen(write_names[key]);
		if (length - at < size)
			continue;
		differs = memcmp(line + at, write_names[key], size);
		if (differs == 0)
			return key;
	}

	/* Not one of them. */
	return -1;
}

/* Gives where the line that starts at a place ends, its newline included. */
static size_t
write_line_end(
	const char *text,
	size_t length,
	size_t at)
{
	/* Up to the newline, or the end of the text. */
	while (at < length && text[at] != '\n')
		at++;
	if (at < length)
		at++;

	/* Succeeded: the next line starts here. */
	return at;
}

/*
 * Finds the quoted value of a key's line: 1 with where the characters
 * between the quotes start and where the closing quote is, else 0.
 */
static int
write_quoted(
	const char *line,
	size_t length,
	size_t *start,
	size_t *end)
{
	size_t at;

	/* The value follows the name's equals sign, which the key's line has. */
	at = 0U;
	while (at < length && line[at] != '=')
		at++;
	at++;
	if (at >= length || line[at] != '"')
		return 0;
	at++;
	*start = at;

	/* Up to the closing quote; a backslash takes the next character as it is. */
	while (at < length && line[at] != '"') {
		if (line[at] == '\\')
			at++;
		at++;
	}
	if (at >= length)
		return 0;

	/* Succeeded: the value between the quotes. */
	*end = at;
	return 1;
}

/* Reads what the three keys' lines of a text say. */
static void
write_scan(
	const char *home,
	const char *text,
	size_t length,
	struct write_lines *lines)
{
	char raw[USER_DIRS_ROOM];
	size_t at;
	size_t next;
	size_t size;
	size_t start;
	size_t end;
	int key;
	int quoted;
	int valid;

	/* Nothing said yet. */
	memset(lines, 0, sizeof(*lines));

	/* Each line; one too long for the readers of the file says nothing. */
	for (at = 0U; at < length; at = next) {
		next = write_line_end(text, length, at);
		size = next - at;
		key = write_key_of(text + at, size);
		if (key < 0)
			continue;
		if (key == WRITE_ACCOUNT) {
			lines->account_line = 1;
			lines->account[0] = '\0';
		}
		if (size >= USER_DIRS_ROOM)
			continue;

		/* The value between the quotes; a line without one says nothing. */
		quoted = write_quoted(text + at, size, &start, &end);
		if (quoted == 0)
			continue;
		memcpy(raw, text + at + start, end - start);
		raw[end - start] = '\0';

		/* The account is taken only when it is an id; a folder only when a reader takes it. */
		if (key == WRITE_ACCOUNT) {
			valid = write_account_valid(raw);
			if (valid != 0)
				memcpy(lines->account, raw, end - start + 1U);
		} else if (key == WRITE_FOLDER) {
			write_scan_folder(home, raw, lines->folder, lines->folder_raw);
		} else {
			write_scan_folder(home, raw, lines->local, lines->local_raw);
		}
	}
}

/* Keeps a folder's value and the folder it names, when it names one (user-dirs.h's rule); else the one before. */
static void
write_scan_folder(
	const char *home,
	const char *raw,
	char *folder,
	char *kept)
{
	char line[USER_DIRS_ROOM];
	int written;
	int matched;

	/* The value as a desktop folder's line, which the readers' rule takes. */
	written = snprintf(line, sizeof(line), "%s\"%s\"\n", write_names[WRITE_FOLDER], raw);
	if (written < 0 || (size_t)written >= sizeof(line))
		return;
	matched = user_dirs_line(line, home, folder, USER_DIRS_ROOM);
	if (matched == 0)
		return;

	/* The characters, to be written back as they were. */
	memcpy(kept, raw, strlen(raw) + 1U);
}

/* Tells whether a string is an account's id: 1 to 63 letters, digits, '-' and '_'. */
static int
write_account_valid(
	const char *account)
{
	size_t length;
	char at;

	/* Only the characters of an id, and no more than its room holds. */
	for (length = 0U; account[length] != '\0'; length++) {
		at = account[length];
		if (length >= USER_DIRS_ACCOUNT - 1U)
			return 0;
		if ((at >= 'a' && at <= 'z') ||
		    (at >= 'A' && at <= 'Z') ||
		    (at >= '0' && at <= '9') ||
		    at == '-' ||
		    at == '_')
			continue;
		return 0;
	}

	/* An empty string is no account. */
	if (length == 0U)
		return 0;

	/* Succeeded: an account's id. */
	return 1;
}

/*
 * Writes a folder as the characters between the quotes of a line: under the
 * home as $HOME/..., else absolute, with a backslash before " \ $ and `.
 * EINVAL for a folder the readers of the file would not give back.
 */
static int
write_folder_raw(
	const char *home,
	const char *folder,
	char *raw,
	size_t size)
{
	char line[USER_DIRS_ROOM];
	char read_back[USER_DIRS_ROOM];
	const char *rest;
	const char *newline;
	const char *special;
	size_t home_length;
	size_t used;
	int differs;
	int matched;
	int written;

	/* An absolute path in one line. */
	if (folder[0] != '/')
		return EINVAL;
	newline = strchr(folder, '\n');
	if (newline != NULL)
		return EINVAL;

	/* A folder under the home is written from $HOME, so that a moved home takes it along. */
	home_length = strlen(home);
	while (home_length > 0U && home[home_length - 1U] == '/')
		home_length--;
	rest = folder;
	used = 0U;
	differs = strncmp(folder, home, home_length);
	if (differs == 0 && folder[home_length] == '/') {
		rest = folder + home_length;
		used = strlen("$HOME");
		memcpy(raw, "$HOME", used);
	}

	/* The rest, each character that means something in a line escaped. */
	while (*rest != '\0') {
		if (used + 3U > size)
			return EINVAL;
		special = strchr("\"\\$`", *rest);
		if (special != NULL) {
			raw[used] = '\\';
			used++;
		}
		raw[used] = *rest;
		used++;
		rest++;
	}
	raw[used] = '\0';

	/* The line must fit a reader's buffer and name the folder (not the home or the root). */
	written = snprintf(line, sizeof(line), "%s\"%s\"\n", write_names[WRITE_FOLDER], raw);
	if (written < 0 || (size_t)written >= sizeof(line))
		return EINVAL;
	matched = user_dirs_line(line, home, read_back, sizeof(read_back));
	if (matched == 0)
		return EINVAL;

	/* Succeeded: the characters to put between the quotes. */
	return 0;
}

/*
 * Writes the new text: each key's lines kept, left out, or replaced by one
 * at the place of the last; a line not there is added after the desktop
 * folder's line, or at the end.  The blanks before a replaced name and what
 * follows its closing quote stay.
 */
static int
write_render(
	const char *text,
	size_t length,
	const enum write_act *acts,
	char values[WRITE_KEYS][USER_DIRS_ROOM],
	char *out,
	size_t *out_length)
{
	size_t last[WRITE_KEYS];
	size_t at;
	size_t next;
	size_t size;
	size_t used;
	size_t line_start;
	int key;

	/* Where the last line of each key is. */
	for (key = 0; key < WRITE_KEYS; key++)
		last[key] = (size_t)-1;
	for (at = 0U; at < length; at = next) {
		next = write_line_end(text, length, at);
		key = write_key_of(text + at, next - at);
		if (key >= 0)
			last[key] = at;
	}

	/* The lines of the old text, in their order. */
	used = 0U;
	for (at = 0U; at < length; at = next) {
		next = write_line_end(text, length, at);
		size = next - at;
		key = write_key_of(text + at, size);

		/* Another key's line, or one this change keeps, is copied; only the last of a changed key is replaced. */
		if (key < 0 || acts[key] == WRITE_KEEP) {
			memcpy(out + used, text + at, size);
			used += size;
		} else if (acts[key] == WRITE_SET && at == last[key]) {
			line_start = used;
			used += write_replaced(text + at, size, values[key], out + used);

			/* The desktop folder's line must stay one the readers take. */
			if (key == WRITE_FOLDER && used - line_start >= USER_DIRS_ROOM)
				return EINVAL;
		}

		/* The lines not there yet go after the desktop folder's line. */
		if (at == last[WRITE_FOLDER])
			used = write_added(acts, last, values, out, used);
	}

	/* Without a desktop folder's line they go at the end. */
	if (last[WRITE_FOLDER] == (size_t)-1)
		used = write_added(acts, last, values, out, used);

	/* Succeeded: the new text. */
	*out_length = used;
	return 0;
}

/* Writes a key's line with a new text, its blanks before and what follows its value kept; gives its length. */
static size_t
write_replaced(
	const char *line,
	size_t length,
	const char *value,
	char *out)
{
	size_t used;
	size_t from;
	size_t start;
	size_t end;
	int quoted;

	/* The blanks before the name. */
	used = 0U;
	while (used < length && (line[used] == ' ' || line[used] == '\t')) {
		out[used] = line[used];
		used++;
	}

	/* The new name and value. */
	memcpy(out + used, value, strlen(value));
	used += strlen(value);

	/* After the closing quote, or only the end of the line when it had no quoted value. */
	quoted = write_quoted(line, length, &start, &end);
	if (quoted != 0) {
		from = end + 1U;
	} else {
		from = length;
		if (from > 0U && line[from - 1U] == '\n')
			from--;
		if (from > 0U && from < length && line[from - 1U] == '\r')
			from--;
	}
	memcpy(out + used, line + from, length - from);
	used += length - from;

	/* Succeeded: the length of the line written. */
	return used;
}

/* Adds, each on a line of its own, the lines to be set that the text does not have; gives the new length. */
static size_t
write_added(
	const enum write_act *acts,
	const size_t *last,
	char values[WRITE_KEYS][USER_DIRS_ROOM],
	char *out,
	size_t used)
{
	size_t value;
	int key;

	/* In the keys' order: the folder, the account, this computer's. */
	for (key = 0; key < WRITE_KEYS; key++) {
		if (acts[key] != WRITE_SET || last[key] != (size_t)-1)
			continue;

		/* A last line without a newline gets one first. */
		if (used > 0U && out[used - 1U] != '\n') {
			out[used] = '\n';
			used++;
		}
		value = strlen(values[key]);
		memcpy(out + used, values[key], value);
		used += value;
		out[used] = '\n';
		used++;
	}

	/* Succeeded: the length after the lines. */
	return used;
}
