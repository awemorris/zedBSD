/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where Mail keeps the accounts' passwords.
 *
 * Passwords are kept by the account daemon through kl_secret_* under the
 * label "mail <address>".  Older passwords stored in plain text in
 * ~/.config/keiland/mailer-accounts (mode 0600, one "address<TAB>password"
 * line per account) are moved to the daemon as they are read, and each
 * migrated line is removed from the file (removing the file once its last
 * line moves).  The plain-text file is written only when kl_secret_*
 * reports ENOTSUP; transient or I/O errors never fall back to plain text.
 */

#include "mailer.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* The legacy file's name in the settings folder, and the temporary name used for atomic rewrites. */
#define SECRET_NAME		"mailer-accounts"
#define SECRET_NEW_NAME		"mailer-accounts.new"

/* Prefix for Mail's named secrets in the account daemon. */
#define SECRET_LABEL_PREFIX	"mail "

/* Maximum number of lines held from the legacy file (two per account Mail can keep). */
#define SECRET_LINES_MAX	(ML_ACCOUNTS_MAX * 2U)

/* Size of one chunk read from the legacy file. */
#define SECRET_READ_CHUNK	1024U

/* One line of the legacy file: the account's address and its password. */
struct secret_line {
	char address[ML_TEXT_MAX];
	char password[ML_TEXT_MAX];
};

static int secret_label(const char *address, char *label, size_t size);
static int secret_validate_loaded(const char *stored, size_t stored_size);
static int secret_legacy_load(const char *folder, const char *address, char *password, size_t size, int migrate, const char *label);
static int secret_legacy_save(const char *folder, const char *address, const char *password);
static int secret_legacy_remove(const char *folder, const char *address);
static int secret_read(const char *folder, struct secret_line *lines, size_t *count);
static void secret_take_line(const char *line, size_t line_length, struct secret_line *lines, size_t *count);
static int secret_write(const char *folder, const struct secret_line *lines, size_t count);
static int secret_remove_file(const char *folder);
static int secret_folder_sync(const char *folder);
static size_t secret_drop_address(struct secret_line *lines, size_t count, const char *address);

/*
 * Loads the password kept for an address.
 *
 * Queries the account daemon first under "mail <address>".  On ENOENT it
 * checks the legacy file and migrates a found password to the daemon,
 * removing its line from the legacy file only after the daemon save
 * succeeds.  On ENOTSUP it reads the legacy file without migration.  On any
 * other daemon error it returns that error without reading the legacy file.
 */
int
ml_secret_load(
	const char *folder,
	const char *address,
	char *password,
	size_t size)
{
	char label[KL_SECRET_LABEL_MAX];
	char stored[ML_TEXT_MAX];
	size_t stored_size;
	int error;
	int valid;
	int legacy_error;

	/* Clears the caller's buffer before checking arguments. */
	if (password != NULL && size != 0U)
		password[0] = '\0';

	/* Rejects missing arguments or an empty output room. */
	if (folder == NULL ||
	    address == NULL ||
	    address[0] == '\0' ||
	    password == NULL ||
	    size == 0U)
		return EINVAL;

	/* Formats the named-secret label for this address. */
	error = secret_label(address, label, sizeof(label));
	if (error != 0)
		return error;

	/* Asks the account daemon for the secret first. */
	stored_size = sizeof(stored);
	error = kl_secret_load(label, stored, &stored_size);

	/* Rejects secrets longer than Mail's password limit without touching the legacy file. */
	if (error == ERANGE) {
		explicit_bzero(stored, sizeof(stored));
		return EINVAL;
	}

	/* Validates and copies a password returned by the daemon. */
	if (error == 0) {
		valid = secret_validate_loaded(stored, stored_size);
		if (valid != 0) {
			explicit_bzero(stored, sizeof(stored));
			return EINVAL;
		}

		/* Refuses if the caller's buffer cannot hold the password and NUL. */
		if (stored_size >= size) {
			explicit_bzero(stored, sizeof(stored));
			return ERANGE;
		}

		/* Copies the validated password into the caller's buffer and wipes the temporary copy. */
		memcpy(password, stored, stored_size);
		password[stored_size] = '\0';
		explicit_bzero(stored, sizeof(stored));

		/* Clears a line an interrupted move left behind; the next load tries again if it cannot. */
		(void)secret_legacy_remove(folder, address);

		/* Succeeded: the password came from the account daemon. */
		return 0;
	}

	/* Wipes the temporary buffer before handling non-success results. */
	explicit_bzero(stored, sizeof(stored));

	/* Checks the legacy file and migrates the entry when the daemon has none. */
	if (error == ENOENT) {
		legacy_error = secret_legacy_load(folder, address, password, size, 1, label);
		if (legacy_error != 0)
			return legacy_error;

		/* Succeeded: the password came from the legacy file. */
		return 0;
	}

	/* Uses the legacy file alone on systems without an account daemon. */
	if (error == ENOTSUP) {
		legacy_error = secret_legacy_load(folder, address, password, size, 0, label);
		if (legacy_error != 0)
			return legacy_error;

		/* Succeeded: the password came from the legacy file without migration. */
		return 0;
	}

	/* Propagates every other daemon error without consulting the legacy file. */
	return error;
}

