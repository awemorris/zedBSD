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
 *   visudo [-f file]       edit
 *   visudo -c [-f file]    check only
 *
 * The program is not set-user-ID: what the caller may read and write decides
 * what it may do.
 *
 * A symbolic link is followed, and the file it names is edited; the link
 * stays.  The text is copied to a private file and the editor runs on the
 * copy: SUDO_EDITOR, VISUAL or EDITOR, split at blanks, else /usr/bin/vi.
 * The copy is /run/sudo/sudoers.edit under the lock of /run/sudo/visudo.lock;
 * a caller who cannot use /run/sudo, and is not root, gets a copy beside the
 * file and locks the file itself.  What the editor left is read once and
 * checked, and that very text is installed: a new file of the same directory
 * renamed over the old one, so the old one or the new one is always there.
 * /etc/sudoers becomes root's, group 0, mode 0440; another file keeps its
 * owner, group and mode.  About a wrong text the caller is asked: e edits it
 * again, x leaves the file as it was, Q installs it all the same.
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

/* The names of the lock and of root's copy in /run/sudo. */
#define VISUDO_LOCK_NAME	"visudo.lock"
#define VISUDO_COPY_NAME	"sudoers.edit"

/* The most links followed to the file. */
#define VISUDO_LINKS_MAX	40

/* The first room of a text read whole; it grows as needed. */
#define VISUDO_TEXT_FIRST	4096U

/* The text a new file begins with: the built-in rule, written out. */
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
	int exists;
	int system;			/* it is /etc/sudoers */
	struct stat status;		/* of the file, when it exists */
	struct visudo_text original;	/* its text, or the template */
	char copy[PATH_MAX];		/* the file the editor works on */
};

/* The rules of the text being checked, static because of their size. */
static struct sudoers visudo_rules;

static void usage(void);
static int check_file(const char *name, int given);
static int edit_file(const char *name);
static int link_follow(const char *path, char *target, size_t size);
static int directory_check(const char *path);
static int original_read(struct visudo_file *file, int *descriptor);
static int file_is_system(const struct visudo_file *file);
static int file_lock(const struct visudo_file *file, int directory, int original);
static int copy_make(struct visudo_file *file, int directory);
static int editor_run(const char *path);
static void editor_child(char **words, char *path, int report);
static int text_read(int descriptor, struct visudo_text *text);
static int copy_read(const char *path, struct visudo_text *text);
static int text_check(const char *name, const struct visudo_text *text);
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
	int given;
	int option;
	int status;

	/* -c and -f, and nothing else. */
	name = SUDOERS_PATH;
	check = 0;
	given = 0;
	for (;;) {
		option = getopt(argc, argv, "cf:");
		if (option == -1)
			break;
		if (option == 'c') {
			check = 1;
		} else if (option == 'f') {
			name = optarg;
			given = 1;
		} else {
			usage();
			return 1;
		}
	}
	if (optind != argc) {
		usage();
		return 1;
	}

	/* The check alone, or the edit. */
	if (check)
		status = check_file(name, given);
	else
		status = edit_file(name);
	return status;
}

/* The usage, on standard error. */
static void
usage(void)
{
	fputs("usage: visudo [-c] [-f file]\n", stderr);
}

/*
 * -c: checks a file.  /etc/sudoers is checked as sudo reads it, its owner and
 * mode among the rest; a file named with -f by its text.  Returns 0 or 1.
 */
