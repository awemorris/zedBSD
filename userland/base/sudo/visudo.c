/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * visudo: edits /etc/sudoers, or another file of rules, and installs what the
 * editor left only after checking it.
 *
 *   visudo [-qs] [-f file | file]       edit
 *   visudo -c [-qs] [-f file | file]    check only
 *
 * -q says nothing of what a check finds; -s is accepted (a rule here has no
 * aliases to be strict about).
 *
 * The program is not set-user-ID: what the caller may read and write decides
 * what it may do.
 *
 * A symbolic link is followed, and the file it names is edited; the link
 * stays.  The directory of that file is opened once and held, and the file is
 * reached through it from then on, so that a part of the path changed
 * meanwhile does not turn the edit to another file.  The file itself is
 * locked while it is edited, and read under the lock.  The text is copied to
 * a private file of a new name, in /run/sudo for root and beside the file for
 * another, and the editor runs on the copy:
 * SUDO_EDITOR, VISUAL or EDITOR, split at blanks, else /usr/bin/vi.  What the
 * editor left is read once and checked, and that very text is installed: a
 * new file of the same directory renamed over the old one, so the old one or
 * the new one is always there.  A file that was not there begins empty (the
 * built-in rule for /etc/sudoers) and is made only when the editor wrote the
 * copy.  /etc/sudoers becomes root's, group 0, mode 0440; another file keeps
 * its owner, group and mode.  About a wrong text the caller is asked: e edits
 * it again, x leaves the file as it was, Q installs it all the same.  An
 * empty copy that did not begin empty is not installed.  A signal that
 * ends visudo while the copy is there removes it first.
 *
 * The exit status is 0 when the file is as the caller asked (or the check
 * found no error), 1 otherwise.
 */

#include "userland/base/sudo/sudo.h"
#include "userland/base/sudo/sudoers.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* The editor when the variables name none, or one that is not there; a test names its own. */
#ifndef VISUDO_DEFAULT_EDITOR
#define VISUDO_DEFAULT_EDITOR	"/usr/bin/vi"
#endif

/* The name of root's copy in /run/sudo (mkstemp). */
#define VISUDO_COPY_NAME	"sudoers.XXXXXX"

/* The room of a name of the program's own in the file's directory, and how many are tried. */
#define VISUDO_ENTRY_MAX	48U
#define VISUDO_ENTRY_TRIES	100U

/* How many signals end visudo and remove the copy first. */
#define VISUDO_ENDING		4U

/* The most links followed to the file. */
#define VISUDO_LINKS_MAX	40

/* The first room of a text read whole; it grows as needed. */
#define VISUDO_TEXT_FIRST	4096U

/* The text a new /etc/sudoers begins with: the built-in rule, written out. */
#define VISUDO_TEMPLATE \
	"# /etc/sudoers: who may run what with sudo.  Edit it with visudo; see sudoers(5).\n" \
	"#\n" \
	"# A rule is:  users ALL=(run-as) [NOPASSWD:] commands\n" \
	"# For example, to let \"backup\" run /sbin/dump without a password:\n" \
	"# backup ALL=(root) NOPASSWD: /sbin/dump\n" \
	"\n" \
	"root   ALL=(ALL:ALL) ALL\n" \
	"%wheel ALL=(ALL:ALL) ALL\n"

/* A whole text in memory. */
struct visudo_text {
	char *bytes;
	size_t length;
};

/* The file being edited. */
struct visudo_file {
	const char *name;		/* as the caller named it, for the messages */
	char target[PATH_MAX];		/* the file behind the links */
	int directory;			/* the directory of it, held open */
	const char *base;		/* its name there, in target */
	int exists;
	int system;			/* it is /etc/sudoers */
	struct stat status;		/* of the file, when it exists */
	struct visudo_text original;	/* its text; the template or nothing when there is none */
	char copy[PATH_MAX];		/* the file the editor works on */
	int copy_directory;		/* where copy_entry is looked up */
	const char *copy_entry;		/* the copy's name there, in copy */
	struct stat copy_status;	/* of the copy, before the editor */
};

/* The rules of the text being checked, static because of their size. */
static struct sudoers visudo_rules;

/* The copy a signal that ends visudo removes first, or NULL; set after its directory. */
static volatile sig_atomic_t visudo_held_directory;
static const char *volatile visudo_held_entry;

/* The signals that end it, and how each was dealt with before. */
static const int visudo_ending[VISUDO_ENDING] = { SIGHUP, SIGINT, SIGQUIT, SIGTERM };
static struct sigaction visudo_before[VISUDO_ENDING];

static void usage(void);
static int check_file(const char *name, int given, int quiet);
static int edit_file(const char *name);
static int link_follow(const char *path, char *target, size_t size);
static int directory_open(struct visudo_file *file);
static int original_lock(struct visudo_file *file, int *descriptor);
static int name_unmoved(const struct visudo_file *file);
static int file_is_system(const struct visudo_file *file);
static int original_read(struct visudo_file *file, int descriptor);
static void signal_end(int number);
static void signals_take(void);
static void signals_give_back(void);
static int entry_make(int directory, char *entry, size_t size);
static int copy_make(struct visudo_file *file);
static void copy_remove(const struct visudo_file *file);
static int copy_written(const struct visudo_file *file);
static int editor_run(const char *path);
static void editor_child(char **words, char *path, int report);
static int text_read(int descriptor, struct visudo_text *text);
static int copy_read(const struct visudo_file *file, struct visudo_text *text);
static int text_check(const char *name, const struct visudo_text *text, int quiet);
static int question_ask(void);
static int good_form(const struct stat *status);
static int file_install(const struct visudo_file *file, const struct visudo_text *text);
static int write_all(int descriptor, const char *bytes, size_t length);
static void error_print(const char *name, const struct sudoers_error *error);