/*
 * Keeps the password of an address, or forgets it when password is empty.
 *
 * When forgetting, removes any legacy line first and erases from the daemon
 * only after the legacy file is clean, so an unreadable legacy file cannot
 * revive a forgotten password later.  When saving a non-empty password,
 * saves to the daemon first and removes any legacy line only on success.
 * Writes plain text to the legacy file only when the daemon reports ENOTSUP.
 */
int
ml_secret_save(
	const char *folder,
	const char *address,
	const char *password)
{
	char label[KL_SECRET_LABEL_MAX];
	const char *breaks;
	size_t password_length;
	int error;
	int legacy_error;

	/* Rejects missing arguments or an empty address. */
	if (folder == NULL || address == NULL || address[0] == '\0' || password == NULL)
		return EINVAL;

	/* Rejects characters that cannot appear in a password or legacy line. */
	breaks = strchr(password, '\n');
	if (breaks == NULL)
		breaks = strchr(password, '\r');
	if (breaks == NULL)
		breaks = strchr(address, '\t');
	if (breaks == NULL)
		breaks = strchr(address, '\n');
	if (breaks == NULL)
		breaks = strchr(address, '\r');
	if (breaks != NULL)
		return EINVAL;

	/* Rejects passwords that exceed Mail's fixed password room. */
	password_length = strlen(password);
	if (password_length >= ML_TEXT_MAX)
		return EINVAL;

	/* Formats the named-secret label for this address. */
	error = secret_label(address, label, sizeof(label));
	if (error != 0)
		return error;

	/* Forgets the password: legacy file first, then the daemon only if that succeeded. */
	if (password_length == 0U) {
		legacy_error = secret_legacy_remove(folder, address);
		if (legacy_error != 0)
			return legacy_error;

		/* Removes the daemon's copy; absence or lack of a daemon is already done. */
		error = kl_secret_erase(label);
		if (error == ENOENT || error == ENOTSUP)
			return 0;
		if (error != 0)
			return error;

		/* Succeeded: the password is forgotten from both stores. */
		return 0;
	}

	/* Saves the non-empty password to the account daemon first. */
	error = kl_secret_save(label, password, password_length);
	if (error == 0) {
		/* Best-effort removal of any older plain-text entry; loads prefer the daemon. */
		(void)secret_legacy_remove(folder, address);

		/* Succeeded: the daemon holds the password safely on disk. */
		return 0;
	}

	/* Falls back to the legacy plain-text file only when no account daemon exists. */
	if (error == ENOTSUP) {
		legacy_error = secret_legacy_save(folder, address, password);
		if (legacy_error != 0)
			return legacy_error;

		/* Succeeded: the password is kept in the legacy file. */
		return 0;
	}

	/* Refuses to write plain text on any other daemon error. */
	return error;
}

