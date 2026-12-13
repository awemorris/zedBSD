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
 * An upgrade keeps an /etc file the person may have edited and writes the
 * release's copy next to it as FILE.etc-new.  A file that names a program at
 * its old path (the desktop session starts /bin/wayland) then fails after the
 * move.  The release also ships a second list, "PATH SHA256" lines, of the
 * stock versions of such files.  When PATH.etc-new exists and PATH is one of
 * the listed stock versions, the person never edited it: it is kept as
 * PATH.etc-old and the release's copy takes its place.  An edited PATH is left
 * with its .etc-new and the pass says so.
 *
 * A release also drops files outright (a package that left the image).  A
 * third list, "PATH SHA256" or "PATH link:TARGET" lines, names every file and
 * link such a package put in the root; one that is still the installed file
 * (same checksum, same link target) is removed, one that changed is kept and
 * reported, and a directory the list names ("PATH dir") is removed once it is
 * empty.  Only the listed directories are touched, never a base directory.
 *
 * An upgrade that finds a file different from the release's copy writes the
 * release's copy as FILE.etc-new, and one that finds it equal writes it all
 * the same.  Every pass first removes each FILE.etc-new that is byte for byte
 * FILE, since nothing is left to merge; that walk of /etc is cheap and bounded,
 * so it runs on every boot, whatever the lists say.
 *
 * It runs at the end of an upgrade and once per boot.  The boot pass must
 * never hold the boot back: in boot mode every failure goes to the system log
 * and the exit status is 0.  The checksum of the two lists together is kept
 * after a pass that had no error, so a boot with the same lists does not scan
 * again.
 */

#include "pkg.h"
#include "sysinst.h"
#include "../common/sha256.h"

#include <dirent.h>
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

/* The longest list of removed files that is read, in bytes; it names every file of a few packages. */
#define SU_PRUNE_REMOVED_MAX	4194304

/* How deep below /etc the search for .etc-new files goes, and how many entries it looks at. */
#define SU_PRUNE_ETC_DEPTH	8
#define SU_PRUNE_ETC_ENTRIES	20000

/* How many .etc-new names of one directory are handled in one pass; the next pass takes the rest. */
#define SU_PRUNE_ETC_NAMES	64

/* The longest name of a directory entry, with its NUL. */
#define SU_PRUNE_NAME_MAX	256

/* The suffix of the release's copy of a configuration file that an upgrade kept back. */
#define SU_PRUNE_ETC_NEW	".etc-new"

/* The longest configuration file that is compared with a stock version, in bytes. */
#define SU_PRUNE_CONFIG_MAX	1048576

/* How many names PATH.etc-old and PATH.etc-old.N give a file that was replaced before. */
#define SU_PRUNE_OLD_NAMES	100

/* The length of a SHA-256 in hexadecimal digits. */
#define SU_PRUNE_HEX_LENGTH	64

/* How deep a directory of the list of obsolete files is searched for what to remove, and the fewest components of a path in that list. */
#define SU_PRUNE_OBSOLETE_DEPTH		8
#define SU_PRUNE_OBSOLETE_COMPONENTS	3

/* The longest line of a package's list of files that is looked at. */
#define SU_PRUNE_MANIFEST_LINE		4096

/*
 * One line of the list of stock configuration files.
 *
 * The strings point into the text of the list, which is cut up in place and
 * outlives the entries.
 */
struct su_prune_config {
	const char *path;	/* the file, absolute, under the root */
	const char *sha256;	/* one stock version of it, 64 lowercase hexadecimal digits */
};

/*
 * What one line of the list of removed files says about its path.
 */
enum su_prune_removed_kind {
	SU_REMOVED_FILE = 0,	/* a regular file with this checksum */
	SU_REMOVED_LINK,	/* a symbolic link with this target */
	SU_REMOVED_DIR		/* a directory that goes once it is empty */
};

/*
 * One line of the list of removed files.
 *
 * The strings point into the text of the list, which is cut up in place and
 * outlives the entries.
 */
struct su_prune_removed {
	const char *path;	/* the path, absolute, under the root */
	const char *value;	/* the checksum or the link target; NULL for a directory */
	int kind;		/* one of enum su_prune_removed_kind */
};

/*
 * What a line of the list of obsolete files says is to go.  The first three are
 * those of the list of removed files; ANY is a file or link whatever it holds,
 * and TREE is a directory with everything in it.
 */
enum su_prune_obsolete_kind {
	SU_OBSOLETE_FILE = 0,
	SU_OBSOLETE_LINK,
	SU_OBSOLETE_DIR,
	SU_OBSOLETE_ANY,
	SU_OBSOLETE_TREE
};

static int su_prune_obsolete_scan(const struct su_prune_options *options, char *text, unsigned *removed, int *understood);
static int su_prune_obsolete_one(const struct su_prune_options *options, int kind, const char *path, const char *value, unsigned *removed);
static int su_prune_obsolete_tree(const struct su_prune_options *options, const char *full, int depth);
static int su_prune_obsolete_path_ok(const char *path);
static int su_prune_obsolete_condition(const struct su_prune_options *options, const char *condition);
static int su_prune_manifest_lists(const struct su_prune_options *options, const char *path, int tree);
static void su_prune_log(const struct su_prune_options *options, int priority, const char *format, ...) __attribute__((format(printf, 3, 4)));
static int su_prune_join(char *out, size_t cap, const char *root, const char *path);
static int su_prune_path_ok(const char *path);
static int su_prune_read_list(const char *root, const char *list, size_t limit, char **text_out, size_t *length_out);
static int su_prune_read_optional(const struct su_prune_options *options, const char *list, size_t limit, char **text_out, size_t *length_out);
static int su_prune_stamp_matches(const char *root, const char *hex);
static int su_prune_stamp_write(const char *root, const char *hex);
static int su_prune_same_directory(const char *old_full, const char *new_full);
static int su_prune_one(const struct su_prune_options *options, const char *old_path, const char *new_path, unsigned *removed);
static int su_prune_scan(const struct su_prune_options *options, char *text, unsigned *removed);
static int su_prune_hex_ok(const char *text);
static int su_prune_config_parse(const struct su_prune_options *options, char *text, struct su_prune_config *entries, size_t *count_out);
static int su_prune_config_old_name(const struct su_prune_options *options, const char *path, char *old_full, size_t cap, int *number_out);
static int su_prune_config_one(const struct su_prune_options *options, const struct su_prune_config *entries, size_t count, size_t index, unsigned *replaced);
static int su_prune_config_scan(const struct su_prune_options *options, char *text, unsigned *replaced);
static int su_prune_etc_new_scan(const struct su_prune_options *options, unsigned *removed);
static int su_prune_same_content(const char *first, const char *second, int *same_out);
static int su_prune_etc_new_one(const struct su_prune_options *options, const char *directory, const char *name, unsigned *removed);
static int su_prune_etc_new_walk(const struct su_prune_options *options, const char *directory, int depth, unsigned *visited, unsigned *removed);
static int su_prune_removed_parse(const struct su_prune_options *options, char *text, struct su_prune_removed *entries, size_t *count_out);
static int su_prune_removed_compare(const void *first, const void *second);
static int su_prune_removed_one(const struct su_prune_options *options, const struct su_prune_removed *entries, size_t count, size_t index, unsigned *removed);
static int su_prune_removed_dir(const struct su_prune_options *options, const char *path);
static int su_prune_removed_scan(const struct su_prune_options *options, char *text, unsigned *removed);
static void su_prune_report(const struct su_prune_options *options, unsigned identical, int pass, unsigned moved, unsigned replaced, unsigned gone);
static void su_prune_usage(void);