int
main(
	int argc,
	char **argv)
{
	const char *name;
	int check;
	int quiet;
	int given;
	int option;
	int status;

	/* The options, and the file by -f or alone. */
	name = SUDOERS_PATH;
	check = 0;
	quiet = 0;
	given = 0;
	for (;;) {
		option = getopt(argc, argv, "cf:qs");
		if (option == -1)
			break;

		/* Each option. */
		if (option == 'c') {
			check = 1;
		} else if (option == 'q') {
			quiet = 1;
		} else if (option == 's') {
			continue;
		} else if (option == 'f') {
			name = optarg;
			given = 1;
		} else {
			usage();
			return 1;
		}
	}

	/* One file at most, named one way. */
	if (argc - optind > 1 || (given && optind != argc)) {
		usage();
		return 1;
	}

	/* The file named alone. */
	if (optind != argc) {
		name = argv[optind];
		given = 1;
	}

	/* The check alone, or the edit. */
	if (check)
		status = check_file(name, given, quiet);
	else
		status = edit_file(name);

	/* A failure, as it was said. */
	if (status != 0)
		return status;

	/* Succeeded: the file is as the caller asked, or holds no error. */
	return 0;
}

/* The usage, on standard error. */
static void
usage(void)
{
	fputs("usage: visudo [-cqs] [-f file | file]\n", stderr);
}

/*
 * -c: checks a file.  /etc/sudoers is checked as sudo reads it, its owner and
 * mode among the rest; a file the caller names by its text.  With quiet, only
 * a file that could not be looked at is said.  Returns 0 or 1.
 */
static int
check_file(
	const char *name,
	int given,
	int quiet)
{
	struct sudoers_error error;
	struct visudo_text text;
	struct stat status;
	int descriptor;
	int reason;
	int result;
	int regular;

	/* As sudo would take it. */
	if (!given) {
		result = sudoers_load(name, &visudo_rules, &error);
		if (result == SUDOERS_ABSENT) {
			fprintf(stderr, "visudo: unable to open %s: %s\n", name, strerror(ENOENT));
			return 1;
		}

		/* A file sudo would not take; a mistake in it is said unless quiet. */
		if (result != SUDOERS_GOOD) {
			if (!quiet || result == SUDOERS_UNREADABLE)
				error_print(name, &error);

			/* The check has failed. */
			return 1;
		}

		/* Nothing more to say when quiet. */
		if (!quiet)
			printf("%s: parsed OK\n", name);

		/* Succeeded: sudo takes the file. */
		return 0;
	}

	/* The file named, through its links, never waiting on a FIFO. */
	descriptor = open(name, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0) {
		fprintf(stderr, "visudo: unable to open %s: %s\n", name, strerror(errno));
		return 1;
	}

	/* A regular file, as far as it can be seen. */
	reason = fstat(descriptor, &status);
	regular = 0;
	if (reason == 0)
		regular = S_ISREG(status.st_mode);

	/* Only a regular file is read. */
	if (!regular) {
		(void)close(descriptor);
		fprintf(stderr, "visudo: %s: not a regular file\n", name);
		return 1;
	}

	/* All of its text. */
	reason = text_read(descriptor, &text);
	(void)close(descriptor);
	if (reason != 0) {
		fprintf(stderr, "visudo: cannot read %s: %s\n", name, strerror(reason));
		return 1;
	}

	/* Its grammar. */
	result = text_check(name, &text, quiet);
	free(text.bytes);
	if (result != 0)
		return 1;

	/* Succeeded: the text holds. */
	if (!quiet)
		printf("%s: parsed OK\n", name);

	/* Succeeded: the text holds, and was said unless quiet. */
	return 0;
}

/*
 * Edits a file of rules: the lock, the copy, the editor, the check, and the
 * file installed.  Returns 0 or 1, said.
 */
