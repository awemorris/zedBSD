/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sysinst prune-moved: removes the old copies of files that moved.
 *
 * An upgrade puts each file of the new release in place and never removes a
 * file the new release no longer has at that path.  When a program or a
 * library moves to another directory (for example /bin/vi to /usr/bin/vi), the
 * old copy stays behind and a program search or the loader finds it first.
 * The release ships a list of the moves, one "OLD NEW" line each, and this
 * command removes OLD when NEW exists and OLD is a regular file or a symbolic
 * link.  A directory, a path that is not there and a move whose new file is
 * missing are left alone, so the command can run any number of times.
 *
 * It runs at the end of an upgrade and once per boot.  The boot pass must
 * never hold the boot back: in boot mode every failure goes to the system log
 * and the exit status is 0.  The checksum of the list is kept after a pass
 * that had no error, so a boot with the same list does not scan again.
 */

#include "sysinst.h"
#include "../common/sha256.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

/* The longest list that is read, in bytes; the list of a release is far smaller. */
#define SU_PRUNE_LIST_MAX	131072

/* The longest path of the list, with the root in front of it, in bytes. */
#define SU_PRUNE_PATH_MAX	1024

/* The longest line of the system log. */
#define SU_PRUNE_LOG_MAX	2048

/* The exit status of a pass that found another run of sysinst going. */
#define SU_PRUNE_BUSY		4

static void su_prune_log(const struct su_prune_options *options, int priority, const char *format, ...) __attribute__((format(printf, 3, 4)));
static int su_prune_join(char *out, size_t cap, const char *root, const char *path);
static int su_prune_path_ok(const char *path);
static int su_prune_read_list(const char *root, char **text_out, size_t *length_out);
static int su_prune_stamp_matches(const char *root, const char *hex);
static int su_prune_stamp_write(const char *root, const char *hex);
static int su_prune_same_directory(const char *old_full, const char *new_full);
static int su_prune_one(const struct su_prune_options *options, const char *old_path, const char *new_path, unsigned *removed);
static int su_prune_scan(const struct su_prune_options *options, char *text, unsigned *removed);
static void su_prune_usage(void);

/*
 * Removes the old copies of the moved files of a system.
 *
 * The list is read from the system under options->root.  Returns 0 when the
 * pass ended without an error, and otherwise an error number; the files that
 * could be handled are handled whatever the later ones do.
 */
int
su_prune_moved(const struct su_prune_options *options)
{
	uint8_t sha[32];
	char hex[65];
	struct command_sha256_context context;
	char *text;
	size_t length;
	unsigned removed;
	int error;
	int scan_error;

	/* Reads the list of the moved files. */
	error = su_prune_read_list(options->root, &text, &length);
	if (error != 0) {
		su_prune_log(options, LOG_WARNING, "sysinst: cannot read %s: %s", SYSINST_MOVED_LIST, strerror(error));
		return error;
	}

	/* Computes the checksum that tells whether this list was scanned before. */
	command_sha256_init(&context);
	if (command_sha256_update(&context, (const uint8_t *)text, length) != 0) {
		free(text);
		su_prune_log(options, LOG_ERR, "sysinst: cannot checksum %s", SYSINST_MOVED_LIST);
		return EOVERFLOW;
	}
	command_sha256_final(&context, sha);
	su_records_hex(sha, hex);

	/* Leaves a system alone whose list is the one of the last complete pass. */
	if (!options->force && !options->dry_run && su_prune_stamp_matches(options->root, hex)) {
		free(text);
		return 0;
	}

	/* Removes the old copy of each move. */
	removed = 0U;
	scan_error = su_prune_scan(options, text, &removed);
	free(text);

	/* Reports how many files went, unless the pass was silent. */
	if (!options->quiet && !options->boot && !options->dry_run)
		printf("sysinst: %u moved file(s) removed\n", removed);

	/* Leaves the checksum unrecorded after an error, so the next pass looks again. */
	if (scan_error != 0)
		return scan_error;

	/* Records the checksum of a list that was scanned completely. */
	if (!options->dry_run) {
		error = su_prune_stamp_write(options->root, hex);
		if (error != 0) {
			su_prune_log(options, LOG_WARNING, "sysinst: cannot record %s: %s", SYSINST_MOVED_STAMP, strerror(error));
			return error;
		}
	}

	/* Succeeded: every move of the list was handled. */
	return 0;
}