/*
 * Removes the old copies of the moved files of a system.
 *
 * The lists are read from the system under options->root.  Returns 0 when the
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
	char *config_text;
	char *removed_text;
	char *obsolete_text;
	size_t length;
	size_t config_length;
	size_t removed_length;
	size_t obsolete_length;
	unsigned identical;
	unsigned removed;
	unsigned replaced;
	unsigned gone;
	int etc_error;
	int error;
	int matches;
	int scan_error;
	int config_error;
	int removed_error;
	int obsolete_error;
	int understood;

	/*
	 * Removes the .etc-new files that equal their file.  This is not behind the
	 * checksum below: an upgrade leaves new ones without changing a list.
	 */
	identical = 0U;
	etc_error = su_prune_etc_new_scan(options, &identical);

	/* Reads the list of the moved files. */
	error = su_prune_read_list(options->root, SYSINST_MOVED_LIST, SU_PRUNE_LIST_MAX, &text, &length);
	if (error != 0) {
		su_prune_log(options, LOG_WARNING, "sysinst: cannot read %s: %s", SYSINST_MOVED_LIST, strerror(error));
		su_prune_report(options, identical, 0, 0U, 0U, 0U);
		return error;
	}

	/* Reads the list of the stock configuration files; a release without one has none to replace. */
	error = su_prune_read_optional(options, SYSINST_MOVED_CONFIGS, SU_PRUNE_LIST_MAX, &config_text, &config_length);
	if (error != 0) {
		free(text);
		su_prune_report(options, identical, 0, 0U, 0U, 0U);
		return error;
	}

	/* Reads the list of the removed files; a release without one drops none. */
	error = su_prune_read_optional(options, SYSINST_REMOVED_LIST, SU_PRUNE_REMOVED_MAX, &removed_text, &removed_length);
	if (error != 0) {
		free(text);
		free(config_text);
		su_prune_report(options, identical, 0, 0U, 0U, 0U);
		return error;
	}

	/* Reads the list of the obsolete files; a release without one has none. */
	error = su_prune_read_optional(options, SYSINST_OBSOLETE_LIST, SU_PRUNE_REMOVED_MAX, &obsolete_text, &obsolete_length);
	if (error != 0) {
		free(text);
		free(config_text);
		free(removed_text);
		su_prune_report(options, identical, 0, 0U, 0U, 0U);
		return error;
	}

	/* Computes the checksum that tells whether these lists were scanned before. */
	command_sha256_init(&context);
	error = command_sha256_update(&context, (const uint8_t *)text, length);
	if (error == 0)
		error = command_sha256_update(&context, (const uint8_t *)config_text, config_length);
	if (error == 0)
		error = command_sha256_update(&context, (const uint8_t *)removed_text, removed_length);
	if (error == 0)
		error = command_sha256_update(&context, (const uint8_t *)obsolete_text, obsolete_length);
	if (error != 0) {
		free(text);
		free(config_text);
		free(removed_text);
		free(obsolete_text);
		su_prune_log(options, LOG_ERR, "sysinst: cannot checksum %s", SYSINST_MOVED_LIST);
		return EOVERFLOW;
	}
	command_sha256_final(&context, sha);
	su_records_hex(sha, hex);

	/* Leaves a system alone whose lists are the ones of the last complete pass. */
	if (!options->force && !options->dry_run) {
		matches = su_prune_stamp_matches(options->root, hex);
		if (matches != 0) {
			free(text);
			free(config_text);
			free(removed_text);
			free(obsolete_text);
			su_prune_report(options, identical, 0, 0U, 0U, 0U);

			/* Succeeded unless the walk of /etc failed. */
			return etc_error;
		}
	}

	/* Removes the old copy of each move, drops the removed files, then replaces the configuration files that were never edited. */
	removed = 0U;
	replaced = 0U;
	gone = 0U;
	scan_error = su_prune_scan(options, text, &removed);
	removed_error = su_prune_removed_scan(options, removed_text, &gone);
	understood = 1;
	obsolete_error = su_prune_obsolete_scan(options, obsolete_text, &gone, &understood);
	config_error = su_prune_config_scan(options, config_text, &replaced);
	free(text);
	free(config_text);
	free(removed_text);
	free(obsolete_text);
	if (scan_error == 0)
		scan_error = removed_error;
	if (scan_error == 0)
		scan_error = obsolete_error;
	if (scan_error == 0)
		scan_error = config_error;
	if (scan_error == 0)
		scan_error = etc_error;

	/* Reports how many files went, unless the pass was silent. */
	su_prune_report(options, identical, 1, removed, replaced, gone);

	/* Leaves the checksum unrecorded after an error, so the next pass looks again. */
	if (scan_error != 0)
		return scan_error;

	/* A list of a kind this program does not know is left for a newer one: its checksum is not recorded. */
	if (!understood)
		return 0;

	/* Records the checksum of lists that were scanned completely. */
	if (!options->dry_run) {
		error = su_prune_stamp_write(options->root, hex);
		if (error != 0) {
			su_prune_log(options, LOG_WARNING, "sysinst: cannot record %s: %s", SYSINST_MOVED_STAMP, strerror(error));
			return error;
		}
	}

	/* Succeeded: every line of the lists was handled. */
	return 0;
}

/*
 * Removes the obsolete files that the list names and that apply to the system
 * as it is now.
 *
 * Some lines of the list depend on which packages are installed, so the list
 * is looked at again whenever a package is installed or removed, apart from
 * the pass of the lists as a whole.  The checksum of the lists is not touched.
 * Returns 0 when every line was handled (or the system has no list), and an
 * error number when a path could not be.
 */