/* Builds the account daemon label "mail <address>". */
static int
secret_label(
	const char *address,
	char *label,
	size_t size)
{
	const char *bad;
	int written;

	/* Rejects characters that cannot appear in an address or legacy record. */
	bad = strchr(address, '\t');
	if (bad == NULL)
		bad = strchr(address, '\n');
	if (bad == NULL)
		bad = strchr(address, '\r');
	if (bad != NULL)
		return EINVAL;

	/* Formats the prefixed label and checks that it fits without truncation. */
	written = snprintf(label, size, "%s%s", SECRET_LABEL_PREFIX, address);
	if (written < 0 || (size_t)written >= size)
		return EINVAL;

	/* Succeeded: label holds "mail <address>". */
	return 0;
}

/* Checks that bytes loaded from the daemon are a valid Mail password. */
static int
secret_validate_loaded(
	const char *stored,
	size_t stored_size)
{
	const void *bad;

	/* Rejects empty secrets and secrets exceeding Mail's 255-byte limit. */
	if (stored_size == 0U || stored_size >= ML_TEXT_MAX)
		return EINVAL;

	/* Rejects embedded NUL bytes. */
	bad = memchr(stored, '\0', stored_size);
	if (bad != NULL)
		return EINVAL;

	/* Rejects line feeds. */
	bad = memchr(stored, '\n', stored_size);
	if (bad != NULL)
		return EINVAL;

	/* Rejects carriage returns. */
	bad = memchr(stored, '\r', stored_size);
	if (bad != NULL)
		return EINVAL;

	/* Succeeded: the loaded bytes are a valid password. */
	return 0;
}

/* Reads a password from the legacy file and optionally migrates it to the daemon. */
static int
secret_legacy_load(
	const char *folder,
	const char *address,
	char *password,
	size_t size,
	int migrate,
	const char *label)
{
	struct secret_line lines[SECRET_LINES_MAX];
	size_t count;
	size_t index;
	size_t remaining;
	size_t password_length;
	int found;
	int same;
	int error;
	int save_error;

	/* Reads every line from the legacy file, preserving file errors verbatim. */
	error = secret_read(folder, lines, &count);
	if (error != 0) {
		explicit_bzero(lines, sizeof(lines));
		return error;
	}

	/* Searches for the address in the legacy file. */
	found = 0;
	for (index = 0; index < count; index++) {
		same = strcmp(lines[index].address, address);
		if (same == 0) {
			found = 1;
			break;
		}
	}

	/* Reports absence only when the file was read cleanly and lacked the address. */
	if (!found) {
		explicit_bzero(lines, sizeof(lines));
		return ENOENT;
	}

	/* Checks that the caller's output buffer holds the password and NUL. */
	password_length = strlen(lines[index].password);
	if (password_length >= size) {
		explicit_bzero(lines, sizeof(lines));
		return ERANGE;
	}

	/* Copies the password for the caller before attempting migration. */
	memcpy(password, lines[index].password, password_length + 1U);

	/* Moves the password to the daemon and cleans the legacy file only if saving succeeds. */
	if (migrate && password_length != 0U) {
		save_error = kl_secret_save(label, lines[index].password, password_length);
		if (save_error == 0) {
			remaining = secret_drop_address(lines, count, address);
			if (remaining == 0U) {
				(void)secret_remove_file(folder);
			} else {
				(void)secret_write(folder, lines, remaining);
			}
		}
	}

	/* Wipes all passwords read from the legacy file. */
	explicit_bzero(lines, sizeof(lines));

	/* Succeeded: the password was read from the legacy file. */
	return 0;
}