/*
 * Runs the prune-moved command; argv[0] is "prune-moved".
 *
 * Returns the exit status: 0 on success, 1 when a file could not be handled,
 * 2 for a wrong command line, 4 when another sysinst runs.  With -b every
 * outcome but a wrong command line is 0.
 */
int
su_prune_main(
	int argc,
	char **argv)
{
	struct su_prune_options options;
	char root[SU_PRUNE_PATH_MAX];
	size_t root_length;
	int have_root;
	int lock_fd;
	int error;
	int i;

	memset(&options, 0, sizeof(options));
	options.root = "";
	have_root = 0;

	/* Reads the options of the command line. */
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-n") == 0) {
			options.dry_run = 1;
		} else if (strcmp(argv[i], "-q") == 0) {
			options.quiet = 1;
		} else if (strcmp(argv[i], "-f") == 0) {
			options.force = 1;
		} else if (strcmp(argv[i], "-b") == 0) {
			options.boot = 1;
			options.quiet = 1;
		} else if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
			i++;
			root_length = strlen(argv[i]);
			if (root_length >= sizeof(root)) {
				fprintf(stderr, "sysinst: root path is too long\n");
				return 2;
			}
			memcpy(root, argv[i], root_length + 1U);

			/* A trailing slash would double the one in front of each path. */
			while (root_length > 0U && root[root_length - 1U] == '/') {
				root_length--;
				root[root_length] = '\0';
			}
			options.root = root;
			have_root = 1;
		} else {
			su_prune_usage();
			return 2;
		}
	}

	/* Only the running system needs the administrator and the lock; a root given with -r is a tree being prepared. */
	lock_fd = -1;
	if (!have_root) {
		error = su_become_root();
		if (error != 0) {
			su_prune_log(&options, LOG_ERR, "sysinst: prune-moved needs the administrator: %s", strerror(error));
			if (options.boot)
				return 0;
			return 1;
		}

		lock_fd = su_take_lock();
		if (lock_fd < 0) {
			su_prune_log(&options, LOG_WARNING, "sysinst: another instance is running");
			if (options.boot)
				return 0;
			return SU_PRUNE_BUSY;
		}
	}

	/* Removes the old copies of the moved files. */
	error = su_prune_moved(&options);
	if (lock_fd >= 0)
		close(lock_fd);

	/* The boot service never reports a failure to init. */
	if (options.boot)
		return 0;

	/* Reports a pass that could not handle every file. */
	if (error != 0)
		return 1;

	/* Succeeded. */
	return 0;
}

/*
 * Reports a message to the system log, and to standard error unless the pass
 * is the boot service's, whose standard error is the console.
 */
static void
su_prune_log(
	const struct su_prune_options *options,
	int priority,
	const char *format,
	...)
{
	char message[SU_PRUNE_LOG_MAX];
	va_list arguments;

	/* Formats the message. */
	va_start(arguments, format);
	vsnprintf(message, sizeof(message), format, arguments);
	va_end(arguments);

	/* Sends it to the system log. */
	syslog(priority, "%s", message);

	/* Shows a warning or an error to the person who ran the command. */
	if (!options->boot && priority <= LOG_WARNING)
		fprintf(stderr, "%s\n", message);
}

/* Puts the root in front of an absolute path of the list; 0, or ENAMETOOLONG. */
static int
su_prune_join(
	char *out,
	size_t cap,
	const char *root,
	const char *path)
{
	int written;

	/* Joins the two parts. */
	written = snprintf(out, cap, "%s%s", root, path);
	if (written < 0 || (size_t)written >= cap)
		return ENAMETOOLONG;

	/* Succeeded: the full path is in out. */
	return 0;
}