static int
edit_file(
	const char *name)
{
	static struct visudo_file file;
	struct sudoers_error error_of_load;
	struct visudo_text text;
	int original;
	int answer;
	int unchanged;
	int formed;
	int written;
	int saved_wrong;
	int failed;
	int result;
	int error;

	/* The file behind the links, and the directory it is in. */
	file.name = name;
	error = link_follow(name, file.target, sizeof(file.target));
	if (error == 0)
		error = directory_open(&file);

	/* A link or a directory that cannot be reached. */
	if (error != 0) {
		fprintf(stderr, "visudo: %s: %s\n", name, strerror(error));
		return 1;
	}

	/* The lock on the file, when there is one, and what it says under it. */
	error = original_lock(&file, &original);
	if (error != 0)
		return 1;

	/* /etc/sudoers is held to its own form. */
	file.system = file_is_system(&file);
	error = original_read(&file, original);
	if (error != 0)
		return 1;

	/* The copy the editor works on, which a signal that ends visudo removes. */
	signals_take();
	error = copy_make(&file);
	if (error != 0)
		return 1;

	/* The editor, until the text is right or the caller gives up or insists. */
	saved_wrong = 0;
	for (;;) {
		error = editor_run(file.copy);
		if (error != 0) {
			copy_remove(&file);
			return 1;
		}

		/* A file that was not there is not made when the editor wrote nothing. */
		if (!file.exists) {
			written = copy_written(&file);
			if (!written) {
				printf("visudo: %s unchanged\n", name);
				copy_remove(&file);
				return 0;
			}
		}

		/* What the editor left. */
		error = copy_read(&file, &text);
		if (error != 0) {
			copy_remove(&file);
			return 1;
		}

		/* An empty copy that did not begin empty is an editor's failure. */
		if (file.original.length != 0U && text.length == 0U) {
			fprintf(stderr, "visudo: the editor left an empty file, %s unchanged\n", name);
			copy_remove(&file);
			return 1;
		}

		/* Its grammar. */
		result = text_check(name, &text, 0);
		if (result == 0)
			break;

		/* What to do with a wrong one. */
		answer = question_ask();
		if (answer == 'Q') {
			saved_wrong = 1;
			break;
		}

		/* The wrong text is not needed for the next round. */
		free(text.bytes);
		if (answer == 'x') {
			copy_remove(&file);
			return 1;
		}
	}

	/* The same text in a file that is already as it should be stays as it is. */
	unchanged = 0;
	if (text.length == file.original.length)
		unchanged = 1;

	/* Of the same length, the bytes say. */
	if (unchanged && text.length != 0U) {
		result = memcmp(text.bytes, file.original.bytes, text.length);
		if (result != 0)
			unchanged = 0;
	}

	/* A file that is there is as it should be; /etc/sudoers only in visudo's form. */
	formed = 0;
	if (file.exists) {
		formed = 1;
		if (file.system)
			formed = good_form(&file.status);
	}

	/* Nothing to change. */
	if (unchanged && formed) {
		printf("visudo: %s unchanged\n", name);
		copy_remove(&file);
		return 0;
	}

	/* The new file; on a failure the copy stays, so that the work is not lost. */
	error = file_install(&file, &text);
	if (error != 0) {
		visudo_held_entry = NULL;
		if (error == EBUSY) {
			fprintf(stderr, "visudo: %s busy, try again later; the edited text is in %s\n", name, file.copy);
		} else {
			fprintf(stderr, "visudo: cannot write %s: %s; the edited text is in %s\n",
			    name, strerror(error), file.copy);
		}

		/* The work is in the copy. */
		return 1;
	}

	/* The copy has done its work. */
	copy_remove(&file);

	/* The name on the disk too; some file systems have nothing to do for it. */
	failed = fsync(file.directory);
	if (failed != 0 && errno != EINVAL && errno != EOPNOTSUPP) {
		fprintf(stderr, "visudo: %s is installed, but its directory could not be written to the disk: %s\n",
		    name, strerror(errno));
		return 1;
	}

	/* What sudo will make of it, unless the caller insisted on a wrong text. */
	if (file.system && !saved_wrong) {
		result = sudoers_load(SUDOERS_PATH, &visudo_rules, &error_of_load);
		if (result != SUDOERS_GOOD) {
			error_print(SUDOERS_PATH, &error_of_load);
			return 1;
		}
	}

	/* Succeeded: the file is as the caller asked. */
	return 0;
}

/*
 * Follows the links of path to the file they name, which need not be there.
 * Returns 0 with it in target, which has a "/", or an errno value.
 */
static int
link_follow(
	const char *path,
	char *target,
	size_t size)
{
	char next[PATH_MAX];
	char joined[PATH_MAX];
	const char *slash;
	const char *before;
	struct stat status;
	ssize_t length;
	int failed;
	int written;
	int hops;
	int linked;

	/* A name without a "/" is in the current directory. */
	slash = strchr(path, '/');
	before = "";
	if (slash == NULL)
		before = "./";

	/* The name in full, in target. */
	written = snprintf(target, size, "%s%s", before, path);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* One link at a time, a relative one read from where the link is. */
	for (hops = 0;; hops++) {
		failed = lstat(target, &status);
		if (failed != 0) {
			if (errno == ENOENT)
				break;

			/* A file that is not there ends the links; any other failure is said. */
			return errno;
		}

		/* Only a link is followed. */
		linked = S_ISLNK(status.st_mode);
		if (!linked)
			break;

		/* Not round for ever. */
		if (hops == VISUDO_LINKS_MAX)
			return ELOOP;

		/* The link's text. */
		length = readlink(target, next, sizeof(next) - 1U);
		if (length < 0)
			return errno;

		/* A link that may have been cut. */
		if ((size_t)length >= sizeof(next) - 1U)
			return ENAMETOOLONG;

		/* The text ends where the link ends. */
		next[length] = '\0';
		slash = strrchr(target, '/');
		if (next[0] == '/')
			written = snprintf(joined, sizeof(joined), "%s", next);
		else
			written = snprintf(joined, sizeof(joined), "%.*s/%s", (int)(slash - target), target, next);

		/* A name too long for the room. */
		if (written < 0 || (size_t)written >= sizeof(joined) || (size_t)written >= size)
			return ENAMETOOLONG;

		/* The next file in the chain. */
		memcpy(target, joined, (size_t)written + 1U);
	}

	/* Succeeded: the file the links name, or the name a new file takes. */
	return 0;
}