/* Saves a non-empty password into the legacy plain-text file (ENOTSUP path only). */
static int
secret_legacy_save(
	const char *folder,
	const char *address,
	const char *password)
{
	struct secret_line lines[SECRET_LINES_MAX];
	size_t count;
	size_t index;
	int same;
	int error;

	/* Reads the existing lines (a missing file starts empty). */
	error = secret_read(folder, lines, &count);
	if (error == ENOENT) {
		count = 0;
	} else if (error != 0) {
		explicit_bzero(lines, sizeof(lines));
		return error;
	}

	/* Locates an existing line for this address or appends a new one. */
	for (index = 0; index < count; index++) {
		same = strcmp(lines[index].address, address);
		if (same == 0)
			break;
	}

	/* Reserves a new slot when the address is not yet present. */
	if (index == count) {
		if (count == SECRET_LINES_MAX) {
			explicit_bzero(lines, sizeof(lines));
			return ENOSPC;
		}

		count++;
	}

	/* Updates the slot with the address and password. */
	(void)snprintf(lines[index].address, sizeof(lines[index].address), "%s", address);
	(void)snprintf(lines[index].password, sizeof(lines[index].password), "%s", password);

	/* Writes the updated table atomically and wipes the temporary copy. */
	error = secret_write(folder, lines, count);
	explicit_bzero(lines, sizeof(lines));
	if (error != 0)
		return error;

	/* Succeeded: the legacy file now holds the password. */
	return 0;
}

/* Removes an address's line from the legacy file, deleting the file if it was the last line. */
static int
secret_legacy_remove(
	const char *folder,
	const char *address)
{
	struct secret_line lines[SECRET_LINES_MAX];
	size_t count;
	size_t remaining;
	int error;

	/* Reads the legacy file; its absence means nothing needs removal. */
	error = secret_read(folder, lines, &count);
	if (error == ENOENT) {
		explicit_bzero(lines, sizeof(lines));
		return 0;
	} else if (error != 0) {
		explicit_bzero(lines, sizeof(lines));
		return error;
	}

	/* Drops matching lines; leaves the file untouched when the address was not present. */
	remaining = secret_drop_address(lines, count, address);
	if (remaining == count) {
		explicit_bzero(lines, sizeof(lines));
		return 0;
	}

	/* Removes the legacy file once its last line is gone. */
	if (remaining == 0U) {
		explicit_bzero(lines, sizeof(lines));
		error = secret_remove_file(folder);
		if (error != 0)
			return error;

		/* Succeeded: the last line was removed along with the file. */
		return 0;
	}

	/* Rewrites the legacy file with the remaining entries. */
	error = secret_write(folder, lines, remaining);
	explicit_bzero(lines, sizeof(lines));
	if (error != 0)
		return error;

	/* Succeeded: the address was removed from the legacy file. */
	return 0;
}

/* Reads every line of the legacy file, returning errno on open or mid-read failure. */
static int
secret_read(
	const char *folder,
	struct secret_line *lines,
	size_t *count)
{
	char path[ML_PATH_MAX];
	char chunk[SECRET_READ_CHUNK];
	char line[ML_TEXT_MAX * 2U + 4U];
	size_t line_length;
	int line_overflow;
	ssize_t got;
	ssize_t at;
	int fd;
	int error;
	int written;

	/* Starts with an empty result table. */
	*count = 0;

	/* Builds the path to the legacy password file. */
	written = snprintf(path, sizeof(path), "%s/%s", folder, SECRET_NAME);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;

	/* Opens the legacy file; preserves ENOENT separately from permission or I/O failures. */
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return errno;

	/* Reads until EOF or an error, parsing each newline-delimited entry. */
	line_length = 0;
	line_overflow = 0;
	error = 0;
	for (;;) {
		got = read(fd, chunk, sizeof(chunk));
		if (got < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}

		/* Processes a final line without a trailing newline at EOF. */
		if (got == 0) {
			if (line_length != 0U && !line_overflow) {
				line[line_length] = '\0';
				secret_take_line(line, line_length, lines, count);
			}

			break;
		}

		/* Accumulates each byte until a newline ends the line. */
		for (at = 0; at < got; at++) {
			if (chunk[at] == '\n') {
				if (!line_overflow) {
					line[line_length] = '\0';
					secret_take_line(line, line_length, lines, count);
				}

				line_length = 0;
				line_overflow = 0;
				continue;
			}

			if (line_length + 1U < sizeof(line)) {
				line[line_length] = chunk[at];
				line_length++;
			} else {
				line_overflow = 1;
			}
		}
	}

	/* Wipes temporary file buffers and closes the descriptor. */
	explicit_bzero(chunk, sizeof(chunk));
	explicit_bzero(line, sizeof(line));
	(void)close(fd);

	/* Discards partial results on a read error so callers never confuse it with ENOENT. */
	if (error != 0) {
		explicit_bzero(lines, SECRET_LINES_MAX * sizeof(lines[0]));
		*count = 0;
		return error;
	}

	/* Succeeded: all lines were read without error. */
	return 0;
}