/* Tells whether a path of the list is absolute and free of ".." components; 1 when it is. */
static int
su_prune_path_ok(
	const char *path)
{
	const char *dots;

	/* Refuses a relative path. */
	if (path[0] != '/')
		return 0;

	/* Refuses a path that leaves its directory. */
	dots = strstr(path, "/..");
	while (dots != NULL) {
		if (dots[3] == '\0' || dots[3] == '/')
			return 0;
		dots = strstr(dots + 1, "/..");
	}

	/* Succeeded: the path is usable. */
	return 1;
}

/*
 * Reads the list of the moved files into a new buffer that ends in a NUL.
 *
 * Returns 0 with the buffer and its length (to be freed by the caller), or an
 * error number.  A list with a NUL byte in it is refused.
 */
static int
su_prune_read_list(
	const char *root,
	char **text_out,
	size_t *length_out)
{
	char path[SU_PRUNE_PATH_MAX];
	char *text;
	size_t length;
	ssize_t got;
	int fd;
	int error;

	/* Names the list under the root. */
	error = su_prune_join(path, sizeof(path), root, SYSINST_MOVED_LIST);
	if (error != 0)
		return error;

	/* Opens the list. */
	fd = open(path, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return errno;

	/* Makes the buffer, one byte larger than the longest list, for the NUL and for the test of the size. */
	text = malloc(SU_PRUNE_LIST_MAX + 1U);
	if (text == NULL) {
		close(fd);
		return ENOMEM;
	}

	/* Reads the whole list. */
	length = 0U;
	for (;;) {
		got = read(fd, text + length, (SU_PRUNE_LIST_MAX + 1U) - length);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			close(fd);
			free(text);
			return error;
		}
		if (got == 0)
			break;
		length += (size_t)got;
		if (length > SU_PRUNE_LIST_MAX) {
			close(fd);
			free(text);
			return EFBIG;
		}
	}
	close(fd);
	text[length] = '\0';

	/* Refuses a list that a NUL byte would cut short. */
	if (memchr(text, '\0', length) != NULL) {
		free(text);
		return EINVAL;
	}

	/* Succeeded: the caller owns the buffer. */
	*text_out = text;
	*length_out = length;
	return 0;
}

/* Tells whether the file of the last pass holds this checksum; 1 when it does. */
static int
su_prune_stamp_matches(
	const char *root,
	const char *hex)
{
	char path[SU_PRUNE_PATH_MAX];
	char stored[65];
	ssize_t got;
	int fd;
	int error;

	/* Names the file of the last pass. */
	error = su_prune_join(path, sizeof(path), root, SYSINST_MOVED_STAMP);
	if (error != 0)
		return 0;

	/* Opens it; a system that never ran the pass has none. */
	fd = open(path, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return 0;

	/* Reads the 64 hexadecimal digits. */
	do {
		got = read(fd, stored, 64U);
	} while (got < 0 && errno == EINTR);
	close(fd);
	if (got != 64 && got != 65)
		return 0;
	stored[64] = '\0';

	/* Compares it with the checksum of this list. */
	if (memcmp(stored, hex, 64U) != 0)
		return 0;

	/* Succeeded: the list is the one scanned last time. */
	return 1;
}

/*
 * Records the checksum of the list in the file of the last pass.
 *
 * The file is written whole under another name and renamed over the old one,
 * so a crash leaves either the old checksum or the new one.
 */
static int
su_prune_stamp_write(
	const char *root,
	const char *hex)
{
	static const char *const dirs[] = { "/var", "/var/db", SYSINST_DB_DIR };
	char path[SU_PRUNE_PATH_MAX];
	char temporary[SU_PRUNE_PATH_MAX];
	char line[66];
	size_t i;
	size_t done;
	ssize_t wrote;
	int fd;
	int error;

	/* Makes the directories of the database, as mkdir -p does. */
	for (i = 0U; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		error = su_prune_join(path, sizeof(path), root, dirs[i]);
		if (error != 0)
			return error;
		if (mkdir(path, 0755) != 0 && errno != EEXIST)
			return errno;
	}

	/* Names the file and the temporary file next to it. */
	error = su_prune_join(path, sizeof(path), root, SYSINST_MOVED_STAMP);
	if (error != 0)
		return error;
	error = su_prune_join(temporary, sizeof(temporary), path, ".tmp");
	if (error != 0)
		return error;

	/* Writes the checksum and its newline to the temporary file. */
	memcpy(line, hex, 64U);
	line[64] = '\n';
	fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
	if (fd < 0)
		return errno;
	done = 0U;
	while (done < 65U) {
		wrote = write(fd, line + done, 65U - done);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			close(fd);
			unlink(temporary);
			return error;
		}
		done += (size_t)wrote;
	}

	/* Makes the temporary file durable before it takes the place of the old one. */
	if (fsync(fd) != 0) {
		error = errno;
		close(fd);
		unlink(temporary);
		return error;
	}
	close(fd);

	/* Puts the new checksum in place. */
	if (rename(temporary, path) != 0) {
		error = errno;
		unlink(temporary);
		return error;
	}

	/* Succeeded: the checksum is recorded. */
	return 0;
}