static int
check_file(
	const char *name,
	int given)
{
	struct sudoers_error error;
	struct visudo_text text;
	struct stat status;
	int descriptor;
	int reason;
	int result;

	/* As sudo would take it. */
	if (!given) {
		result = sudoers_load(name, &visudo_rules, &error);
		if (result == SUDOERS_ABSENT) {
			fprintf(stderr, "visudo: unable to open %s: %s\n", name, strerror(ENOENT));
			return 1;
		}
		if (result != SUDOERS_GOOD) {
			error_print(name, &error);
			return 1;
		}
		printf("%s: parsed OK\n", name);
		return 0;
	}

	/* The file named, through its links, never waiting on a FIFO. */
	descriptor = open(name, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0) {
		fprintf(stderr, "visudo: unable to open %s: %s\n", name, strerror(errno));
		return 1;
	}
	reason = fstat(descriptor, &status);
	if (reason != 0 || !S_ISREG(status.st_mode)) {
		(void)close(descriptor);
		fprintf(stderr, "visudo: %s: not a regular file\n", name);
		return 1;
	}
	reason = text_read(descriptor, &text);
	(void)close(descriptor);
	if (reason != 0) {
		fprintf(stderr, "visudo: cannot read %s: %s\n", name, strerror(reason));
		return 1;
	}

	/* Its grammar. */
	result = text_check(name, &text);
	free(text.bytes);
	if (result != 0)
		return 1;

	/* Succeeded: the text holds. */
	printf("%s: parsed OK\n", name);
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
	int directory;
	int original;
	int answer;
	int unchanged;
	int formed;
	int saved_wrong;
	int result;
	int error;

	/* The file behind the links, and the directory it is in. */
	file.name = name;
	error = link_follow(name, file.target, sizeof(file.target));
	if (error == 0)
		error = directory_check(file.target);
	if (error != 0) {
		fprintf(stderr, "visudo: %s: %s\n", name, strerror(error));
		return 1;
	}

	/* The lock of /run/sudo, when the caller can have it; root must. */
	directory = remember_open_directory(1, 1);
	if (directory < 0) {
		error = errno;
		if (geteuid() == 0) {
			fprintf(stderr, "visudo: cannot use %s: %s\n", REMEMBER_DIRECTORY, strerror(error));
			return 1;
		}
	}
	error = file_lock(&file, directory, -1);
	if (error != 0)
		return 1;

	/* What the file says now, or the template when there is none. */
	error = original_read(&file, &original);
	if (error != 0)
		return 1;
	file.system = file_is_system(&file);
	if (directory < 0) {
		error = file_lock(&file, directory, original);
		if (error != 0)
			return 1;
	}

	/* The copy the editor works on. */
	error = copy_make(&file, directory);
	if (error != 0)
		return 1;

	/* The editor, until the text is right or the caller gives up or insists. */
	saved_wrong = 0;
	for (;;) {
		error = editor_run(file.copy);
		if (error != 0) {
			(void)unlink(file.copy);
			return 1;
		}
		error = copy_read(file.copy, &text);
		if (error != 0) {
			fprintf(stderr, "visudo: cannot read %s: %s\n", file.copy, strerror(error));
			(void)unlink(file.copy);
			return 1;
		}
		result = text_check(name, &text);
		if (result == 0)
			break;

		/* What to do with a wrong one. */
		answer = question_ask();
		if (answer == 'Q') {
			saved_wrong = 1;
			break;
		}
		free(text.bytes);
		if (answer == 'x') {
			(void)unlink(file.copy);
			return 1;
		}
	}

	/* The same text in a file that is already as it should be stays as it is. */
	unchanged = text.length == file.original.length;
	if (unchanged && text.length != 0U) {
		result = memcmp(text.bytes, file.original.bytes, text.length);
		unchanged = result == 0;
	}
	formed = 0;
	if (file.exists)
		formed = !file.system || good_form(&file.status);
	if (unchanged && formed) {
		printf("visudo: %s unchanged\n", name);
		(void)unlink(file.copy);
		return 0;
	}

	/* The new file; on a failure the copy stays, so that the work is not lost. */
	error = file_install(&file, &text);
	if (error != 0) {
		fprintf(stderr, "visudo: cannot write %s: %s; the edited text is in %s\n",
		    name, strerror(error), file.copy);
		return 1;
	}
	(void)unlink(file.copy);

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

	/* A name without a "/" is in the current directory. */
	slash = strchr(path, '/');
	before = slash == NULL ? "./" : "";
	written = snprintf(target, size, "%s%s", before, path);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* One link at a time, a relative one read from where the link is. */
	for (hops = 0;; hops++) {
		failed = lstat(target, &status);
		if (failed != 0) {
			if (errno == ENOENT)
				break;
			return errno;
		}
		if (!S_ISLNK(status.st_mode))
			break;
		if (hops == VISUDO_LINKS_MAX)
			return ELOOP;
		length = readlink(target, next, sizeof(next) - 1U);
		if (length < 0)
			return errno;
		if ((size_t)length >= sizeof(next) - 1U)
			return ENAMETOOLONG;
		next[length] = '\0';
		slash = strrchr(target, '/');
		if (next[0] == '/')
			written = snprintf(joined, sizeof(joined), "%s", next);
		else
			written = snprintf(joined, sizeof(joined), "%.*s/%s", (int)(slash - target), target, next);
		if (written < 0 || (size_t)written >= sizeof(joined) || (size_t)written >= size)
			return ENAMETOOLONG;
		memcpy(target, joined, (size_t)written + 1U);
	}

	/* Succeeded: the file the links name, or the name a new file takes. */
	return 0;
}

/* Tells whether the directory of path is one.  Returns 0, or an errno value. */
static int
directory_check(
	const char *path)
{
	char directory[PATH_MAX];
	const char *slash;
	struct stat status;
	int failed;

	/* The path up to its last "/", which it has. */
	slash = strrchr(path, '/');
	if (slash == path)
		(void)snprintf(directory, sizeof(directory), "/");
	else
		(void)snprintf(directory, sizeof(directory), "%.*s", (int)(slash - path), path);
	failed = stat(directory, &status);
	if (failed != 0)
		return errno;
	if (!S_ISDIR(status.st_mode))
		return ENOTDIR;

	/* Succeeded: a file may be made there. */
	return 0;
}