/* Parses one "address<TAB>password" line into the table if valid and room remains. */
static void
secret_take_line(
	const char *line,
	size_t line_length,
	struct secret_line *lines,
	size_t *count)
{
	const void *nul;
	const char *tab;
	size_t address_length;
	size_t password_length;

	/* Ignores extra lines beyond the table limit. */
	if (*count >= SECRET_LINES_MAX)
		return;

	/* Ignores malformed lines containing embedded NUL bytes. */
	nul = memchr(line, '\0', line_length);
	if (nul != NULL)
		return;

	/* Ignores lines without a tab separator. */
	tab = strchr(line, '\t');
	if (tab == NULL)
		return;

	/* Copies the address and password, bounded to their fixed buffers. */
	address_length = (size_t)(tab - line);
	if (address_length >= sizeof(lines[*count].address))
		address_length = sizeof(lines[*count].address) - 1U;
	password_length = line_length - (size_t)(tab - line) - 1U;
	if (password_length >= sizeof(lines[*count].password))
		password_length = sizeof(lines[*count].password) - 1U;

	memcpy(lines[*count].address, line, address_length);
	lines[*count].address[address_length] = '\0';
	memcpy(lines[*count].password, tab + 1, password_length);
	lines[*count].password[password_length] = '\0';
	(*count)++;
}