/*
 * Tells whether two paths name files in the same directory; 1 when they do.
 *
 * A system that links /bin to /usr/bin shows one file under both paths, and
 * removing the old one would remove the new one.
 */
static int
su_prune_same_directory(
	const char *old_full,
	const char *new_full)
{
	char old_dir[SU_PRUNE_PATH_MAX];
	char new_dir[SU_PRUNE_PATH_MAX];
	struct stat old_stat;
	struct stat new_stat;
	char *slash;
	int error;

	/* Takes the directory part of each path. */
	snprintf(old_dir, sizeof(old_dir), "%s", old_full);
	slash = strrchr(old_dir, '/');
	if (slash == NULL)
		return 0;
	if (slash == old_dir)
		slash++;
	*slash = '\0';
	snprintf(new_dir, sizeof(new_dir), "%s", new_full);
	slash = strrchr(new_dir, '/');
	if (slash == NULL)
		return 0;
	if (slash == new_dir)
		slash++;
	*slash = '\0';

	/* Looks at the two directories. */
	error = stat(old_dir, &old_stat);
	if (error != 0)
		return 0;
	error = stat(new_dir, &new_stat);
	if (error != 0)
		return 0;

	/* The same device and inode is the same directory. */
	if (old_stat.st_dev != new_stat.st_dev)
		return 0;
	if (old_stat.st_ino != new_stat.st_ino)
		return 0;

	/* Succeeded: both paths are in one directory. */
	return 1;
}

/*
 * Removes the old copy of one move when the new file is there.
 *
 * Counts the removal in *removed.  Returns 0 when the move was handled or
 * does not apply, and the error number when the old file could not be looked
 * at or removed.
 */