/*
 * Reads the file, or takes the template when there is none.  *descriptor is the
 * open file, or -1.  Returns 0, or -1 said.
 */
static int
original_read(
	struct visudo_file *file,
	int *descriptor)
{
	int failed;
	int error;

	/* The file behind the links, never waiting on a FIFO. */
	file->exists = 0;
	*descriptor = open(file->target, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (*descriptor < 0 && errno == ENOENT) {
		file->original.bytes = strdup(VISUDO_TEMPLATE);
		if (file->original.bytes == NULL) {
			fprintf(stderr, "visudo: %s\n", strerror(ENOMEM));
			return -1;
		}
		file->original.length = sizeof(VISUDO_TEMPLATE) - 1U;
		return 0;
	}
	if (*descriptor < 0) {
		fprintf(stderr, "visudo: unable to open %s: %s\n", file->name, strerror(errno));
		return -1;
	}

	/* A file, and nothing else. */
	failed = fstat(*descriptor, &file->status);
	if (failed != 0 || !S_ISREG(file->status.st_mode)) {
		fprintf(stderr, "visudo: %s: not a regular file\n", file->name);
		return -1;
	}
	file->exists = 1;

	/* The whole of it, however large: the check says when it is too large. */
	error = text_read(*descriptor, &file->original);
	if (error != 0) {
		fprintf(stderr, "visudo: cannot read %s: %s\n", file->name, strerror(error));
		return -1;
	}

	/* Succeeded: the text is read. */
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

	/* Succeeded: the same file is /etc/sudoers. */
	return status.st_dev == file->status.st_dev && status.st_ino == file->status.st_ino;
}

/*
 * Takes the lock of the edit without waiting: visudo.lock in the directory, or,
 * without one, the file itself when it is there (original).  Returns 0, or -1
 * said.
 */
static int
file_lock(
	const struct visudo_file *file,
	int directory,
	int original)
{
	int descriptor;
	int failed;

	/* Which file carries the lock; without one there is nothing to hold yet. */
	descriptor = original;
	if (directory >= 0) {
		descriptor = openat(directory, VISUDO_LOCK_NAME, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (descriptor < 0) {
			fprintf(stderr, "visudo: cannot lock %s: %s\n", file->name, strerror(errno));
			return -1;
		}
	}
	if (descriptor < 0)
		return 0;

	/* Held until the program ends. */
	failed = flock(descriptor, LOCK_EX | LOCK_NB);
	if (failed != 0) {
		if (errno == EWOULDBLOCK)
			fprintf(stderr, "visudo: %s busy, try again later\n", file->name);
		else
			fprintf(stderr, "visudo: cannot lock %s: %s\n", file->name, strerror(errno));
		return -1;
	}

	/* Succeeded: no other visudo edits it now. */
	return 0;
}

/* Makes the copy the editor works on, holding the original text.  Returns 0, or -1 said. */
static int
copy_make(
	struct visudo_file *file,
	int directory)
{
	const char *slash;
	int descriptor;
	int written;
	int error;

	/* In /run/sudo, or beside the file. */
	slash = strrchr(file->target, '/');
	if (directory >= 0)
		written = snprintf(file->copy, sizeof(file->copy), "%s/%s", REMEMBER_DIRECTORY, VISUDO_COPY_NAME);
	else
		written = snprintf(file->copy, sizeof(file->copy), "%.*s/.visudo.XXXXXX",
		    (int)(slash - file->target), file->target);
	if (written < 0 || (size_t)written >= sizeof(file->copy)) {
		fprintf(stderr, "visudo: %s: %s\n", file->name, strerror(ENAMETOOLONG));
		return -1;
	}

	/* The new file, the caller's alone. */
	if (directory >= 0)
		descriptor = openat(directory, VISUDO_COPY_NAME, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	else
		descriptor = mkstemp(file->copy);
	if (descriptor < 0) {
		fprintf(stderr, "visudo: cannot make %s: %s\n", file->copy, strerror(errno));
		return -1;
	}

	/* The original text. */
	error = write_all(descriptor, file->original.bytes, file->original.length);
	(void)close(descriptor);
	if (error != 0) {
		fprintf(stderr, "visudo: cannot write %s: %s\n", file->copy, strerror(error));
		(void)unlink(file->copy);
		return -1;
	}

	/* Succeeded: the copy is there. */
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

	/* The first of the variables that says something. */
	value = "";
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		value = getenv(names[index]);
		if (value != NULL && value[0] != '\0')
			break;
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
	count = 0;
	for (word = strtok(copy, " \t"); word != NULL; word = strtok(NULL, " \t"))
		words[count++] = word;
	if (count == 0U)
		words[count++] = VISUDO_DEFAULT_EDITOR;
	words[count] = argument;
	words[count + 1U] = NULL;

	/* The child says on a pipe, closed by a good exec, why it could not start. */
	error = pipe(report);
	if (error != 0) {
		fprintf(stderr, "visudo: cannot run the editor: %s\n", strerror(errno));
		return -1;
	}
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
		editor_child(words, argument, report[1]);
	}
	failure = child < 0 ? errno : 0;
	(void)close(report[1]);

	/* Why it could not start, then its end. */
	got = 0;
	if (child > 0)
		got = read(report[0], &failure, sizeof(failure));
	(void)close(report[0]);
	status = 0;
	if (child > 0) {
		do
			waited = waitpid(child, &status, 0);
		while (waited < 0 && errno == EINTR);
		if (waited < 0)
			failure = errno;
	}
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
	if (WIFSIGNALED(status)) {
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
	for (;;) {
		if (length == capacity) {
			larger = realloc(bytes, capacity * 2U);
			if (larger == NULL) {
				free(bytes);
				return ENOMEM;
			}
			bytes = larger;
			capacity *= 2U;
		}
		got = read(descriptor, bytes + length, capacity - length);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			free(bytes);
			return errno;
		}
		if (got == 0)
			break;
		length += (size_t)got;
	}

	/* Succeeded: the whole text. */
	text->bytes = bytes;
	text->length = length;
	return 0;
}

/* Reads the copy the editor left.  Returns 0, or an errno value. */
static int
copy_read(
	const char *path,
	struct visudo_text *text)
{
	int descriptor;
	int error;

	/* The file at the name, which the editor may have made anew. */
	descriptor = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	error = text_read(descriptor, text);
	(void)close(descriptor);

	/* Succeeded or not: the read says. */
	return error;
}

/* Checks a text as sudo would take it: its size and its grammar.  Returns 0, or -1 said. */
static int
text_check(
	const char *name,
	const struct visudo_text *text)
{
	struct sudoers_error error;
	int failed;

	/* A file sudo would not read whole. */
	if (text->length > SUDOERS_FILE_MAX) {
		fprintf(stderr, "visudo: %s: the file is larger than 64 KiB\n", name);
		return -1;
	}

	/* Its lines. */
	error.name = name;
	error.line = 0;
	error.reason[0] = '\0';
	failed = sudoers_parse(text->bytes, text->length, name, &visudo_rules, &error);
	if (failed != 0) {
		error_print(name, &error);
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
		second = first;
		byte = first;
		while (byte != '\n' && byte != EOF) {
			byte = getchar();
			if (byte != '\n' && byte != EOF)
				second = 0;
		}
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
	/* Each of them. */
	if (!S_ISREG(status->st_mode) || status->st_nlink != 1)
		return 0;
	if (status->st_uid != (uid_t)SUDOERS_OWNER || status->st_gid != (gid_t)SUDOERS_GROUP)
		return 0;

	/* Succeeded or not: the mode says. */
	return (status->st_mode & 07777) == 0440;
}

/*
 * Installs the text over the file.  /etc/sudoers becomes root's, group 0, mode
 * 0440; another file keeps its owner, group and mode; a new one is 0440, and
 * root's when root makes it.  The new file gets all of that before it takes the
 * name, so a failure leaves the old file.  Returns 0, or an errno value.
 */
static int
file_install(
	const struct visudo_file *file,
	const struct visudo_text *text)
{
	char path[PATH_MAX];
	const char *slash;
	mode_t mode;
	uid_t owner;
	gid_t group;
	int descriptor;
	int owned;
	int written;
	int failed;
	int error;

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
		owned = geteuid() == 0;
	}

	/* The new file, in the directory of the file it takes the place of. */
	slash = strrchr(file->target, '/');
	written = snprintf(path, sizeof(path), "%.*s/.visudo.XXXXXX", (int)(slash - file->target), file->target);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	descriptor = mkstemp(path);
	if (descriptor < 0)
		return errno;

	/* Its text, then its owner and mode (a change of owner may clear bits), then the disk. */
	error = write_all(descriptor, text->bytes, text->length);
	if (error == 0 && owned) {
		failed = fchown(descriptor, owner, group);
		if (failed != 0)
			error = errno;
	}
	if (error == 0) {
		failed = fchmod(descriptor, mode);
		if (failed != 0)
			error = errno;
	}
	if (error == 0) {
		failed = fsync(descriptor);
		if (failed != 0)
			error = errno;
	}
	(void)close(descriptor);

	/* Over the old file. */
	if (error == 0) {
		failed = rename(path, file->target);
		if (failed != 0)
			error = errno;
	}

	/* A failure leaves the old file and removes the new one. */
	if (error != 0) {
		(void)unlink(path);
		return error;
	}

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
		if (put < 0)
			return errno;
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