/* Atomically writes the legacy password table to a mode-0600 file and renames it into place. */
static int
secret_write(
	const char *folder,
	const struct secret_line *lines,
	size_t count)
{
	char path[ML_PATH_MAX];
	char fresh[ML_PATH_MAX];
	char line[ML_TEXT_MAX * 2U + 4U];
	size_t index;
	size_t done;
	size_t total;
	ssize_t put;
	int fd;
	int written;
	int status;
	int error;

	/* Builds the final and temporary file paths. */
	written = snprintf(path, sizeof(path), "%s/%s", folder, SECRET_NAME);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	written = snprintf(fresh, sizeof(fresh), "%s/%s", folder, SECRET_NEW_NAME);
	if (written < 0 || (size_t)written >= sizeof(fresh))
		return ENAMETOOLONG;

	/* Opens the temporary file readable only by its owner. */
	fd = open(fresh, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return errno;

	/* Enforces mode 0600 regardless of umask. */
	(void)fchmod(fd, 0600);

	/* Writes every line directly so no stdio buffer keeps plain-text passwords in heap. */
	error = 0;
	for (index = 0; index < count; index++) {
		written = snprintf(line, sizeof(line), "%s\t%s\n", lines[index].address, lines[index].password);
		if (written < 0 || (size_t)written >= sizeof(line)) {
			error = EINVAL;
			break;
		}

		done = 0;
		total = (size_t)written;
		while (done < total) {
			put = write(fd, line + done, total - done);
			if (put < 0) {
				if (errno == EINTR)
					continue;
				error = errno;
				break;
			}

			done += (size_t)put;
		}

		explicit_bzero(line, sizeof(line));
		if (error != 0)
			break;
	}

	/* Cleans up the temporary file if writing failed. */
	explicit_bzero(line, sizeof(line));
	if (error != 0) {
		(void)close(fd);
		(void)unlink(fresh);
		return error;
	}

	/* Flushes the new file to disk before replacing the old one. */
	status = fsync(fd);
	if (status != 0) {
		error = errno;
		(void)close(fd);
		(void)unlink(fresh);
		return error;
	}

	/* Closes the temporary file and checks for deferred write errors. */
	status = close(fd);
	if (status != 0) {
		error = errno;
		(void)unlink(fresh);
		return error;
	}

	/* Replaces the old legacy file atomically. */
	status = rename(fresh, path);
	if (status != 0) {
		error = errno;
		(void)unlink(fresh);
		return error;
	}

	/* Succeeded: the updated legacy file is in place. */
	return 0;
}

/*
 * Removes a temporary rewrite that stands without the legacy file, as a
 * removal stopped part way by an older program may have left it: it holds
 * passwords in plain text and nothing else would take it away.  The next
 * start tries again when it cannot.
 */
void
ml_secret_tidy(
	const char *folder)
{
	char path[ML_PATH_MAX];
	char fresh[ML_PATH_MAX];
	struct stat information;
	int written;
	int status;

	/* The paths of the legacy file and its temporary rewrite. */
	written = snprintf(path, sizeof(path), "%s/%s", folder, SECRET_NAME);
	if (written < 0 || (size_t)written >= sizeof(path))
		return;
	written = snprintf(fresh, sizeof(fresh), "%s/%s", folder, SECRET_NEW_NAME);
	if (written < 0 || (size_t)written >= sizeof(fresh))
		return;

	/* Only a rewrite without the legacy file beside it. */
	status = lstat(path, &information);
	if (status == 0 || errno != ENOENT)
		return;

	/* It goes, and the folder is written out. */
	(void)unlink(fresh);
	(void)secret_folder_sync(folder);
}

/*
 * Removes the legacy password file and any leftover temporary rewrite once no
 * entries remain.  The rewrite goes first: stopped between the two, the
 * legacy file is left and the next load removes it again.
 */
static int
secret_remove_file(
	const char *folder)
{
	char path[ML_PATH_MAX];
	char fresh[ML_PATH_MAX];
	int written;
	int status;

	/* Builds the paths to the legacy file and its temporary rewrite. */
	written = snprintf(path, sizeof(path), "%s/%s", folder, SECRET_NAME);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	written = snprintf(fresh, sizeof(fresh), "%s/%s", folder, SECRET_NEW_NAME);
	if (written < 0 || (size_t)written >= sizeof(fresh))
		return ENAMETOOLONG;

	/* Deletes any leftover temporary file from an interrupted rewrite; absence is already the desired state. */
	status = unlink(fresh);
	if (status != 0 && errno != ENOENT)
		return errno;

	/* Deletes the legacy file, likewise. */
	status = unlink(path);
	if (status != 0 && errno != ENOENT)
		return errno;

	/* The removals are written out with the folder. */
	status = secret_folder_sync(folder);
	if (status != 0)
		return status;

	/* Succeeded: the legacy file and any temporary rewrite are gone. */
	return 0;
}

/* Writes the folder's entries out to the disk; a file system that cannot sync a folder (EINVAL) is let be. */
static int
secret_folder_sync(
	const char *folder)
{
	int fd;
	int status;
	int error;

	/* The folder itself. */
	fd = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return errno;

	/* Synced, then closed whatever came of it. */
	error = 0;
	status = fsync(fd);
	if (status != 0 && errno != EINVAL)
		error = errno;
	(void)close(fd);

	/* Reports why the entries may not be on the disk. */
	return error;
}

/* Drops every entry matching address from lines, wipes vacated slots, and returns the new count. */
static size_t
secret_drop_address(
	struct secret_line *lines,
	size_t count,
	const char *address)
{
	size_t read_index;
	size_t write_index;
	int same;

	/* Compacts non-matching lines toward the front. */
	write_index = 0;
	for (read_index = 0; read_index < count; read_index++) {
		same = strcmp(lines[read_index].address, address);
		if (same == 0)
			continue;
		if (write_index != read_index)
			lines[write_index] = lines[read_index];
		write_index++;
	}

	/* Wipes the vacated tail slots that still held passwords. */
	if (write_index < count)
		explicit_bzero(&lines[write_index], (count - write_index) * sizeof(lines[0]));

	/* Reports how many lines remain. */
	return write_index;
}