static int
su_prune_one(
	const struct su_prune_options *options,
	const char *old_path,
	const char *new_path,
	unsigned *removed)
{
	char old_full[SU_PRUNE_PATH_MAX];
	char new_full[SU_PRUNE_PATH_MAX];
	struct stat old_stat;
	struct stat new_stat;
	int error;

	/* Names both files under the root. */
	error = su_prune_join(old_full, sizeof(old_full), options->root, old_path);
	if (error != 0)
		return error;
	error = su_prune_join(new_full, sizeof(new_full), options->root, new_path);
	if (error != 0)
		return error;

	/* Looks at the old file itself, not at what a link points to. */
	error = lstat(old_full, &old_stat);
	if (error != 0) {
		/* A system that never had the old file has nothing to remove. */
		if (errno == ENOENT || errno == ENOTDIR)
			return 0;
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot examine %s: %s", old_path, strerror(error));
		return error;
	}

	/* Leaves a directory, a device and the like alone: only a file or a link was installed here. */
	if (!S_ISREG(old_stat.st_mode) && !S_ISLNK(old_stat.st_mode))
		return 0;

	/* Looks at the new file, through a link, because a link to nothing is no replacement. */
	error = stat(new_full, &new_stat);
	if (error != 0) {
		/* Keeps the old file while the new one is missing or unreachable. */
		if (errno == ENOENT || errno == ENOTDIR || errno == ELOOP)
			return 0;
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot examine %s: %s", new_path, strerror(error));
		return error;
	}
	if (S_ISDIR(new_stat.st_mode))
		return 0;

	/* Keeps the old file when it is the new one seen through a linked directory. */
	if (su_prune_same_directory(old_full, new_full))
		return 0;

	/* Shows a removal that would happen and stops there. */
	if (options->dry_run) {
		printf("would remove %s (now %s)\n", old_path, new_path);
		(*removed)++;
		return 0;
	}

	/* Removes the old file. */
	error = unlink(old_full);
	if (error != 0) {
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot remove %s: %s", old_path, strerror(error));
		return error;
	}
	(*removed)++;

	/* Records the removal in the system log and for the person who ran the command. */
	syslog(LOG_NOTICE, "sysinst: removed moved file %s (now %s)", old_path, new_path);
	if (!options->quiet)
		printf("sysinst: removed moved file %s (now %s)\n", old_path, new_path);

	/* Succeeded: the old file is gone. */
	return 0;
}

/*
 * Handles each line of the list, which it cuts up in place.
 *
 * Returns 0, or the first error number of a move that could not be handled;
 * the lines after it are handled all the same.  A malformed line is reported
 * and skipped; it does not count as an error because running again would not
 * change it.
 */
static int
su_prune_scan(
	const struct su_prune_options *options,
	char *text,
	unsigned *removed)
{
	char *cursor;
	char *line;
	char *newline;
	char *old_path;
	char *new_path;
	char *separator;
	char *end;
	int first_error;
	int error;

	/* Goes through the list one line at a time. */
	first_error = 0;
	cursor = text;
	while (*cursor != '\0') {
		line = cursor;
		newline = strchr(cursor, '\n');
		if (newline != NULL) {
			*newline = '\0';
			cursor = newline + 1;
		} else {
			cursor = line + strlen(line);
		}

		/* Skips the blank and comment lines. */
		while (*line == ' ' || *line == '\t')
			line++;
		if (*line == '\0' || *line == '#')
			continue;

		/* Cuts the line into the old and the new path. */
		old_path = line;
		separator = strpbrk(line, " \t");
		if (separator == NULL) {
			su_prune_log(options, LOG_WARNING, "sysinst: moved-paths: line without a new path: %s", old_path);
			continue;
		}
		*separator = '\0';
		new_path = separator + 1;
		while (*new_path == ' ' || *new_path == '\t')
			new_path++;
		end = new_path + strlen(new_path);
		while (end > new_path && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
			end--;
			*end = '\0';
		}

		/* Skips a line that is not a pair of plain absolute paths. */
		if (strpbrk(new_path, " \t") != NULL || !su_prune_path_ok(old_path) || !su_prune_path_ok(new_path)) {
			su_prune_log(options, LOG_WARNING, "sysinst: moved-paths: ignored line for %s", old_path);
			continue;
		}

		/* Removes the old copy of this move. */
		error = su_prune_one(options, old_path, new_path, removed);
		if (error != 0 && first_error == 0)
			first_error = error;
	}

	/* Reports the first error of the pass, or that there was none. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: every line was handled. */
	return 0;
}

/* Shows how to run the command. */
static void
su_prune_usage(void)
{
	fprintf(stderr,
	    "usage: sysinst prune-moved [-b] [-f] [-n] [-q] [-r ROOT]\n"
	    "  -b  boot service: log errors, never fail\n"
	    "  -f  scan even when the list is the one of the last pass\n"
	    "  -n  show what would be removed and remove nothing\n"
	    "  -q  do not show the files removed\n"
	    "  -r  work on the system under ROOT\n");
}