/*
 * Opens the directory of the target, which is held until the program ends, and
 * points base at the file's name in it.  Returns 0, or an errno value.
 */
static int
directory_open(
	struct visudo_file *file)
{
	char path[PATH_MAX];
	const char *slash;
	size_t length;

	/* The path up to its last "/", which it has; "/" keeps its own. */
	slash = strrchr(file->target, '/');
	file->base = slash + 1;
	if (file->base[0] == '\0')
		return EISDIR;

	/* A file in "/" keeps the slash. */
	length = (size_t)(slash - file->target);
	if (length == 0U)
		length = 1;

	/* The directory's own path. */
	memcpy(path, file->target, length);
	path[length] = '\0';
	file->directory = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (file->directory < 0)
		return errno;

	/* Succeeded: the file is reached through the directory from here on. */
	return 0;
}

/* Tells whether the file is /etc/sudoers, whatever name the caller gave it. */
static int
file_is_system(
	const struct visudo_file *file)
{
	char target[PATH_MAX];
	struct stat status;
	int differs;
	int error;

	/* By the name, or by what its links name. */
	differs = strcmp(file->name, SUDOERS_PATH);
	if (differs == 0)
		return 1;

	/* What /etc/sudoers names. */
	error = link_follow(SUDOERS_PATH, target, sizeof(target));
	if (error == 0) {
		differs = strcmp(file->target, target);
		if (differs == 0)
			return 1;
	}

	/* By the file itself, when both are there. */
	error = stat(SUDOERS_PATH, &status);
	if (error != 0 || !file->exists)
		return 0;

	/* A file of another device is another file. */
	if (status.st_dev != file->status.st_dev)
		return 0;

	/* So is one of another number. */
	if (status.st_ino != file->status.st_ino)
		return 0;

	/* Succeeded: the same file is /etc/sudoers. */
	return 1;
}

/*
 * Opens the file in the held directory and takes its lock without waiting; the
 * lock is held until the program ends.  *descriptor is the locked file, or -1
 * when there is none.  Returns 0, or -1 said.
 */