int
su_prune_obsolete(const struct su_prune_options *options)
{
	char *text;
	size_t length;
	unsigned removed;
	int understood;
	int error;

	/* Reads the list; a system without one has nothing to do. */
	error = su_prune_read_optional(options, SYSINST_OBSOLETE_LIST, SU_PRUNE_REMOVED_MAX, &text, &length);
	if (error != 0)
		return error;

	/* Handles its lines. */
	removed = 0U;
	understood = 1;
	error = su_prune_obsolete_scan(options, text, &removed, &understood);
	free(text);

	/* Reports whether every line was handled. */
	return error;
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
	int root_fd;
	int error;
	int i;

	memset(&options, 0, sizeof(options));
	options.root = su_prune_root();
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

	/* The boot service sees whether the kernel that was put in place has started, before anything else. */
	if (options.boot && !have_root) {
		root_fd = open(su_root(), O_RDONLY | O_DIRECTORY);
		if (root_fd >= 0) {
			su_kernel_check_booted(root_fd);
			close(root_fd);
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
 * Reads a list of the release (under the root) into a new buffer that ends in a NUL.
 *
 * The list may be `limit` bytes long at most.  Returns 0 with the buffer and
 * its length (to be freed by the caller), or an error number.  A list with a
 * NUL byte in it is refused.
 */
static int
su_prune_read_list(
	const char *root,
	const char *list,
	size_t limit,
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
	error = su_prune_join(path, sizeof(path), root, list);
	if (error != 0)
		return error;

	/* Opens the list. */
	fd = open(path, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return errno;

	/* Makes the buffer, one byte larger than the longest list, for the NUL and for the test of the size. */
	text = malloc(limit + 1U);
	if (text == NULL) {
		close(fd);
		return ENOMEM;
	}

	/* Reads the whole list. */
	length = 0U;
	for (;;) {
		got = read(fd, text + length, (limit + 1U) - length);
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
		if (length > limit) {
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

/*
 * Reads a list that a release may leave out.
 *
 * A list that is not there reads as an empty text; any other failure is
 * reported to the log and returned.
 */
static int
su_prune_read_optional(
	const struct su_prune_options *options,
	const char *list,
	size_t limit,
	char **text_out,
	size_t *length_out)
{
	char *text;
	int error;

	/* Reads the list. */
	error = su_prune_read_list(options->root, list, limit, text_out, length_out);
	if (error == 0)
		return 0;

	/* Reports a list that cannot be read, though it is there. */
	if (error != ENOENT) {
		su_prune_log(options, LOG_WARNING, "sysinst: cannot read %s: %s", list, strerror(error));
		return error;
	}

	/* Makes the empty text of a release without the list. */
	text = malloc(1U);
	if (text == NULL)
		return ENOMEM;
	text[0] = '\0';
	*text_out = text;
	*length_out = 0U;

	/* Succeeded: the release has no such list. */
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

/* Tells whether a text is 64 lowercase hexadecimal digits; 1 when it is. */
static int
su_prune_hex_ok(
	const char *text)
{
	size_t i;

	/* Takes the digits one at a time. */
	for (i = 0U; i < SU_PRUNE_HEX_LENGTH; i++) {
		if (text[i] >= '0' && text[i] <= '9')
			continue;
		if (text[i] >= 'a' && text[i] <= 'f')
			continue;
		return 0;
	}

	/* Refuses a text that goes on after the digits. */
	if (text[SU_PRUNE_HEX_LENGTH] != '\0')
		return 0;

	/* Succeeded: the text is a checksum. */
	return 1;
}

/*
 * Cuts the lines of the list of stock configuration files into entries.
 *
 * The entries point into the text, which is cut up in place.  A line that is
 * not a path and a checksum is reported and skipped.  The array has room for
 * one entry per line.  Returns 0 with the number of entries.
 */
static int
su_prune_config_parse(
	const struct su_prune_options *options,
	char *text,
	struct su_prune_config *entries,
	size_t *count_out)
{
	char *cursor;
	char *line;
	char *newline;
	char *path;
	char *sha256;
	char *separator;
	char *end;
	size_t count;

	/* Goes through the list one line at a time. */
	count = 0U;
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

		/* Cuts the line into the path and the checksum. */
		path = line;
		separator = strpbrk(line, " \t");
		if (separator == NULL) {
			su_prune_log(options, LOG_WARNING, "sysinst: moved-configs: line without a checksum: %s", path);
			continue;
		}
		*separator = '\0';
		sha256 = separator + 1;
		while (*sha256 == ' ' || *sha256 == '\t')
			sha256++;
		end = sha256 + strlen(sha256);
		while (end > sha256 && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
			end--;
			*end = '\0';
		}

		/* Skips a line that is not an absolute path and a checksum. */
		if (!su_prune_path_ok(path) || !su_prune_hex_ok(sha256)) {
			su_prune_log(options, LOG_WARNING, "sysinst: moved-configs: ignored line for %s", path);
			continue;
		}

		/* Keeps the entry. */
		entries[count].path = path;
		entries[count].sha256 = sha256;
		count++;
	}

	/* Succeeded: the entries are ready. */
	*count_out = count;
	return 0;
}

/*
 * Finds the first name of the old copy of a file that nothing uses.
 *
 * The names are PATH.etc-old, PATH.etc-old.1, PATH.etc-old.2 and so on, so an
 * old copy of an earlier upgrade is never overwritten.  Returns 0 with the
 * full name and the number (0 for the first name), or an error number.
 */
static int
su_prune_config_old_name(
	const struct su_prune_options *options,
	const char *path,
	char *old_full,
	size_t cap,
	int *number_out)
{
	char full[SU_PRUNE_PATH_MAX];
	struct stat old_stat;
	int number;
	int written;
	int error;

	/* Names the file under the root. */
	error = su_prune_join(full, sizeof(full), options->root, path);
	if (error != 0)
		return error;

	/* Tries each name until one is free. */
	for (number = 0; number < SU_PRUNE_OLD_NAMES; number++) {
		if (number == 0)
			written = snprintf(old_full, cap, "%s.etc-old", full);
		else
			written = snprintf(old_full, cap, "%s.etc-old.%d", full, number);
		if (written < 0 || (size_t)written >= cap)
			return ENAMETOOLONG;

		/* A name that is not there is free. */
		if (lstat(old_full, &old_stat) != 0) {
			if (errno == ENOENT) {
				*number_out = number;
				return 0;
			}
			return errno;
		}
	}

	/* Gives up: a hundred old copies are enough. */
	return EEXIST;
}

/*
 * Replaces one configuration file with the release's copy when it is unedited.
 *
 * Every entry with the same path is a stock version of it; the entries before
 * `index` were handled with the first one, so only the first of a path works.
 * Counts a replacement in *replaced.  Returns 0 when the file was handled or
 * does not apply, and the error number when it could not be.
 */
static int
su_prune_config_one(
	const struct su_prune_options *options,
	const struct su_prune_config *entries,
	size_t count,
	size_t index,
	unsigned *replaced)
{
	char full[SU_PRUNE_PATH_MAX];
	char new_full[SU_PRUNE_PATH_MAX];
	char old_full[SU_PRUNE_PATH_MAX];
	const char *path;
	uint8_t sha[32];
	char hex[65];
	struct stat file_stat;
	struct stat new_stat;
	size_t i;
	int number;
	int same;
	int stock;
	int error;

	/* Leaves the path alone when an entry before this one has it. */
	path = entries[index].path;
	for (i = 0U; i < index; i++) {
		if (strcmp(entries[i].path, path) == 0)
			return 0;
	}

	/* Names the file and the release's copy under the root. */
	error = su_prune_join(full, sizeof(full), options->root, path);
	if (error != 0)
		return error;
	error = snprintf(new_full, sizeof(new_full), "%s.etc-new", full);
	if (error < 0 || (size_t)error >= sizeof(new_full))
		return ENAMETOOLONG;

	/* Looks at the release's copy; an upgrade that kept nothing back has none. */
	if (lstat(new_full, &new_stat) != 0) {
		if (errno == ENOENT || errno == ENOTDIR)
			return 0;
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot examine %s.etc-new: %s", path, strerror(error));
		return error;
	}

	/* Leaves a copy that is not a plain file alone. */
	if (!S_ISREG(new_stat.st_mode))
		return 0;

	/* Looks at the file; one the person removed stays removed. */
	if (lstat(full, &file_stat) != 0) {
		if (errno == ENOENT || errno == ENOTDIR)
			return 0;
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot examine %s: %s", path, strerror(error));
		return error;
	}

	/* Leaves a file that already is the release's copy: there is nothing to replace or to merge. */
	if (S_ISREG(file_stat.st_mode) && file_stat.st_size == new_stat.st_size && file_stat.st_size <= SU_PRUNE_CONFIG_MAX) {
		error = su_prune_same_content(full, new_full, &same);
		if (error != 0) {
			su_prune_log(options, LOG_ERR, "sysinst: cannot compare %s: %s", path, strerror(error));
			return error;
		}
		if (same)
			return 0;
	}

	/* Takes a file that is not a small plain file for an edited one. */
	stock = 0;
	if (S_ISREG(file_stat.st_mode) && file_stat.st_size <= SU_PRUNE_CONFIG_MAX) {
		/* Computes the checksum of the file. */
		error = su_records_sha256_file(AT_FDCWD, full, sha);
		if (error != 0) {
			su_prune_log(options, LOG_ERR, "sysinst: cannot read %s: %s", path, strerror(error));
			return error;
		}
		su_records_hex(sha, hex);

		/* Compares it with each stock version of the file. */
		for (i = 0U; i < count; i++) {
			if (strcmp(entries[i].path, path) == 0 && strcmp(entries[i].sha256, hex) == 0)
				stock = 1;
		}
	}

	/* Keeps a file that was edited, and tells the person to merge the release's copy. */
	if (!stock) {
		if (options->dry_run)
			printf("config %s was edited; merge %s.etc-new by hand\n", path, path);
		else
			su_prune_log(options, LOG_WARNING, "sysinst: config %s was edited; merge %s.etc-new by hand", path, path);
		return 0;
	}

	/* Chooses the name the old copy is kept under. */
	error = su_prune_config_old_name(options, path, old_full, sizeof(old_full), &number);
	if (error != 0) {
		su_prune_log(options, LOG_ERR, "sysinst: cannot name the old copy of %s: %s", path, strerror(error));
		return error;
	}

	/* Shows a replacement that would happen and stops there. */
	if (options->dry_run) {
		if (number == 0)
			printf("would replace config %s (old kept as %s.etc-old)\n", path, path);
		else
			printf("would replace config %s (old kept as %s.etc-old.%d)\n", path, path, number);
		(*replaced)++;
		return 0;
	}

	/* Keeps the old file under its new name; the link leaves the file in place until the release's copy takes over. */
	if (link(full, old_full) != 0) {
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot keep the old copy of %s: %s", path, strerror(error));
		return error;
	}

	/* Puts the release's copy in place of the file, in one step. */
	if (rename(new_full, full) != 0) {
		error = errno;
		unlink(old_full);
		su_prune_log(options, LOG_ERR, "sysinst: cannot replace %s: %s", path, strerror(error));
		return error;
	}
	(*replaced)++;

	/* Records the replacement in the system log and for the person who ran the command. */
	if (number == 0) {
		syslog(LOG_NOTICE, "sysinst: replaced unedited config %s with the release's version (old kept as %s.etc-old)", path, path);
		if (!options->quiet)
			printf("sysinst: replaced unedited config %s with the release's version (old kept as %s.etc-old)\n", path, path);
	} else {
		syslog(LOG_NOTICE, "sysinst: replaced unedited config %s with the release's version (old kept as %s.etc-old.%d)", path, path, number);
		if (!options->quiet)
			printf("sysinst: replaced unedited config %s with the release's version (old kept as %s.etc-old.%d)\n", path, path, number);
	}

	/* Succeeded: the release's copy is in place. */
	return 0;
}

/*
 * Handles each line of the list of stock configuration files, which it cuts up in place.
 *
 * Returns 0, or the first error number of a file that could not be handled;
 * the files after it are handled all the same.
 */
static int
su_prune_config_scan(
	const struct su_prune_options *options,
	char *text,
	unsigned *replaced)
{
	struct su_prune_config *entries;
	const char *cursor;
	size_t lines;
	size_t count;
	size_t i;
	int first_error;
	int error;

	/* Counts the lines, which is the most entries there can be. */
	lines = 1U;
	for (cursor = text; *cursor != '\0'; cursor++) {
		if (*cursor == '\n')
			lines++;
	}

	/* Makes room for the entries. */
	entries = calloc(lines, sizeof(*entries));
	if (entries == NULL)
		return ENOMEM;

	/* Reads the entries. */
	error = su_prune_config_parse(options, text, entries, &count);
	if (error != 0) {
		free(entries);
		return error;
	}

	/* Handles each file of the list. */
	first_error = 0;
	for (i = 0U; i < count; i++) {
		error = su_prune_config_one(options, entries, count, i, replaced);
		if (error != 0 && first_error == 0)
			first_error = error;
	}
	free(entries);

	/* Reports the first error of the pass, or that there was none. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: every file was handled. */
	return 0;
}

/*
 * Tells whether two files hold the same bytes, by their checksums.
 *
 * Returns 0 with *same_out set to 1 or 0, or the error number of the file that
 * could not be read.
 */
static int
su_prune_same_content(
	const char *first,
	const char *second,
	int *same_out)
{
	uint8_t first_sha[32];
	uint8_t second_sha[32];
	int error;

	/* Computes the checksum of each file. */
	error = su_records_sha256_file(AT_FDCWD, first, first_sha);
	if (error != 0)
		return error;
	error = su_records_sha256_file(AT_FDCWD, second, second_sha);
	if (error != 0)
		return error;

	/* Compares the checksums. */
	*same_out = 0;
	if (memcmp(first_sha, second_sha, sizeof(first_sha)) == 0)
		*same_out = 1;

	/* Succeeded: the answer is in *same_out. */
	return 0;
}

/*
 * Removes one FILE.etc-new when it equals FILE.
 *
 * `directory` is the full path of the directory and `name` the name of the
 * .etc-new file in it.  Counts a removal in *removed.  Returns 0 when the file
 * was handled or does not apply, and the error number when it could not be.
 */
static int
su_prune_etc_new_one(
	const struct su_prune_options *options,
	const char *directory,
	const char *name,
	unsigned *removed)
{
	char new_full[SU_PRUNE_PATH_MAX];
	char file_full[SU_PRUNE_PATH_MAX];
	struct stat new_stat;
	struct stat file_stat;
	size_t length;
	int same;
	int written;
	int error;

	/* Names the release's copy and the file it belongs to. */
	written = snprintf(new_full, sizeof(new_full), "%s/%s", directory, name);
	if (written < 0 || (size_t)written >= sizeof(new_full))
		return 0;
	length = strlen(new_full) - strlen(SU_PRUNE_ETC_NEW);
	memcpy(file_full, new_full, length);
	file_full[length] = '\0';

	/* Looks at the release's copy; only a plain file of a size worth comparing is one. */
	if (lstat(new_full, &new_stat) != 0)
		return 0;
	if (!S_ISREG(new_stat.st_mode))
		return 0;
	if (new_stat.st_size > SU_PRUNE_CONFIG_MAX)
		return 0;

	/* Looks at the file; a file that is gone, a link or a directory has nothing to be equal to. */
	if (lstat(file_full, &file_stat) != 0)
		return 0;
	if (!S_ISREG(file_stat.st_mode))
		return 0;
	if (file_stat.st_size != new_stat.st_size)
		return 0;

	/* Compares the two files. */
	error = su_prune_same_content(file_full, new_full, &same);
	if (error != 0) {
		su_prune_log(options, LOG_ERR, "sysinst: cannot compare %s: %s", new_full + strlen(options->root), strerror(error));
		return error;
	}

	/* Leaves a copy that differs: the person has to merge it. */
	if (!same)
		return 0;

	/* Shows a removal that would happen and stops there. */
	if (options->dry_run) {
		printf("would remove %s (same as %s)\n", new_full + strlen(options->root), file_full + strlen(options->root));
		(*removed)++;
		return 0;
	}

	/* Removes the copy that adds nothing. */
	error = unlink(new_full);
	if (error != 0) {
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot remove %s: %s", new_full + strlen(options->root), strerror(error));
		return error;
	}
	(*removed)++;

	/* Succeeded: the copy is gone, and nothing was said about it. */
	return 0;
}

/*
 * Looks for .etc-new files in a directory and below it.
 *
 * The walk stops at SU_PRUNE_ETC_DEPTH levels and at SU_PRUNE_ETC_ENTRIES
 * entries, and never follows a symbolic link.  The names are collected first
 * and handled after the directory is closed, so the removals do not disturb
 * the reading of it.  Returns 0, or the first error number.
 */
static int
su_prune_etc_new_walk(
	const struct su_prune_options *options,
	const char *directory,
	int depth,
	unsigned *visited,
	unsigned *removed)
{
	char child[SU_PRUNE_PATH_MAX];
	DIR *handle;
	struct dirent *entry;
	struct stat child_stat;
	char *names;
	size_t name_count;
	size_t suffix_length;
	size_t length;
	size_t i;
	int written;
	int first_error;
	int error;

	/* Opens the directory; one that is not there has nothing to remove. */
	handle = opendir(directory);
	if (handle == NULL) {
		if (errno == ENOENT || errno == ENOTDIR)
			return 0;
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot read %s: %s", directory + strlen(options->root), strerror(error));
		return error;
	}

	/* Makes room for the names that are handled after the directory is closed. */
	names = malloc((size_t)SU_PRUNE_ETC_NAMES * SU_PRUNE_NAME_MAX);
	if (names == NULL) {
		closedir(handle);
		return ENOMEM;
	}

	/* Goes through the entries: subdirectories are searched, .etc-new names are collected. */
	first_error = 0;
	name_count = 0U;
	suffix_length = strlen(SU_PRUNE_ETC_NEW);
	for (entry = readdir(handle);
	     entry != NULL;
	     entry = readdir(handle)) {
		/* Skips the directory itself and its parent. */
		if (strcmp(entry->d_name, ".") == 0)
			continue;
		if (strcmp(entry->d_name, "..") == 0)
			continue;

		/* Stops at the largest number of entries a pass looks at. */
		if (*visited >= SU_PRUNE_ETC_ENTRIES) {
			su_prune_log(options, LOG_WARNING, "sysinst: too many entries under /etc; looked at %u", *visited);
			break;
		}
		(*visited)++;

		/* Names the entry. */
		written = snprintf(child, sizeof(child), "%s/%s", directory, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(child))
			continue;

		/* Looks at the entry itself, so that a symbolic link is neither followed nor taken for a file. */
		if (lstat(child, &child_stat) != 0)
			continue;

		/* Searches a subdirectory, down to the deepest level. */
		if (S_ISDIR(child_stat.st_mode)) {
			if (depth < SU_PRUNE_ETC_DEPTH) {
				error = su_prune_etc_new_walk(options, child, depth + 1, visited, removed);
				if (error != 0 && first_error == 0)
					first_error = error;
			}
			continue;
		}

		/* Collects the name of a plain file that ends in .etc-new. */
		if (!S_ISREG(child_stat.st_mode))
			continue;
		length = strlen(entry->d_name);
		if (length <= suffix_length)
			continue;
		if (strcmp(entry->d_name + length - suffix_length, SU_PRUNE_ETC_NEW) != 0)
			continue;
		if (length >= SU_PRUNE_NAME_MAX)
			continue;
		if (name_count >= SU_PRUNE_ETC_NAMES)
			continue;
		memcpy(names + name_count * SU_PRUNE_NAME_MAX, entry->d_name, length + 1U);
		name_count++;
	}
	closedir(handle);

	/* Removes the collected .etc-new files that equal their file. */
	for (i = 0U; i < name_count; i++) {
		error = su_prune_etc_new_one(options, directory, names + i * SU_PRUNE_NAME_MAX, removed);
		if (error != 0 && first_error == 0)
			first_error = error;
	}
	free(names);

	/* Reports the first error of the directory, or that there was none. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: every candidate of the directory was handled. */
	return 0;
}

/*
 * Removes every .etc-new file under /etc that equals its file.
 *
 * An upgrade writes the release's copy of a configuration file next to the
 * file even when the two are the same; nothing is left to merge, and the
 * leftover would only invite a person to look.  Counts the removals in
 * *removed.  Returns 0, or the first error number.
 */
static int
su_prune_etc_new_scan(
	const struct su_prune_options *options,
	unsigned *removed)
{
	char etc[SU_PRUNE_PATH_MAX];
	unsigned visited;
	int error;

	/* Names /etc of the system. */
	error = su_prune_join(etc, sizeof(etc), options->root, "/etc");
	if (error != 0)
		return error;

	/* Walks /etc. */
	visited = 0U;
	error = su_prune_etc_new_walk(options, etc, 1, &visited, removed);
	if (error != 0)
		return error;

	/* Succeeded: every .etc-new that equals its file is gone. */
	return 0;
}

/*
 * Cuts the lines of the list of removed files into entries.
 *
 * The entries point into the text, which is cut up in place.  A line that is
 * not an absolute path and one of a checksum, "link:TARGET" and "dir" is
 * reported and skipped.  The array has room for one entry per line.  Returns 0
 * with the number of entries.
 */
static int
su_prune_removed_parse(
	const struct su_prune_options *options,
	char *text,
	struct su_prune_removed *entries,
	size_t *count_out)
{
	char *cursor;
	char *line;
	char *newline;
	char *path;
	char *value;
	char *separator;
	char *end;
	size_t count;
	int kind;

	/* Goes through the list one line at a time. */
	count = 0U;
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

		/* Cuts the line into the path and the value. */
		path = line;
		separator = strpbrk(line, " \t");
		if (separator == NULL) {
			su_prune_log(options, LOG_WARNING, "sysinst: removed-files: line without a value: %s", path);
			continue;
		}
		*separator = '\0';
		value = separator + 1;
		while (*value == ' ' || *value == '\t')
			value++;
		end = value + strlen(value);
		while (end > value && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
			end--;
			*end = '\0';
		}

		/* Tells what the value says about the path. */
		kind = -1;
		if (strcmp(value, "dir") == 0) {
			kind = SU_REMOVED_DIR;
		} else if (strncmp(value, "link:", 5U) == 0 && value[5] != '\0' && strpbrk(value, " \t") == NULL) {
			kind = SU_REMOVED_LINK;
			value += 5;
		} else if (su_prune_hex_ok(value)) {
			kind = SU_REMOVED_FILE;
		}

		/* Skips a line that is not a path and a value of those kinds. */
		if (kind < 0 || !su_prune_path_ok(path) || strcmp(path, "/") == 0) {
			su_prune_log(options, LOG_WARNING, "sysinst: removed-files: ignored line for %s", path);
			continue;
		}

		/* Keeps the entry. */
		entries[count].path = path;
		entries[count].value = value;
		entries[count].kind = kind;
		if (kind == SU_REMOVED_DIR)
			entries[count].value = NULL;
		count++;
	}

	/* Succeeded: the entries are ready. */
	*count_out = count;
	return 0;
}

/* Orders the entries of the list of removed files by path, then by kind, then by value. */
static int
su_prune_removed_compare(
	const void *first,
	const void *second)
{
	const struct su_prune_removed *left;
	const struct su_prune_removed *right;
	int order;

	/* Orders by path. */
	left = first;
	right = second;
	order = strcmp(left->path, right->path);
	if (order != 0)
		return order;

	/* Orders by kind. */
	if (left->kind != right->kind)
		return left->kind - right->kind;

	/* A directory has no value to order by. */
	if (left->value == NULL || right->value == NULL)
		return 0;

	/* Orders by value. */
	order = strcmp(left->value, right->value);

	/* Reports how the two lines order. */
	return order;
}

/*
 * Removes one file or link of the list when it is still the installed one.
 *
 * The entries are sorted, so every line of a path is next to the others, and
 * only the first line of a path works.  A file that is there but is not one of
 * the listed versions was changed by the person, and stays.  Counts a removal
 * in *removed.  Returns 0 when the path was handled or does not apply, and the
 * error number when it could not be.
 */
static int
su_prune_removed_one(
	const struct su_prune_options *options,
	const struct su_prune_removed *entries,
	size_t count,
	size_t index,
	unsigned *removed)
{
	char full[SU_PRUNE_PATH_MAX];
	char target[SU_PRUNE_PATH_MAX];
	const char *path;
	struct stat file_stat;
	uint8_t sha[32];
	char hex[65];
	ssize_t length;
	size_t i;
	int listed;
	int matched;
	int error;

	/* Leaves a directory to the later pass, and a path that an entry before this one has handled. */
	path = entries[index].path;
	if (entries[index].kind == SU_REMOVED_DIR)
		return 0;
	if (index > 0U && strcmp(entries[index - 1U].path, path) == 0 && entries[index - 1U].kind != SU_REMOVED_DIR)
		return 0;

	/* Names the path under the root. */
	error = su_prune_join(full, sizeof(full), options->root, path);
	if (error != 0)
		return error;

	/* Looks at the path itself, not at what a link points to. */
	if (lstat(full, &file_stat) != 0) {
		/* A system that never had the file has nothing to remove. */
		if (errno == ENOENT || errno == ENOTDIR)
			return 0;
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot examine %s: %s", path, strerror(error));
		return error;
	}

	/* Compares a regular file with each listed version of it. */
	matched = 0;
	if (S_ISREG(file_stat.st_mode)) {
		/* Computes the checksum, once, when the path has a listed file version. */
		listed = 0;
		for (i = index;
		     i < count && strcmp(entries[i].path, path) == 0;
		     i++) {
			if (entries[i].kind == SU_REMOVED_FILE)
				listed = 1;
		}
		if (listed) {
			error = su_records_sha256_file(AT_FDCWD, full, sha);
			if (error != 0) {
				su_prune_log(options, LOG_ERR, "sysinst: cannot read %s: %s", path, strerror(error));
				return error;
			}
			su_records_hex(sha, hex);

			/* Looks for the checksum among the listed versions. */
			for (i = index;
			     i < count && strcmp(entries[i].path, path) == 0;
			     i++) {
				if (entries[i].kind == SU_REMOVED_FILE && strcmp(entries[i].value, hex) == 0)
					matched = 1;
			}
		}
	} else if (S_ISLNK(file_stat.st_mode)) {
		/* Reads where the link points. */
		length = readlink(full, target, sizeof(target) - 1U);
		if (length < 0) {
			error = errno;
			su_prune_log(options, LOG_ERR, "sysinst: cannot read link %s: %s", path, strerror(error));
			return error;
		}
		target[length] = '\0';

		/* Looks for the target among the listed ones. */
		for (i = index;
		     i < count && strcmp(entries[i].path, path) == 0;
		     i++) {
			if (entries[i].kind == SU_REMOVED_LINK && strcmp(entries[i].value, target) == 0)
				matched = 1;
		}
	}

	/* Keeps what is there but is not the file that was installed, and says so. */
	if (!matched) {
		if (options->dry_run) {
			printf("would keep %s: changed since install\n", path);
		} else {
			syslog(LOG_NOTICE, "sysinst: kept %s: changed since install", path);
			if (!options->quiet)
				printf("sysinst: kept %s: changed since install\n", path);
		}
		return 0;
	}

	/* Shows a removal that would happen and stops there. */
	if (options->dry_run) {
		printf("would remove %s (no longer in the release)\n", path);
		(*removed)++;
		return 0;
	}

	/* Removes the file or the link. */
	error = unlink(full);
	if (error != 0) {
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot remove %s: %s", path, strerror(error));
		return error;
	}
	(*removed)++;

	/* Records the removal in the system log and for the person who ran the command. */
	syslog(LOG_NOTICE, "sysinst: removed file %s no longer in the release", path);
	if (!options->quiet)
		printf("sysinst: removed file %s no longer in the release\n", path);

	/* Succeeded: the installed file is gone. */
	return 0;
}

/*
 * Removes one directory of the list when nothing is left in it.
 *
 * A directory that is not empty, is not there or is not a directory stays, and
 * a pass that only shows its work cannot tell which will be empty, so it names
 * the ones that are empty already.  Returns 0 when the path was handled or
 * does not apply, and the error number when it could not be.
 */
static int
su_prune_removed_dir(
	const struct su_prune_options *options,
	const char *path)
{
	char full[SU_PRUNE_PATH_MAX];
	struct stat dir_stat;
	DIR *handle;
	struct dirent *entry;
	int empty;
	int error;

	/* Names the directory under the root. */
	error = su_prune_join(full, sizeof(full), options->root, path);
	if (error != 0)
		return error;

	/* Looks at the path itself; a link to a directory is not the directory that was made. */
	if (lstat(full, &dir_stat) != 0) {
		if (errno == ENOENT || errno == ENOTDIR)
			return 0;
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot examine %s: %s", path, strerror(error));
		return error;
	}
	if (!S_ISDIR(dir_stat.st_mode))
		return 0;

	/* Shows a removal that would happen: only a directory that is empty now. */
	if (options->dry_run) {
		handle = opendir(full);
		if (handle == NULL)
			return 0;
		empty = 1;
		for (entry = readdir(handle);
		     entry != NULL;
		     entry = readdir(handle)) {
			if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
				empty = 0;
		}
		closedir(handle);
		if (empty)
			printf("would remove directory %s (no longer in the release)\n", path);
		return 0;
	}

	/* Removes the directory; one that still holds something is a directory of another package and stays. */
	if (rmdir(full) != 0) {
		if (errno == ENOTEMPTY || errno == EEXIST)
			return 0;
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot remove directory %s: %s", path, strerror(error));
		return error;
	}

	/* Records the removal in the system log and for the person who ran the command. */
	syslog(LOG_NOTICE, "sysinst: removed directory %s no longer in the release", path);
	if (!options->quiet)
		printf("sysinst: removed directory %s no longer in the release\n", path);

	/* Succeeded: the empty directory is gone. */
	return 0;
}

/*
 * Handles each line of the list of removed files, which it cuts up in place.
 *
 * The files and links go first, then the directories, the deepest first (a
 * directory sorts before everything under it, so the sorted list read from
 * the end shows the children first).  Returns 0, or the first error number of
 * a path that could not be handled; the paths after it are handled all the
 * same.
 */
static int
su_prune_removed_scan(
	const struct su_prune_options *options,
	char *text,
	unsigned *removed)
{
	struct su_prune_removed *entries;
	const char *cursor;
	size_t lines;
	size_t count;
	size_t i;
	int first_error;
	int error;

	/* Counts the lines, which is the most entries there can be. */
	lines = 1U;
	for (cursor = text; *cursor != '\0'; cursor++) {
		if (*cursor == '\n')
			lines++;
	}

	/* Makes room for the entries. */
	entries = calloc(lines, sizeof(*entries));
	if (entries == NULL)
		return ENOMEM;

	/* Reads the entries. */
	error = su_prune_removed_parse(options, text, entries, &count);
	if (error != 0) {
		free(entries);
		return error;
	}

	/* Puts the lines of one path together, and a directory before the paths below it. */
	if (count > 1U)
		qsort(entries, count, sizeof(*entries), su_prune_removed_compare);

	/* Removes each file and link that is still the installed one. */
	first_error = 0;
	for (i = 0U; i < count; i++) {
		error = su_prune_removed_one(options, entries, count, i, removed);
		if (error != 0 && first_error == 0)
			first_error = error;
	}

	/* Removes each directory that is empty, the children before their parent. */
	for (i = count; i > 0U; i--) {
		if (entries[i - 1U].kind != SU_REMOVED_DIR)
			continue;
		error = su_prune_removed_dir(options, entries[i - 1U].path);
		if (error != 0 && first_error == 0)
			first_error = error;
	}
	free(entries);

	/* Reports the first error of the pass, or that there was none. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: every line was handled. */
	return 0;
}

/*
 * Tells whether a path of the list of obsolete files may be acted on.
 *
 * It has to be an absolute plain path below /usr with at least three
 * components (so /usr/lib is not one, and /usr/bin/chromium is), not in
 * /usr/local, which is the administrator's, and with no empty component and no
 * slash at its end.
 */
static int
su_prune_obsolete_path_ok(
	const char *path)
{
	size_t components;
	size_t length;
	size_t i;
	int ok;

	/* An absolute path without "..". */
	ok = su_prune_path_ok(path);
	if (!ok)
		return 0;

	/* Below /usr, and not /usr/local. */
	if (strncmp(path, "/usr/", 5U) != 0)
		return 0;
	if (strcmp(path, "/usr/local") == 0 || strncmp(path, "/usr/local/", 11U) == 0)
		return 0;

	/* No empty component, no slash at the end, and deep enough. */
	length = strlen(path);
	if (path[length - 1U] == '/' || strstr(path, "//") != NULL)
		return 0;
	components = 0U;
	for (i = 0U; i < length; i++) {
		if (path[i] == '/')
			components++;
	}
	if (components < SU_PRUNE_OBSOLETE_COMPONENTS)
		return 0;

	/* Succeeded: the path may be acted on. */
	return 1;
}

/* Tells whether the condition of a line holds: always, or a package is installed. */
static int
su_prune_obsolete_condition(
	const struct su_prune_options *options,
	const char *condition)
{
	char path[SU_PRUNE_PATH_MAX];
	char record[SU_PRUNE_PATH_MAX];
	struct stat status;
	const char *name;
	int written;
	int error;

	/* A line that always applies. */
	if (strcmp(condition, "always") == 0)
		return 1;

	/* A line for when a package is installed: its record is there. */
	name = condition + strlen("if-installed:");
	written = snprintf(record, sizeof(record), "/var/pkg/db/%s/+META", name);
	if (written < 0 || (size_t)written >= sizeof(record))
		return 0;
	error = su_prune_join(path, sizeof(path), options->root, record);
	if (error != 0)
		return 0;
	error = stat(path, &status);
	if (error != 0)
		return 0;

	/* The package is installed. */
	return 1;
}

/*
 * Tells whether an installed package lists the path (or, with tree set, a
 * path below it) among its files.  A package whose list cannot be read counts
 * as listing it, so that nothing is removed on a guess.
 */
static int
su_prune_manifest_lists(
	const struct su_prune_options *options,
	const char *path,
	int tree)
{
	char database[SU_PRUNE_PATH_MAX];
	char manifest[SU_PRUNE_PATH_MAX];
	char line[SU_PRUNE_MANIFEST_LINE];
	struct dirent *entry;
	const char *field;
	const char *end;
	size_t length;
	size_t field_length;
	FILE *handle;
	DIR *directory;
	int written;
	int found;
	int error;

	/* The packages' records. */
	error = su_prune_join(database, sizeof(database), options->root, "/var/pkg/db");
	if (error != 0)
		return 1;
	directory = opendir(database);
	if (directory == NULL) {
		if (errno == ENOENT || errno == ENOTDIR)
			return 0;
		return 1;
	}

	/* Each package's list of files. */
	length = strlen(path);
	found = 0;
	for (entry = readdir(directory);
	     entry != NULL && !found;
	     entry = readdir(directory)) {
		if (entry->d_name[0] == '.')
			continue;
		written = snprintf(manifest, sizeof(manifest), "%s/%s/+MANIFEST", database, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(manifest))
			continue;
		handle = fopen(manifest, "r");
		if (handle == NULL) {
			if (errno != ENOENT)
				found = 1;
			continue;
		}

		/* Each line: the kind, the path, and what else the kind has, apart by a tab. */
		while (fgets(line, sizeof(line), handle) != NULL) {
			field = strchr(line, '\t');
			if (field == NULL)
				continue;
			field++;
			end = strchr(field, '\t');
			if (end == NULL)
				end = field + strcspn(field, "\n");
			field_length = (size_t)(end - field);
			if (field_length == length && strncmp(field, path, length) == 0)
				found = 1;
			else if (tree && field_length > length && strncmp(field, path, length) == 0 && field[length] == '/')
				found = 1;
			if (found)
				break;
		}
		fclose(handle);
	}
	closedir(directory);

	/* Reports whether a package has it. */
	return found;
}

/*
 * Removes everything in a directory, and the directory.  A link is removed as a
 * link and never followed, and the search goes no deeper than the limit (a
 * deeper tree is an error, and is left as it is below that).  Returns 0 or an
 * error number.
 */
static int
su_prune_obsolete_tree(
	const struct su_prune_options *options,
	const char *full,
	int depth)
{
	char child[SU_PRUNE_PATH_MAX];
	struct stat status;
	struct dirent *entry;
	DIR *directory;
	int first_error;
	int written;
	int error;

	/* A tree deeper than the limit is not removed. */
	if (depth > SU_PRUNE_OBSOLETE_DEPTH) {
		su_prune_log(options, LOG_ERR, "sysinst: obsolete-files: %s is too deep", full);
		return ELOOP;
	}
	directory = opendir(full);
	if (directory == NULL) {
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot read directory %s: %s", full, strerror(error));
		return error;
	}

	/* Each entry: a directory after what is in it, anything else by itself. */
	first_error = 0;
	for (entry = readdir(directory);
	     entry != NULL;
	     entry = readdir(directory)) {
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		written = snprintf(child, sizeof(child), "%s/%s", full, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(child)) {
			first_error = ENAMETOOLONG;
			continue;
		}
		if (lstat(child, &status) != 0) {
			if (errno != ENOENT)
				first_error = errno;
			continue;
		}
		if (S_ISDIR(status.st_mode)) {
			error = su_prune_obsolete_tree(options, child, depth + 1);
			if (error == 0)
				error = rmdir(child);
			if (error != 0 && errno != 0 && first_error == 0)
				first_error = error;
			continue;
		}
		error = unlink(child);
		if (error != 0 && first_error == 0)
			first_error = errno;
	}
	closedir(directory);

	/* Reports whether the directory was emptied. */
	return first_error;
}

/*
 * Handles one line of the list of obsolete files whose condition holds: the
 * path is removed when what is there is what the line says.  A path that a
 * package lists is kept.  Counts a removal in *removed.  Returns 0 when the
 * path was handled or does not apply, and an error number when it could not
 * be.
 */
static int
su_prune_obsolete_one(
	const struct su_prune_options *options,
	int kind,
	const char *path,
	const char *value,
	unsigned *removed)
{
	char full[SU_PRUNE_PATH_MAX];
	struct su_prune_removed entry;
	struct stat file_stat;
	int listed;
	int error;

	/* A directory that is empty goes, as in the list of removed files. */
	if (kind == SU_OBSOLETE_DIR) {
		error = su_prune_removed_dir(options, path);
		return error;
	}

	/* Looks at the path itself, not at what a link points to. */
	error = su_prune_join(full, sizeof(full), options->root, path);
	if (error != 0)
		return error;
	if (lstat(full, &file_stat) != 0) {
		if (errno == ENOENT || errno == ENOTDIR)
			return 0;
		error = errno;
		su_prune_log(options, LOG_ERR, "sysinst: cannot examine %s: %s", path, strerror(error));
		return error;
	}

	/* A path that an installed package has is that package's. */
	listed = su_prune_manifest_lists(options, path, kind == SU_OBSOLETE_TREE);
	if (listed) {
		syslog(LOG_NOTICE, "sysinst: kept %s: a package has it", path);
		if (!options->quiet)
			printf("sysinst: kept %s: a package has it\n", path);
		return 0;
	}

	/* A file or a link as the line says: the same checks as the list of removed files. */
	if (kind == SU_OBSOLETE_FILE || kind == SU_OBSOLETE_LINK) {
		entry.path = path;
		entry.value = value;
		entry.kind = SU_REMOVED_FILE;
		if (kind == SU_OBSOLETE_LINK)
			entry.kind = SU_REMOVED_LINK;
		error = su_prune_removed_one(options, &entry, 1U, 0U, removed);
		return error;
	}

	/* A file or a link whatever it holds. */
	if (kind == SU_OBSOLETE_ANY) {
		if (!S_ISREG(file_stat.st_mode) && !S_ISLNK(file_stat.st_mode))
			return 0;
		if (options->dry_run) {
			printf("would remove %s (obsolete)\n", path);
			(*removed)++;
			return 0;
		}
		error = unlink(full);
		if (error != 0) {
			error = errno;
			su_prune_log(options, LOG_ERR, "sysinst: cannot remove %s: %s", path, strerror(error));
			return error;
		}
		(*removed)++;
		syslog(LOG_NOTICE, "sysinst: removed obsolete file %s", path);
		if (!options->quiet)
			printf("sysinst: removed obsolete file %s\n", path);
		return 0;
	}

	/* A directory with everything in it, unless the path is a link: a link is not followed. */
	if (S_ISLNK(file_stat.st_mode)) {
		su_prune_log(options, LOG_WARNING, "sysinst: obsolete-files: %s is a link, not removed as a tree", path);
		return 0;
	}
	if (!S_ISDIR(file_stat.st_mode))
		return 0;
	if (options->dry_run) {
		printf("would remove directory %s with its files (obsolete)\n", path);
		(*removed)++;
		return 0;
	}
	error = su_prune_obsolete_tree(options, full, 1);
	if (error == 0 && rmdir(full) != 0)
		error = errno;
	if (error != 0) {
		su_prune_log(options, LOG_ERR, "sysinst: cannot remove directory %s: %s", path, strerror(error));
		return error;
	}
	(*removed)++;
	syslog(LOG_NOTICE, "sysinst: removed obsolete directory %s", path);
	if (!options->quiet)
		printf("sysinst: removed obsolete directory %s\n", path);

	/* Succeeded: the tree is gone. */
	return 0;
}

/*
 * Handles the lines of the list of obsolete files, which it cuts up in place.
 *
 * The first line is "format 1"; a list of another format is left alone, with a
 * log line, and *understood is cleared.  A line is "CONDITION PATH CHECK";
 * one with a condition or a check this program does not know, or a path it
 * will not touch, is logged and passed over, the others are handled.  Returns
 * 0, or the first error number of a path that could not be handled.
 */
static int
su_prune_obsolete_scan(
	const struct su_prune_options *options,
	char *text,
	unsigned *removed,
	int *understood)
{
	char *cursor;
	char *line;
	char *newline;
	char *condition;
	char *path;
	char *check;
	char *separator;
	char *end;
	int first;
	int kind;
	int holds;
	int first_error;
	int error;

	/* Goes through the list one line at a time. */
	first = 1;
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
		while (*line == ' ' || *line == '\t')
			line++;
		end = line + strlen(line);
		while (end > line && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
			end--;
			*end = '\0';
		}
		if (*line == '\0' || *line == '#')
			continue;

		/* The first line names the format, which has to be the one this program knows. */
		if (first) {
			first = 0;
			if (strcmp(line, "format 1") != 0) {
				su_prune_log(options, LOG_WARNING, "sysinst: obsolete-files: unknown format, not used");
				*understood = 0;
				return 0;
			}
			continue;
		}

		/* Cuts the line into the condition, the path and the check. */
		condition = line;
		separator = strpbrk(condition, " \t");
		path = NULL;
		check = NULL;
		if (separator != NULL) {
			*separator = '\0';
			path = separator + 1;
			while (*path == ' ' || *path == '\t')
				path++;
			separator = strpbrk(path, " \t");
		}
		if (separator != NULL) {
			*separator = '\0';
			check = separator + 1;
			while (*check == ' ' || *check == '\t')
				check++;
		}
		if (path == NULL || check == NULL || *check == '\0' || strpbrk(check, " \t") != NULL) {
			su_prune_log(options, LOG_WARNING, "sysinst: obsolete-files: ignored line for %s", condition);
			continue;
		}

		/* A condition that is known. */
		if (strcmp(condition, "always") != 0 && !(strncmp(condition, "if-installed:", 13U) == 0 && pkg_name_valid(condition + 13))) {
			su_prune_log(options, LOG_WARNING, "sysinst: obsolete-files: unknown condition for %s", path);
			continue;
		}

		/* A check that is known. */
		kind = -1;
		if (strcmp(check, "dir") == 0)
			kind = SU_OBSOLETE_DIR;
		else if (strcmp(check, "any") == 0)
			kind = SU_OBSOLETE_ANY;
		else if (strcmp(check, "tree") == 0)
			kind = SU_OBSOLETE_TREE;
		else if (strncmp(check, "link:", 5U) == 0 && check[5] != '\0')
			kind = SU_OBSOLETE_LINK;
		else if (su_prune_hex_ok(check))
			kind = SU_OBSOLETE_FILE;
		if (kind < 0) {
			su_prune_log(options, LOG_WARNING, "sysinst: obsolete-files: unknown check for %s", path);
			continue;
		}
		if (kind == SU_OBSOLETE_LINK)
			check += 5;

		/* A path this program will touch. */
		if (!su_prune_obsolete_path_ok(path)) {
			su_prune_log(options, LOG_WARNING, "sysinst: obsolete-files: ignored path %s", path);
			continue;
		}

		/* A line for a package that is not installed does not apply. */
		holds = su_prune_obsolete_condition(options, condition);
		if (!holds)
			continue;

		/* Handles the path. */
		error = su_prune_obsolete_one(options, kind, path, check, removed);
		if (error != 0 && first_error == 0)
			first_error = error;
	}

	/* Reports the first error of the pass, or that there was none. */
	return first_error;
}

/*
 * Tells the person who ran the command how many files went.
 *
 * `pass` is 1 when the lists were scanned, and 0 when only the .etc-new files
 * were looked at.  A silent pass, the boot service and a pass that only shows
 * its work say nothing here.
 */
static void
su_prune_report(
	const struct su_prune_options *options,
	unsigned identical,
	int pass,
	unsigned moved,
	unsigned replaced,
	unsigned gone)
{
	/* Stays silent when the pass is. */
	if (options->quiet || options->boot || options->dry_run)
		return;

	/* Reports what the lists removed or replaced. */
	if (pass) {
		printf("sysinst: %u moved file(s) removed\n", moved);
		printf("sysinst: %u config file(s) replaced\n", replaced);
		printf("sysinst: %u file(s) no longer in the release removed\n", gone);
	}

	/* Reports the .etc-new files that were the same as their file. */
	if (identical > 0U)
		printf("sysinst: %u identical .etc-new removed\n", identical);
}

/* Shows how to run the command. */
static void
su_prune_usage(void)
{
	fprintf(stderr,
	    "usage: sysinst prune-moved [-b] [-f] [-n] [-q] [-r ROOT]\n"
	    "  -b  boot service: log errors, never fail\n"
	    "  -f  scan even when the lists are the ones of the last pass\n"
	    "  -n  show what would be changed and change nothing\n"
	    "  -q  do not show the files changed\n"
	    "  -r  work on the system under ROOT\n");
}