static int
original_lock(
	struct visudo_file *file,
	int *descriptor)
{
	int unmoved;
	int failed;
	int regular;

	/* Never waiting on a FIFO; a file that is not there has nothing to lock. */
	file->exists = 0;
	*descriptor = openat(file->directory, file->base, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
	if (*descriptor < 0 && errno == ENOENT)
		return 0;

	/* A file that is there must open. */
	if (*descriptor < 0) {
		fprintf(stderr, "visudo: unable to open %s: %s\n", file->name, strerror(errno));
		return -1;
	}

	/* A file, and nothing else. */
	failed = fstat(*descriptor, &file->status);
	regular = 0;
	if (failed == 0)
		regular = S_ISREG(file->status.st_mode);

	/* Anything else is refused. */
	if (!regular) {
		fprintf(stderr, "visudo: %s: not a regular file\n", file->name);
		return -1;
	}

	/* Another visudo that edits it holds the lock. */
	failed = flock(*descriptor, LOCK_EX | LOCK_NB);
	if (failed != 0 && errno != EWOULDBLOCK) {
		fprintf(stderr, "visudo: cannot lock %s: %s\n", file->name, strerror(errno));
		return -1;
	}

	/*
	 * One that just finished may have put a new file at the name between
	 * the open and the lock; the old file's text must not be edited then.
	 */
	unmoved = 0;
	if (failed == 0)
		failed = fstat(*descriptor, &file->status);

	/* The file as it is now, under the lock. */
	if (failed == 0)
		unmoved = name_unmoved(file);

	/* Another may have taken its place. */
	if (!unmoved) {
		fprintf(stderr, "visudo: %s busy, try again later\n", file->name);
		return -1;
	}

	/* The file is there and locked. */
	file->exists = 1;

	/* Succeeded: no other visudo edits it now. */
	return 0;
}

/* Tells whether the file's name in its directory is still the file that was locked. */
static int
name_unmoved(
	const struct visudo_file *file)
{
	struct stat named;
	int failed;

	/* The name itself, not what a link there leads to. */
	failed = fstatat(file->directory, file->base, &named, AT_SYMLINK_NOFOLLOW);
	if (failed != 0)
		return 0;

	/* A file of another device is another file. */
	if (named.st_dev != file->status.st_dev)
		return 0;

	/* So is one of another number. */
	if (named.st_ino != file->status.st_ino)
		return 0;

	/* Succeeded: the name is still the locked file's. */
	return 1;
}

/*
 * Reads the locked file, or takes what a new one begins with: the built-in rule
 * for /etc/sudoers, nothing for another.  Returns 0, or -1 said.
 */
static int
original_read(
	struct visudo_file *file,
	int descriptor)
{
	const char *first;
	int error;

	/* The beginning of a new file. */
	if (!file->exists) {
		first = "";
		if (file->system)
			first = VISUDO_TEMPLATE;

		/* A copy of it is kept as the original. */
		file->original.bytes = strdup(first);
		if (file->original.bytes == NULL) {
			fprintf(stderr, "visudo: %s\n", strerror(ENOMEM));
			return -1;
		}

		/* Its length. */
		file->original.length = strlen(first);
		return 0;
	}

	/* The whole of it, however large: the check says when it is too large. */
	error = text_read(descriptor, &file->original);
	if (error != 0) {
		fprintf(stderr, "visudo: cannot read %s: %s\n", file->name, strerror(error));
		return -1;
	}

	/* Succeeded: the text is read. */
	return 0;
}

/* A signal that ends visudo: the copy goes first, then the signal does what it does. */
static void
signal_end(
	int number)
{
	const char *entry;

	/* Only calls that a handler may make. */
	entry = visudo_held_entry;
	if (entry != NULL)
		(void)unlinkat((int)visudo_held_directory, entry, 0);

	/* The signal then ends visudo as it would have. */
	(void)signal(number, SIG_DFL);
	(void)raise(number);
}

/* Takes over the signals that end visudo; one the caller ignores stays ignored. */
static void
signals_take(void)
{
	struct sigaction end;
	size_t index;

	/* The same handler for each. */
	memset(&end, 0, sizeof(end));
	end.sa_handler = signal_end;
	(void)sigemptyset(&end.sa_mask);
	for (index = 0; index < VISUDO_ENDING; index++) {
		(void)sigaction(visudo_ending[index], NULL, &visudo_before[index]);
		if (visudo_before[index].sa_handler != SIG_IGN)
			(void)sigaction(visudo_ending[index], &end, NULL);
	}
}

/* Deals with the signals as before; for the editor's process, which must not remove the copy. */
static void
signals_give_back(void)
{
	size_t index;

	/* Each as it was. */
	for (index = 0; index < VISUDO_ENDING; index++)
		(void)sigaction(visudo_ending[index], &visudo_before[index], NULL);
}

/*
 * Makes a new file of the caller's alone in a directory, under a name of the
 * program's own.  Returns the open file with the name in entry, or -1 with
 * errno.
 */
static int
entry_make(
	int directory,
	char *entry,
	size_t size)
{
	unsigned number;
	int descriptor;

	/* A name that is taken is passed over, never opened. */
	descriptor = -1;
	for (number = 0; number < VISUDO_ENTRY_TRIES; number++) {
		(void)snprintf(entry, size, ".visudo.%ld.%u", (long)getpid(), number);
		descriptor = openat(directory, entry, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (descriptor >= 0 || errno != EEXIST)
			break;
	}

	/* No name could be made; errno says why. */
	if (descriptor < 0)
		return descriptor;

	/* Succeeded: the new file. */
	return descriptor;
}

/*
 * Makes the copy the editor works on, holding the original text: in /run/sudo,
 * which root must have, else beside the file.  Its time is set far back, so that
 * any write of the editor shows.  Returns 0, or -1 said.
 */
static int
copy_make(
	struct visudo_file *file)
{
	static const struct timespec long_ago[2];
	char entry[VISUDO_ENTRY_MAX];
	int directory;
	int descriptor;
	int before;
	int written;
	int failed;
	int error;
	uid_t effective;

	/* Where the copy goes. */
	directory = remember_open_directory(1, 1);
	if (directory < 0) {
		effective = geteuid();
		if (effective == 0) {
			fprintf(stderr, "visudo: cannot use %s: %s\n", REMEMBER_DIRECTORY, strerror(errno));
			return -1;
		}
	}

	/* A new file, the caller's alone: in root's directory, or in the file's. */
	if (directory >= 0) {
		(void)close(directory);
		written = snprintf(file->copy, sizeof(file->copy), "%s/%s", REMEMBER_DIRECTORY, VISUDO_COPY_NAME);
		if (written < 0 || (size_t)written >= sizeof(file->copy)) {
			fprintf(stderr, "visudo: %s: %s\n", file->name, strerror(ENAMETOOLONG));
			return -1;
		}

		/* The caller's own copy, in root's directory. */
		descriptor = mkstemp(file->copy);
		error = errno;
		file->copy_directory = AT_FDCWD;
		file->copy_entry = file->copy;
	} else {
		descriptor = entry_make(file->directory, entry, sizeof(entry));
		error = errno;
		before = (int)(file->base - file->target);
		written = snprintf(file->copy, sizeof(file->copy), "%.*s%s", before, file->target, entry);
		file->copy_directory = file->directory;
		file->copy_entry = file->copy + before;
		if (descriptor >= 0 && (written < 0 || (size_t)written >= sizeof(file->copy))) {
			(void)close(descriptor);
			(void)unlinkat(file->directory, entry, 0);
			fprintf(stderr, "visudo: %s: %s\n", file->name, strerror(ENAMETOOLONG));
			return -1;
		}
	}

	/* No copy could be made. */
	if (descriptor < 0) {
		fprintf(stderr, "visudo: cannot make a copy of %s: %s\n", file->name, strerror(error));
		return -1;
	}

	/* A signal from here on removes it. */
	visudo_held_directory = file->copy_directory;
	visudo_held_entry = file->copy_entry;

	/* The original text, and the time and place of the copy as it is now. */
	error = write_all(descriptor, file->original.bytes, file->original.length);
	if (error == 0) {
		failed = futimens(descriptor, long_ago);
		if (failed == 0)
			failed = fstat(descriptor, &file->copy_status);

		/* Its place and time as they are now. */
		if (failed != 0)
			error = errno;
	}

	/* The copy is written. */
	(void)close(descriptor);
	if (error != 0) {
		fprintf(stderr, "visudo: cannot write %s: %s\n", file->copy, strerror(error));
		copy_remove(file);
		return -1;
	}

	/* Succeeded: the copy is there. */
	return 0;
}

/* Removes the copy. */
static void
copy_remove(
	const struct visudo_file *file)
{
	(void)unlinkat(file->copy_directory, file->copy_entry, 0);
}

/* Tells whether the editor wrote the copy: another file at its name, another size or time. */
static int
copy_written(
	const struct visudo_file *file)
{
	const struct stat *before;
	struct stat status;
	int failed;

	/* A copy that is gone is for the read to say. */
	failed = fstatat(file->copy_directory, file->copy_entry, &status, AT_SYMLINK_NOFOLLOW);
	if (failed != 0)
		return 1;

	/* Another file at the name was written. */
	before = &file->copy_status;
	if (status.st_ino != before->st_ino)
		return 1;

	/* So was one of another size. */
	if (status.st_size != before->st_size)
		return 1;

	/* Or of another time. */
	if (status.st_mtim.tv_sec != before->st_mtim.tv_sec ||
	    status.st_mtim.tv_nsec != before->st_mtim.tv_nsec)
		return 1;

	/* Succeeded: the editor did not write it. */
	return 0;
}

/*
 * Runs the editor on path and waits for it.  Its exit status is not looked at:
 * an editor may end with one for an error made on the way, and what it left is
 * checked anyway.  Returns 0, or -1 said when it could not be started or a
 * signal ended it.
 */
static int
editor_run(
	const char *path)
{
	static const char *const names[] = { "SUDO_EDITOR", "VISUAL", "EDITOR" };
	struct sigaction ignore;
	struct sigaction interrupt;
	struct sigaction quit;
	const char *value;
	char **words;
	char *copy;
	char *word;
	char *argument;
	size_t count;
	size_t index;
	ssize_t got;
	pid_t child;
	pid_t waited;
	int report[2];
	int failure;
	int status;
	int error;
	int signaled;

	/* The first of the variables that says something. */
	value = "";
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		value = getenv(names[index]);
		if (value != NULL && value[0] != '\0')
			break;

		/* No value, so the next variable is read. */
		value = "";
	}

	/* Its words between blanks, then the file; no words is the default editor. */
	copy = strdup(value);
	words = calloc(strlen(value) / 2U + 3U, sizeof(*words));
	argument = strdup(path);
	if (copy == NULL || words == NULL || argument == NULL) {
		fprintf(stderr, "visudo: %s\n", strerror(ENOMEM));
		return -1;
	}

	/* Each word of the variable, split at the blanks. */
	count = 0;
	for (word = strtok(copy, " \t"); word != NULL; word = strtok(NULL, " \t"))
		words[count++] = word;

	/* No word names the default editor. */
	if (count == 0U)
		words[count++] = VISUDO_DEFAULT_EDITOR;

	/* The file comes last. */
	words[count] = argument;
	words[count + 1U] = NULL;

	/* The child says on a pipe, closed by a good exec, why it could not start. */
	error = pipe(report);
	if (error != 0) {
		fprintf(stderr, "visudo: cannot run the editor: %s\n", strerror(errno));
		return -1;
	}

	/* A good exec closes the pipe without a word. */
	(void)fcntl(report[1], F_SETFD, FD_CLOEXEC);

	/* An interrupt at the keyboard is the editor's while it runs. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	(void)sigemptyset(&ignore.sa_mask);
	(void)sigaction(SIGINT, &ignore, &interrupt);
	(void)sigaction(SIGQUIT, &ignore, &quit);

	/* The editor's process, with the signals as they were. */
	(void)fflush(stdout);
	child = fork();
	if (child == 0) {
		(void)close(report[0]);
		(void)sigaction(SIGINT, &interrupt, NULL);
		(void)sigaction(SIGQUIT, &quit, NULL);
		signals_give_back();
		editor_child(words, argument, report[1]);
	}

	/* A process that could not be made says why at once. */
	failure = 0;
	if (child < 0)
		failure = errno;

	/* Only the child writes to the pipe. */
	(void)close(report[1]);

	/* Why it could not start, then its end. */
	got = 0;
	if (child > 0)
		got = read(report[0], &failure, sizeof(failure));

	/* Its end of the pipe is read. */
	(void)close(report[0]);
	status = 0;
	if (child > 0) {
		do
			waited = waitpid(child, &status, 0);
		while (waited < 0 && errno == EINTR);
		if (waited < 0)
			failure = errno;
	}

	/* The interrupts are visudo's again. */
	(void)sigaction(SIGINT, &interrupt, NULL);
	(void)sigaction(SIGQUIT, &quit, NULL);
	free(copy);
	free(words);
	free(argument);

	/* Not started. */
	if (child < 0 || got > 0 || failure != 0) {
		fprintf(stderr, "visudo: cannot run the editor: %s\n", strerror(failure));
		return -1;
	}

	/* Ended by a signal. */
	signaled = WIFSIGNALED(status);
	if (signaled) {
		fprintf(stderr, "visudo: the editor was ended by signal %d\n", WTERMSIG(status));
		return -1;
	}

	/* Succeeded: the editor is done. */
	return 0;
}

/* The editor's process: the editor named, else the default one when it is not there.  Does not return. */
static void
editor_child(
	char **words,
	char *path,
	int report)
{
	char *fallback[3];
	int failure;

	/* The one named, looked for in PATH. */
	(void)execvp(words[0], words);

	/* One that is not there gives way to the default. */
	if (errno == ENOENT || errno == ENOTDIR) {
		fallback[0] = VISUDO_DEFAULT_EDITOR;
		fallback[1] = path;
		fallback[2] = NULL;
		(void)execv(fallback[0], fallback);
	}

	/* Neither started. */
	failure = errno;
	(void)write(report, &failure, sizeof(failure));
	_exit(127);
}

/* Reads all of an open file into memory.  Returns 0, or an errno value. */
static int
text_read(
	int descriptor,
	struct visudo_text *text)
{
	char *bytes;
	char *larger;
	size_t capacity;
	size_t length;
	ssize_t got;

	/* Until the end, with room made as needed. */
	capacity = VISUDO_TEXT_FIRST;
	length = 0;
	bytes = malloc(capacity);
	if (bytes == NULL)
		return ENOMEM;

	/* Each piece until the end of the file. */
	for (;;) {
		if (length == capacity) {
			larger = realloc(bytes, capacity * 2U);
			if (larger == NULL) {
				free(bytes);
				return ENOMEM;
			}

			/* The text moves to the larger room. */
			bytes = larger;
			capacity *= 2U;
		}

		/* The next piece. */
		got = read(descriptor, bytes + length, capacity - length);
		if (got < 0 && errno == EINTR)
			continue;

		/* A failed read leaves nothing. */
		if (got < 0) {
			free(bytes);
			return errno;
		}

		/* The end of the file. */
		if (got == 0)
			break;

		/* The piece is kept. */
		length += (size_t)got;
	}

	/* Succeeded: the whole text. */
	text->bytes = bytes;
	text->length = length;
	return 0;
}

/* Reads the copy the editor left, which must still be a regular file.  Returns 0, or -1 said. */
static int
copy_read(
	const struct visudo_file *file,
	struct visudo_text *text)
{
	struct stat status;
	int descriptor;
	int failed;
	int error;
	int regular;

	/* The file at the name, which the editor may have made anew; never waiting on a FIFO. */
	descriptor = openat(file->copy_directory, file->copy_entry, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0) {
		fprintf(stderr, "visudo: cannot read %s: %s\n", file->copy, strerror(errno));
		return -1;
	}

	/* A regular file, as far as it can be seen. */
	failed = fstat(descriptor, &status);
	regular = 0;
	if (failed == 0)
		regular = S_ISREG(status.st_mode);

	/* Only a regular file is read. */
	if (!regular) {
		(void)close(descriptor);
		fprintf(stderr, "visudo: %s: not a regular file\n", file->copy);
		return -1;
	}

	/* All of its text. */
	error = text_read(descriptor, text);
	(void)close(descriptor);
	if (error != 0) {
		fprintf(stderr, "visudo: cannot read %s: %s\n", file->copy, strerror(error));
		return -1;
	}

	/* Succeeded: the text is read. */
	return 0;
}

/* Checks a text as sudo would take it: its size and its grammar.  Returns 0, or -1, said unless quiet. */
static int
text_check(
	const char *name,
	const struct visudo_text *text,
	int quiet)
{
	struct sudoers_error error;
	int failed;

	/* A file sudo would not read whole. */
	if (text->length > SUDOERS_FILE_MAX) {
		if (!quiet)
			fprintf(stderr, "visudo: %s: the file is larger than 64 KiB\n", name);

		/* sudo reads no more than this. */
		return -1;
	}

	/* Its lines. */
	error.name = name;
	error.line = 0;
	error.reason[0] = '\0';
	failed = sudoers_parse(text->bytes, text->length, name, &visudo_rules, &error);
	if (failed != 0) {
		if (!quiet)
			error_print(name, &error);

		/* The mistake is said unless quiet. */
		return -1;
	}

	/* Succeeded: sudo can use the text. */
	return 0;
}

/* Asks what to do with a wrong text.  Returns 'e', 'x' or 'Q'; the end of the input is 'x'. */
static int
question_ask(void)
{
	int first;
	int second;
	int byte;

	/* Until an answer is one of the three. */
	for (;;) {
		fputs("What now? ", stderr);
		(void)fflush(stderr);
		first = getchar();
		if (first == EOF)
			return 'x';

		/* The first byte of the answer. */
		second = first;
		byte = first;
		while (byte != '\n' && byte != EOF) {
			byte = getchar();
			if (byte != '\n' && byte != EOF)
				second = 0;
		}

		/* One letter alone, one of the three. */
		if (second == first && (first == 'e' || first == 'x' || first == 'Q'))
			break;

		/* The three, and ask again. */
		fputs("Options are:\n"
		    "  e  edit the file again\n"
		    "  x  exit without saving the changes\n"
		    "  Q  quit and save the changes, errors and all\n", stderr);
	}

	/* Succeeded: the answer. */
	return first;
}

/* Tells whether /etc/sudoers is as visudo leaves it: root's, group 0, mode 0440, one name. */
static int
good_form(
	const struct stat *status)
{
	int regular;

	/* Each of them. */
	regular = S_ISREG(status->st_mode);
	if (!regular || status->st_nlink != 1)
		return 0;

	/* Root's own, and root's group. */
	if (status->st_uid != (uid_t)SUDOERS_OWNER || status->st_gid != (gid_t)SUDOERS_GROUP)
		return 0;

	/* The mode visudo gives it. */
	if ((status->st_mode & 07777) != 0440)
		return 0;

	/* Succeeded: it is as visudo leaves it. */
	return 1;
}

/*
 * Installs the text over the file.  /etc/sudoers becomes root's, group 0, mode
 * 0440; another file keeps its owner, group and mode; a new one is 0440, and
 * root's when root makes it.  The new file gets all of that before it takes the
 * name, so a failure leaves the old file.  It takes the name only while the
 * name still holds the locked file, or is still free for a file that was not
 * there.  Returns 0, EBUSY when the name is another's now, or an errno value.
 */
static int
file_install(
	const struct visudo_file *file,
	const struct visudo_text *text)
{
	char entry[VISUDO_ENTRY_MAX];
	mode_t mode;
	uid_t owner;
	gid_t group;
	int descriptor;
	int unmoved;
	int owned;
	int failed;
	int error;
	uid_t effective;

	/* Whose the file is to be, and its mode. */
	owned = 1;
	mode = 0440;
	owner = (uid_t)SUDOERS_OWNER;
	group = (gid_t)SUDOERS_GROUP;
	if (!file->system && file->exists) {
		mode = file->status.st_mode & 07777;
		owner = file->status.st_uid;
		group = file->status.st_gid;
	} else if (!file->system) {
		effective = geteuid();
		if (effective != 0)
			owned = 0;
	}

	/* The new file, in the directory of the file it takes the place of. */
	descriptor = entry_make(file->directory, entry, sizeof(entry));
	if (descriptor < 0)
		return errno;

	/* Its text, then its owner and mode (a change of owner may clear bits), then the disk. */
	error = write_all(descriptor, text->bytes, text->length);
	if (error == 0 && owned) {
		failed = fchown(descriptor, owner, group);
		if (failed != 0)
			error = errno;
	}

	/* Its mode, once the owner holds. */
	if (error == 0) {
		failed = fchmod(descriptor, mode);
		if (failed != 0)
			error = errno;
	}

	/* Then to the disk. */
	if (error == 0) {
		failed = fsync(descriptor);
		if (failed != 0)
			error = errno;
	}

	/* Closed whatever came of it. */
	(void)close(descriptor);

	/* Over the locked file, or at a name that is still free. */
	if (error == 0 && file->exists) {
		unmoved = name_unmoved(file);
		if (!unmoved) {
			error = EBUSY;
		} else {
			failed = renameat(file->directory, entry, file->directory, file->base);
			if (failed != 0)
				error = errno;
		}
	} else if (error == 0) {
		failed = linkat(file->directory, entry, file->directory, file->base, 0);
		if (failed != 0) {
			error = errno;
			if (error == EEXIST)
				error = EBUSY;
		}
	}

	/* A failure leaves the old file and removes the new one. */
	if (error != 0) {
		(void)unlinkat(file->directory, entry, 0);
		return error;
	}

	/* The new file keeps only the name it was made for. */
	if (!file->exists)
		(void)unlinkat(file->directory, entry, 0);

	/* Succeeded: the file is in place. */
	return 0;
}

/* Writes the whole of bytes.  Returns 0, or an errno value. */
static int
write_all(
	int descriptor,
	const char *bytes,
	size_t length)
{
	size_t done;
	ssize_t put;

	/* Until the last byte. */
	done = 0;
	while (done < length) {
		put = write(descriptor, bytes + done, length - done);
		if (put < 0 && errno == EINTR)
			continue;

		/* A failed write is said by its errno value. */
		if (put < 0)
			return errno;

		/* The bytes written so far. */
		done += (size_t)put;
	}

	/* Succeeded: all of it is written. */
	return 0;
}

/* Says what is wrong with a file, with the line when there is one. */
static void
error_print(
	const char *name,
	const struct sudoers_error *error)
{
	/* The line, when the error is of one. */
	if (error->line != 0UL)
		fprintf(stderr, "visudo: %s:%lu: %s\n", name, error->line, error->reason);
	else
		fprintf(stderr, "visudo: %s: %s\n", name, error->reason);
}
