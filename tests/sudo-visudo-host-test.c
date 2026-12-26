/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of visudo (visudo.c): each case runs it in a process of its own,
 * with an editor that is a shell script of the test and the answers on its
 * standard input, and looks at the exit status, what it says, and the files.
 * The file of rules, its owner and group, /run/sudo, the default editor and
 * visudo's lock are the test's.  The expected values are worked out from the manual page.
 *
 *   sudo-visudo-host-test WORKDIR
 *
 * Built by tests/sudo-visudo-host-test.sh with a stand-in header.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(condition) check((condition) != 0, __LINE__, #condition)

#define TEXT_MAX	131072

/* What visudo.c is built with in place of the system's. */
const char *sudo_test_sudoers;
const char *sudo_test_memory;
char *sudo_test_editor;
uid_t sudo_test_owner;
gid_t sudo_test_group;

int visudo_main(int argc, char **argv);
int sudo_test_flock(int descriptor, int operation);

static int checks;
static int failures;
static const char *work;
static char out_text[TEXT_MAX];
static char err_text[TEXT_MAX];
static gid_t other_group;	/* a group of the tester's besides the first, or the first */
static const char *move_from;	/* a file moved to move_to just before the lock, or NULL */
static const char *move_to;

static const char good_one[] = "root ALL=(ALL:ALL) ALL\n";
static const char good_two[] = "root ALL=(ALL:ALL) ALL\nkei ALL=ALL\n";
static const char wrong_text[] = "root ALL=(ALL:ALL) ALL\nnonsense\n";

static void check(int good, int line, const char *text);
static const char *path_of(const char *name);
static void write_file(const char *name, const char *text, mode_t mode);
static char *read_file(const char *name);
static int holds(const char *name, const char *text);
static int exists(const char *name);
static struct stat status_of(const char *name);
static void remove_tree(const char *path);
static void start(void);
static void sudoers_put(const char *text, mode_t mode);
static void script(const char *name, const char *body);
static void variables(const char *sudo_editor, const char *visual, const char *editor);
static void editor_is(const char *name, const char *body);
static int run(const char *input, const char *first, const char *second, const char *third);
static int said(const char *text);
static int printed(const char *text);
static int left_over(const char *directory);
static const char *copy_of(void);
static void test_template(void);
static void test_install(void);
static void test_unchanged(void);
static void test_question(void);
static void test_check(void);
static void test_named(void);
static void test_links(void);
static void test_kinds(void);
static void test_size(void);
static void test_editors(void);
static void test_lock(void);
static void test_beside(void);
static void test_failures(void);
static void test_quiet(void);
static void test_moved(void);
static void test_copy_kinds(void);
static void test_signals(void);
static void test_usage(void);

int
main(int argc, char **argv)
{
	static char sudoers[4096];
	static char memory[4096];
	static char editor[4096];
	gid_t groups[64];
	int count;
	int i;

	if (argc != 2) {
		fprintf(stderr, "usage: sudo-visudo-host-test WORKDIR\n");
		return 2;
	}
	work = argv[1];
	(void)snprintf(sudoers, sizeof(sudoers), "%s/etc/sudoers", work);
	(void)snprintf(memory, sizeof(memory), "%s/run/sudo", work);
	(void)snprintf(editor, sizeof(editor), "%s/default-editor", work);
	sudo_test_sudoers = sudoers;
	sudo_test_memory = memory;
	sudo_test_editor = editor;
	sudo_test_owner = getuid();
	sudo_test_group = getgid();
	other_group = getgid();
	count = getgroups(64, groups);
	for (i = 0; i < count; i++) {
		if (groups[i] != getgid()) {
			other_group = groups[i];
			break;
		}
	}
	/* The file's group is one a new file would not get by itself, when there is one. */
	sudo_test_group = other_group;
	(void)umask(077);
	(void)setenv("ASAN_OPTIONS", "detect_leaks=0:exitcode=99", 1);

	test_template();
	test_install();
	test_unchanged();
	test_question();
	test_check();
	test_named();
	test_links();
	test_kinds();
	test_size();
	test_editors();
	test_lock();
	test_beside();
	test_failures();
	test_quiet();
	test_moved();
	test_copy_kinds();
	test_signals();
	test_usage();

	printf("sudo-visudo-host-test: %d checks, %d failures\n", checks, failures);
	printf("sudo-visudo-host-test: %s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

/* The lock, after another visudo has put a new file at the name, when the case asks. */
int
sudo_test_flock(int descriptor, int operation)
{
	if (move_from != NULL && rename(move_from, move_to) != 0)
		return -1;
	move_from = NULL;
	return flock(descriptor, operation);
}

static void
check(int good, int line, const char *text)
{
	checks++;
	if (!good) {
		failures++;
		printf("FAIL line %d: %s\n  stderr: %s\n", line, text, err_text);
	}
}

/* A path in the work directory; a few stay valid at a time. */
static const char *
path_of(const char *name)
{
	static char paths[8][4096];
	static int next;
	char *path;

	path = paths[next];
	next = (next + 1) % 8;
	(void)snprintf(path, 4096, "%s/%s", work, name);
	return path;
}

static void
write_file(const char *name, const char *text, mode_t mode)
{
	const char *path;
	FILE *stream;

	path = path_of(name);
	(void)unlink(path);
	stream = fopen(path, "w");
	if (stream == NULL) {
		perror(path);
		exit(2);
	}
	(void)fputs(text, stream);
	(void)fclose(stream);
	if (chmod(path, mode) != 0) {
		perror(path);
		exit(2);
	}
}

/* The file's text; "<none>" when it cannot be read. */
static char *
read_file(const char *name)
{
	static char texts[4][TEXT_MAX];
	static int next;
	char *text;
	FILE *stream;
	size_t length;

	text = texts[next];
	next = (next + 1) % 4;
	stream = fopen(path_of(name), "r");
	if (stream == NULL) {
		(void)strcpy(text, "<none>");
		return text;
	}
	length = fread(text, 1, TEXT_MAX - 1, stream);
	text[length] = '\0';
	(void)fclose(stream);
	return text;
}

static int
holds(const char *name, const char *text)
{
	return strcmp(read_file(name), text) == 0;
}

static int
exists(const char *name)
{
	struct stat status;

	return lstat(path_of(name), &status) == 0;
}

static struct stat
status_of(const char *name)
{
	struct stat status;

	memset(&status, 0, sizeof(status));
	(void)lstat(path_of(name), &status);
	return status;
}

/* Removes what an earlier case left in the work directory. */
static void
remove_tree(const char *path)
{
	char child[4096];
	struct dirent *entry;
	struct stat status;
	DIR *directory;

	if (lstat(path, &status) != 0)
		return;
	if (S_ISDIR(status.st_mode)) {
		(void)chmod(path, 0700);
		directory = opendir(path);
		if (directory == NULL)
			return;
		while ((entry = readdir(directory)) != NULL) {
			if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
				continue;
			(void)snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
			remove_tree(child);
		}
		(void)closedir(directory);
		(void)rmdir(path);
		return;
	}
	(void)unlink(path);
}

/* An empty etc and run, no editor variables, no default editor. */
static void
start(void)
{
	static const char *const names[] = { "etc", "run", "log", "count", "seen", "default-editor", "other", "edit" };
	size_t i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		remove_tree(path_of(names[i]));
	if (mkdir(path_of("etc"), 0755) != 0 || mkdir(path_of("run"), 0755) != 0) {
		perror("start");
		exit(2);
	}
	variables(NULL, NULL, NULL);
}

/* The file of rules, owned by the test and of the test's group. */
static void
sudoers_put(const char *text, mode_t mode)
{
	write_file("etc/sudoers", text, mode);
	if (chown(path_of("etc/sudoers"), (uid_t)-1, sudo_test_group) != 0) {
		perror("chown");
		exit(2);
	}
}

/*
 * A shell script; in its body "$f" is the file visudo gave it (the last
 * argument) and $W is the work directory.  Each run adds its arguments to
 * the log.
 */
static void
script(const char *name, const char *body)
{
	char text[8192];

	(void)snprintf(text, sizeof(text),
	    "#!/bin/sh\nW='%s'\nfor f in \"$@\"; do :; done\necho \"$@\" >> \"$W/log\"\n%s\n",
	    work, body);
	write_file(name, text, 0755);
}

static void
variables(const char *sudo_editor, const char *visual, const char *editor)
{
	(void)unsetenv("SUDO_EDITOR");
	(void)unsetenv("VISUAL");
	(void)unsetenv("EDITOR");
	if (sudo_editor != NULL)
		(void)setenv("SUDO_EDITOR", sudo_editor, 1);
	if (visual != NULL)
		(void)setenv("VISUAL", visual, 1);
	if (editor != NULL)
		(void)setenv("EDITOR", editor, 1);
}

/* EDITOR runs "sh SCRIPT" with that body. */
static void
editor_is(const char *name, const char *body)
{
	char value[4200];

	script(name, body);
	(void)snprintf(value, sizeof(value), "sh %s", path_of(name));
	variables(NULL, NULL, value);
}

/*
 * Runs visudo with up to three words, input on its standard input; with no
 * input, standard input is a pipe that stays open and empty.  Returns its exit
 * status, or 128 and the number of the signal that ended it.
 */
static int
run(const char *input, const char *first, const char *second, const char *third)
{
	static char words[4][4096];
	char *argv[5];
	int argc;
	int status;
	int in;
	int out;
	int err;
	int held[2];
	pid_t child;

	write_file("input", input != NULL ? input : "", 0600);
	held[0] = -1;
	held[1] = -1;
	if (input == NULL && pipe(held) != 0) {
		perror("pipe");
		exit(2);
	}
	argc = 0;
	(void)strcpy(words[0], "visudo");
	argv[argc++] = words[0];
	if (first != NULL) {
		(void)snprintf(words[1], sizeof(words[1]), "%s", first);
		argv[argc++] = words[1];
	}
	if (second != NULL) {
		(void)snprintf(words[2], sizeof(words[2]), "%s", second);
		argv[argc++] = words[2];
	}
	if (third != NULL) {
		(void)snprintf(words[3], sizeof(words[3]), "%s", third);
		argv[argc++] = words[3];
	}
	argv[argc] = NULL;

	(void)fflush(NULL);
	child = fork();
	if (child == 0) {
		if (held[1] >= 0)
			(void)close(held[1]);
		in = held[0] >= 0 ? held[0] : open(path_of("input"), O_RDONLY);
		out = open(path_of("out"), O_WRONLY | O_CREAT | O_TRUNC, 0600);
		err = open(path_of("err"), O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (in < 0 || out < 0 || err < 0 || dup2(in, 0) < 0 || dup2(out, 1) < 0 || dup2(err, 2) < 0)
			_exit(98);
		(void)close(in);
		(void)close(out);
		(void)close(err);
		(void)alarm(60);
		status = visudo_main(argc, argv);
		(void)fflush(NULL);
		_exit(status);
	}
	status = -1;
	if (child > 0)
		(void)waitpid(child, &status, 0);
	if (held[0] >= 0) {
		(void)close(held[0]);
		(void)close(held[1]);
	}
	(void)snprintf(out_text, sizeof(out_text), "%s", read_file("out"));
	(void)snprintf(err_text, sizeof(err_text), "%s", read_file("err"));
	CHECK(strstr(err_text, "runtime error") == NULL && strstr(err_text, "Sanitizer") == NULL);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	if (!WIFEXITED(status))
		return -1;
	return WEXITSTATUS(status);
}

static int
said(const char *text)
{
	return strstr(err_text, text) != NULL;
}

static int
printed(const char *text)
{
	return strstr(out_text, text) != NULL;
}

/* Tells whether a temporary file of visudo's is left in a directory. */
static int
left_over(const char *directory)
{
	struct dirent *entry;
	DIR *stream;
	int found;

	stream = opendir(path_of(directory));
	if (stream == NULL)
		return 0;
	found = 0;
	while ((entry = readdir(stream)) != NULL) {
		if (strncmp(entry->d_name, ".visudo.", 8) == 0)
			found = 1;
	}
	(void)closedir(stream);
	return found;
}

/* The name in the work directory of a copy left in /run/sudo, or "run/sudo/none". */
static const char *
copy_of(void)
{
	static char name[512];
	struct dirent *entry;
	DIR *stream;

	(void)strcpy(name, "run/sudo/none");
	stream = opendir(path_of("run/sudo"));
	if (stream == NULL)
		return name;
	while ((entry = readdir(stream)) != NULL) {
		if (strncmp(entry->d_name, "sudoers.", 8) == 0)
			(void)snprintf(name, sizeof(name), "run/sudo/%s", entry->d_name);
	}
	(void)closedir(stream);
	return name;
}

/* /etc/sudoers that is not there begins with the built-in rule, made once the copy is written. */
static void
test_template(void)
{
	char squeezed[TEXT_MAX];
	char rules[TEXT_MAX];
	const char *text;
	const char *line;
	size_t used;
	size_t i;
	struct stat status;

	/* An editor that writes nothing makes nothing. */
	start();
	editor_is("edit", "cp \"$f\" \"$W/seen\"");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(printed("unchanged"));
	CHECK(strstr(read_file("seen"), "%wheel") != NULL);
	CHECK(!exists("etc/sudoers"));
	CHECK(!exists(copy_of()));

	/* One that writes the same text again makes the file. */
	start();
	editor_is("edit", "cp \"$f\" \"$W/seen\"; stat -c %a \"$f\" > \"$W/count\"; cat \"$W/seen\" > \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 0);
	text = read_file("etc/sudoers");
	CHECK(holds("seen", text));
	/* The copy is in /run/sudo and the caller's alone; /run/sudo is made private. */
	CHECK(strstr(read_file("log"), "/run/sudo/sudoers.") != NULL);
	CHECK(holds("count", "600\n"));
	CHECK((status_of("run/sudo").st_mode & 0777) == 0700);
	CHECK(!exists(copy_of()));
	CHECK(!left_over("etc"));
	status = status_of("etc/sudoers");
	CHECK(S_ISREG(status.st_mode) && (status.st_mode & 07777) == 0440);
	CHECK(status.st_uid == sudo_test_owner && status.st_gid == sudo_test_group);

	/* Apart from comments and blank lines: the two built-in rules, spaces aside. */
	rules[0] = '\0';
	used = 0;
	for (line = text; *line != '\0'; line += strcspn(line, "\n") + 1) {
		if (line[0] != '#' && line[0] != '\n') {
			size_t length = strcspn(line, "\n");
			size_t out = 0;

			for (i = 0; i < length; i++) {
				if (line[i] == ' ' && out > 0 && squeezed[out - 1] == ' ')
					continue;
				squeezed[out++] = line[i];
			}
			squeezed[out] = '\0';
			used += (size_t)snprintf(rules + used, sizeof(rules) - used, "%s\n", squeezed);
		}
		if (line[strcspn(line, "\n")] == '\0')
			break;
	}
	CHECK(strcmp(rules, "root ALL=(ALL:ALL) ALL\n%wheel ALL=(ALL:ALL) ALL\n") == 0);
}

/* A right edit is installed as a new file, root's (here the test's), 0440. */
static void
test_install(void)
{
	struct stat before;
	struct stat after;

	start();
	sudoers_put(good_one, 0440);
	before = status_of("etc/sudoers");
	editor_is("edit", "cp \"$f\" \"$W/seen\"; printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(holds("seen", good_one));
	CHECK(holds("etc/sudoers", good_two));
	after = status_of("etc/sudoers");
	CHECK(after.st_ino != before.st_ino);
	CHECK((after.st_mode & 07777) == 0440);
	CHECK(after.st_uid == sudo_test_owner && after.st_gid == sudo_test_group);
	CHECK(!exists(copy_of()));
	CHECK(!left_over("etc"));
	CHECK(!said("What now?"));

	/* An editor that writes a new file over the copy, and an interrupt meanwhile. */
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", "kill -INT $PPID; printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$W/new\" && mv \"$W/new\" \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(holds("etc/sudoers", good_two));

	/* A copy that the editor left as a link is not followed. */
	start();
	sudoers_put(good_one, 0440);
	write_file("other", good_two, 0600);
	editor_is("edit", "ln -sf \"$W/other\" \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("cannot read"));
	CHECK(holds("etc/sudoers", good_one));
}

/* The same text stays only in a file that is as visudo leaves it. */
static void
test_unchanged(void)
{
	struct stat before;
	struct stat after;

	start();
	sudoers_put(good_one, 0440);
	before = status_of("etc/sudoers");
	editor_is("edit", ":");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(printed("unchanged"));
	CHECK(status_of("etc/sudoers").st_ino == before.st_ino);
	CHECK(!exists(copy_of()));

	/* Another mode, a second name, another group: put right. */
	start();
	sudoers_put(good_one, 0644);
	before = status_of("etc/sudoers");
	editor_is("edit", ":");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(!printed("unchanged"));
	after = status_of("etc/sudoers");
	CHECK(after.st_ino != before.st_ino && (after.st_mode & 07777) == 0440);
	CHECK(holds("etc/sudoers", good_one));

	start();
	sudoers_put(good_one, 0440);
	CHECK(link(path_of("etc/sudoers"), path_of("other")) == 0);
	editor_is("edit", ":");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(status_of("etc/sudoers").st_nlink == 1);

	if (other_group != getgid()) {
		start();
		write_file("etc/sudoers", good_one, 0440);
		CHECK(status_of("etc/sudoers").st_gid == getgid());
		editor_is("edit", ":");
		CHECK(run("", NULL, NULL, NULL) == 0);
		CHECK(status_of("etc/sudoers").st_gid == other_group);
	}
}

/* e, x, Q and the end of the input, after a wrong text. */
static void
test_question(void)
{
	char body[1024];

	(void)snprintf(body, sizeof(body), "printf 'root ALL=(ALL:ALL) ALL\\nnonsense\\n' > \"$f\"");

	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", body);
	CHECK(run("x\n", NULL, NULL, NULL) == 1);
	CHECK(said("etc/sudoers:2: "));
	CHECK(said("What now? "));
	CHECK(!said("Options are:"));
	CHECK(holds("etc/sudoers", good_one));
	CHECK(!exists(copy_of()));

	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", body);
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(holds("etc/sudoers", good_one));

	/* Words that are none of the three are asked again. */
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", body);
	CHECK(run("q\nxx\nX\nE\n\n", NULL, NULL, NULL) == 1);
	CHECK(said("Options are:"));
	CHECK(holds("etc/sudoers", good_one));

	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", body);
	CHECK(run("Q\n", NULL, NULL, NULL) == 0);
	CHECK(holds("etc/sudoers", wrong_text));
	CHECK((status_of("etc/sudoers").st_mode & 07777) == 0440);
	CHECK(status_of("etc/sudoers").st_gid == sudo_test_group);

	/* e: the editor again, on the text it left. */
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit",
	    "if test -e \"$W/count\"; then cp \"$f\" \"$W/seen\"; printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"; "
	    "else : > \"$W/count\"; printf 'root ALL=(ALL:ALL) ALL\\nnonsense\\n' > \"$f\"; fi");
	CHECK(run("e\n", NULL, NULL, NULL) == 0);
	CHECK(holds("seen", wrong_text));
	CHECK(holds("etc/sudoers", good_two));
}

/* -c: as sudo takes the file, or with -f its text alone. */
static void
test_check(void)
{
	char file[4096];

	start();
	sudoers_put(good_one, 0440);
	CHECK(run("", "-c", NULL, NULL) == 0);
	CHECK(printed("etc/sudoers: parsed OK"));
	sudoers_put(good_one, 0666);
	CHECK(run("", "-c", NULL, NULL) == 1);
	CHECK(!printed("parsed OK"));
	sudoers_put(wrong_text, 0440);
	CHECK(run("", "-c", NULL, NULL) == 1);
	CHECK(said("etc/sudoers:2: "));
	start();
	CHECK(run("", "-c", NULL, NULL) == 1);
	CHECK(said("unable to open"));
	CHECK(!exists("etc/sudoers"));

	(void)snprintf(file, sizeof(file), "%s", path_of("other"));
	write_file("other", good_two, 0666);
	CHECK(run("", "-c", "-f", file) == 0);
	CHECK(printed("other: parsed OK"));
	CHECK((status_of("other").st_mode & 07777) == 0666);
	write_file("other", wrong_text, 0600);
	CHECK(run("", "-c", "-f", file) == 1);
	CHECK(said("other:2: "));
	start();
	CHECK(run("", "-c", "-f", file) == 1);
	CHECK(said("unable to open"));
	CHECK(mkfifo(file, 0600) == 0);
	CHECK(run("", "-c", "-f", file) == 1);
	CHECK(said("not a regular file"));
}

/* -f: another file keeps its owner, group and mode; a new one is 0440. */
static void
test_named(void)
{
	char file[4096];
	struct stat before;
	struct stat after;

	start();
	(void)snprintf(file, sizeof(file), "%s", path_of("other"));
	write_file("other", good_one, 0640);
	before = status_of("other");
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"");
	CHECK(run("", "-f", file, NULL) == 0);
	after = status_of("other");
	CHECK(holds("other", good_two));
	CHECK(after.st_ino != before.st_ino);
	CHECK((after.st_mode & 07777) == 0640);
	CHECK(after.st_uid == getuid() && after.st_gid == getgid());
	CHECK(!exists("etc/sudoers"));

	/* A group of the file's own is kept. */
	if (other_group != getgid()) {
		sudo_test_group = getgid();
		CHECK(chown(file, (uid_t)-1, other_group) == 0);
		editor_is("edit", "echo '# one more' >> \"$f\"");
		CHECK(run("", "-f", file, NULL) == 0);
		CHECK(status_of("other").st_gid == other_group);
		sudo_test_group = other_group;
	}

	/* Unchanged: left as it is, whatever its mode. */
	before = status_of("other");
	editor_is("edit", ":");
	CHECK(run("", "-f", file, NULL) == 0);
	CHECK(printed("unchanged"));
	CHECK(status_of("other").st_ino == before.st_ino);

	/* A new file begins empty, and is not made by an editor that writes nothing. */
	start();
	editor_is("edit", "cp \"$f\" \"$W/seen\"");
	CHECK(run("", "-f", file, NULL) == 0);
	CHECK(printed("unchanged"));
	CHECK(holds("seen", ""));
	CHECK(!exists("other"));

	/* Writing it, even with nothing, makes it. */
	editor_is("edit", ": > \"$f\"");
	CHECK(run("", "-f", file, NULL) == 0);
	CHECK(holds("other", ""));
	CHECK((status_of("other").st_mode & 07777) == 0440);
	CHECK(status_of("other").st_gid == getgid());

	start();
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\n' > \"$f\"");
	CHECK(run("", "-f", file, NULL) == 0);
	CHECK(holds("other", good_one));
	CHECK((status_of("other").st_mode & 07777) == 0440);
	CHECK(status_of("other").st_nlink == 1);
	CHECK(!left_over("."));

	/* A wrong text in a new file: x makes nothing. */
	start();
	editor_is("edit", "printf 'nonsense\\n' > \"$f\"");
	CHECK(run("x\n", "-f", file, NULL) == 1);
	CHECK(!exists("other"));

	/* A file made while the editor ran is not replaced. */
	start();
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"; "
	    "printf 'root ALL=(ALL:ALL) ALL\\n' > \"$W/other\"");
	CHECK(run("", "-f", file, NULL) == 1);
	CHECK(said("busy, try again later"));
	CHECK(said("run/sudo/sudoers."));
	CHECK(holds(copy_of(), good_two));
	CHECK(holds("other", good_one));
	CHECK(!left_over("."));

	/* The file given without -f is the same. */
	start();
	write_file("other", good_one, 0640);
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"");
	CHECK(run("", file, NULL, NULL) == 0);
	CHECK(holds("other", good_two));
	CHECK((status_of("other").st_mode & 07777) == 0640);
	CHECK(run("", "-c", file, NULL) == 0);
	CHECK(printed("other: parsed OK"));
	CHECK(!exists("etc/sudoers"));

	/* /etc/sudoers by -f is /etc/sudoers. */
	start();
	sudoers_put(good_one, 0644);
	(void)snprintf(file, sizeof(file), "%s/etc/./sudoers", work);
	editor_is("edit", ":");
	CHECK(run("", "-f", file, NULL) == 0);
	CHECK((status_of("etc/sudoers").st_mode & 07777) == 0440);
}

/* A link is followed and stays; the file it names is edited or made. */
static void
test_links(void)
{
	start();
	write_file("other", good_one, 0440);
	CHECK(chown(path_of("other"), (uid_t)-1, sudo_test_group) == 0);
	CHECK(symlink("../other", path_of("etc/sudoers")) == 0);
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(S_ISLNK(status_of("etc/sudoers").st_mode));
	CHECK(S_ISREG(status_of("other").st_mode));
	CHECK(holds("other", good_two));
	CHECK((status_of("other").st_mode & 07777) == 0440);

	/* A link to nothing: the file is made where it points. */
	start();
	CHECK(symlink(path_of("other"), path_of("etc/sudoers")) == 0);
	editor_is("edit", "cp \"$f\" \"$W/seen\"; cat \"$W/seen\" > \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(S_ISLNK(status_of("etc/sudoers").st_mode));
	CHECK(S_ISREG(status_of("other").st_mode));
	CHECK((status_of("other").st_mode & 07777) == 0440);
	CHECK(status_of("other").st_gid == sudo_test_group);

	/* A loop cannot be followed. */
	start();
	CHECK(symlink("sudoers", path_of("etc/sudoers")) == 0);
	editor_is("edit", ":");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("etc/sudoers: "));
	CHECK(!exists("log"));
}

/* What is not a file is refused before the editor. */
static void
test_kinds(void)
{
	start();
	CHECK(mkfifo(path_of("etc/sudoers"), 0440) == 0);
	editor_is("edit", ":");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("not a regular file"));
	CHECK(!exists("log"));

	start();
	CHECK(mkdir(path_of("etc/sudoers"), 0700) == 0);
	editor_is("edit", ":");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("not a regular file"));
	CHECK(!exists("log"));
}

/* A file past 64 KiB is edited whole, and the check says it is too large. */
static void
test_size(void)
{
	static char large[70000];
	static char line[] = "# padding padding padding padding padding padding padding\n";
	size_t used;

	used = 0;
	while (used < 66000) {
		(void)strcpy(large + used, line);
		used += strlen(line);
	}

	start();
	sudoers_put(large, 0440);
	editor_is("edit", "cp \"$f\" \"$W/seen\"");
	CHECK(run("x\n", NULL, NULL, NULL) == 1);
	CHECK(said("larger than 64 KiB"));
	CHECK(holds("seen", large));
	CHECK(holds("etc/sudoers", large));

	start();
	sudoers_put(large, 0440);
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\n' > \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(holds("etc/sudoers", good_one));
}

/* Which editor runs, with which words, and how its end counts. */
static void
test_editors(void)
{
	char value[8200];

	/* SUDO_EDITOR before VISUAL before EDITOR; an empty one is passed over. */
	start();
	sudoers_put(good_one, 0440);
	script("first", "echo first >> \"$W/seen\"");
	script("second", "echo second >> \"$W/seen\"");
	script("third", "echo third >> \"$W/seen\"");
	variables(path_of("first"), path_of("second"), path_of("third"));
	CHECK(run("", NULL, NULL, NULL) == 0);
	variables("", path_of("second"), path_of("third"));
	CHECK(run("", NULL, NULL, NULL) == 0);
	variables(NULL, NULL, path_of("third"));
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(holds("seen", "first\nsecond\nthird\n"));

	/* Words between blanks, then the file. */
	start();
	sudoers_put(good_one, 0440);
	script("edit", ":");
	(void)snprintf(value, sizeof(value), "  sh \t %s  one two ", path_of("edit"));
	variables(NULL, NULL, value);
	CHECK(run("", NULL, NULL, NULL) == 0);
	(void)snprintf(value, sizeof(value), "one two %s/run/sudo/sudoers.", work);
	CHECK(strncmp(read_file("log"), value, strlen(value)) == 0);
	CHECK(strlen(read_file("log")) == strlen(value) + 7);

	/* No variable, blanks alone, or a program that is not there: the default one. */
	start();
	sudoers_put(good_one, 0440);
	script("default-editor", "echo default >> \"$W/seen\"");
	CHECK(run("", NULL, NULL, NULL) == 0);
	variables("   ", NULL, NULL);
	CHECK(run("", NULL, NULL, NULL) == 0);
	variables(NULL, NULL, path_of("no-such-editor -x"));
	CHECK(run("", NULL, NULL, NULL) == 0);
	variables(NULL, NULL, "no-such-editor-anywhere");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(holds("seen", "default\ndefault\ndefault\ndefault\n"));

	/* Neither there: said, and nothing changes. */
	start();
	sudoers_put(good_one, 0440);
	variables(NULL, NULL, path_of("no-such-editor"));
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("cannot run the editor"));
	CHECK(holds("etc/sudoers", good_one));
	CHECK(!exists(copy_of()));

	/* One that may not be run is not replaced by the default. */
	start();
	sudoers_put(good_one, 0440);
	script("default-editor", "echo default >> \"$W/seen\"");
	write_file("other", "#!/bin/sh\n", 0600);
	variables(NULL, NULL, path_of("other"));
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("cannot run the editor"));
	CHECK(!exists("seen"));

	/* Its exit status does not matter. */
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"; exit 3");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(holds("etc/sudoers", good_two));

	/* A signal does: nothing changes. */
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"; kill -TERM $$");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("signal 15"));
	CHECK(holds("etc/sudoers", good_one));
	CHECK(!exists(copy_of()));
}

/* One visudo of a file at a time, and others of other files meanwhile. */
static void
test_lock(void)
{
	char file[4096];
	char moved[4096];
	static char names[4096];
	int descriptor;

	start();
	sudoers_put(good_one, 0440);
	write_file("other", good_one, 0600);
	(void)snprintf(file, sizeof(file), "%s", path_of("other"));
	descriptor = open(path_of("etc/sudoers"), O_RDONLY);
	CHECK(descriptor >= 0 && flock(descriptor, LOCK_EX) == 0);
	editor_is("edit", ":");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("busy, try again later"));
	CHECK(!exists("log"));
	CHECK(run("", "-f", file, NULL) == 0);
	CHECK(exists("log"));
	(void)close(descriptor);
	CHECK(run("", NULL, NULL, NULL) == 0);

	/* A new file put at the name between the open and the lock: nothing is edited. */
	start();
	sudoers_put(good_one, 0440);
	write_file("other", good_two, 0440);
	(void)snprintf(names, sizeof(names), "%s", path_of("etc/sudoers"));
	(void)snprintf(moved, sizeof(moved), "%s", path_of("other"));
	move_from = moved;
	move_to = names;
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\n' > \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 1);
	move_from = NULL;
	CHECK(said("busy, try again later"));
	CHECK(!exists("log"));
	CHECK(holds("etc/sudoers", good_two));
}

/* Without /run/sudo, a caller who is not root edits a copy beside the file. */
static void
test_beside(void)
{
	char file[4096];
	char prefix[4096];
	int descriptor;

	if (geteuid() == 0)
		return;
	start();
	write_file("run/sudo", "not a directory\n", 0600);
	(void)snprintf(file, sizeof(file), "%s", path_of("etc/rules"));
	write_file("etc/rules", good_one, 0600);
	editor_is("edit", "stat -c %a \"$f\" > \"$W/count\"; printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"");
	CHECK(run("", "-f", file, NULL) == 0);
	CHECK(holds("etc/rules", good_two));
	CHECK(holds("count", "600\n"));
	(void)snprintf(prefix, sizeof(prefix), "%s/etc/.visudo.", work);
	CHECK(strncmp(read_file("log"), prefix, strlen(prefix)) == 0);
	CHECK(!left_over("etc"));

	/* The file itself carries the lock. */
	descriptor = open(file, O_RDONLY);
	CHECK(descriptor >= 0 && flock(descriptor, LOCK_EX) == 0);
	CHECK(run("", "-f", file, NULL) == 1);
	CHECK(said("busy, try again later"));
	CHECK(!left_over("etc"));
	(void)close(descriptor);

	/* x removes the copy. */
	editor_is("edit", "printf 'nonsense\\n' > \"$f\"");
	CHECK(run("x\n", "-f", file, NULL) == 1);
	CHECK(holds("etc/rules", good_two));
	CHECK(!left_over("etc"));
}

/* A file that cannot be written stays whole, and the edited text is kept. */
static void
test_failures(void)
{
	char file[4096];

	if (geteuid() == 0)
		return;

	/* The directory takes no new file. */
	start();
	CHECK(mkdir(path_of("etc/closed"), 0700) == 0);
	write_file("etc/closed/rules", good_one, 0600);
	(void)snprintf(file, sizeof(file), "%s", path_of("etc/closed/rules"));
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"; chmod 0500 \"$W/etc/closed\"");
	CHECK(run("", "-f", file, NULL) == 1);
	CHECK(said("cannot write"));
	CHECK(said("run/sudo/sudoers."));
	CHECK(holds(copy_of(), good_two));
	CHECK(holds("etc/closed/rules", good_one));
	CHECK(chmod(path_of("etc/closed"), 0700) == 0);

	/* The owner it must get cannot be given: the old file stays. */
	start();
	sudoers_put(good_one, 0440);
	sudo_test_owner = getuid() + 1;
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("cannot write"));
	CHECK(holds("etc/sudoers", good_one));
	CHECK(status_of("etc/sudoers").st_uid == getuid());
	sudo_test_owner = getuid();
}

/* -q says nothing of what a check finds; -s changes nothing. */
static void
test_quiet(void)
{
	char file[4096];

	start();
	(void)snprintf(file, sizeof(file), "%s", path_of("other"));
	sudoers_put(good_one, 0440);
	CHECK(run("", "-cq", NULL, NULL) == 0);
	CHECK(out_text[0] == '\0' && err_text[0] == '\0');
	sudoers_put(good_one, 0666);
	CHECK(run("", "-cq", NULL, NULL) == 1);
	CHECK(out_text[0] == '\0' && err_text[0] == '\0');
	write_file("other", wrong_text, 0600);
	CHECK(run("", "-cq", "-f", file) == 1);
	CHECK(out_text[0] == '\0' && err_text[0] == '\0');
	write_file("other", good_one, 0600);
	CHECK(run("", "-cq", "-f", file) == 0);
	CHECK(out_text[0] == '\0' && err_text[0] == '\0');
	CHECK(run("", "-cs", "-f", file) == 0);
	CHECK(printed("other: parsed OK"));
	start();
	CHECK(run("", "-cq", NULL, NULL) == 1);
	CHECK(said("unable to open"));

	/* In an edit they change nothing: the wrong line is still said. */
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", "printf 'nonsense\\n' > \"$f\"");
	CHECK(run("x\n", "-qs", NULL, NULL) == 1);
	CHECK(said("etc/sudoers:1: "));
}

/*
 * A part of the path, or the file, changed while the editor runs does not turn
 * the edit to another file.  beside: the copy is beside the file.
 */
static void
test_moved(void)
{
	char file[4096];
	int beside;

	if (geteuid() == 0)
		return;
	(void)snprintf(file, sizeof(file), "%s", path_of("etc/d/rules"));
	for (beside = 0; beside < 2; beside++) {
		start();
		if (beside)
			write_file("run/sudo", "not a directory\n", 0600);
		CHECK(mkdir(path_of("etc/d"), 0700) == 0);
		CHECK(mkdir(path_of("etc/away"), 0700) == 0);
		write_file("etc/d/rules", good_one, 0600);
		write_file("etc/away/rules", "# another file\n", 0600);
		editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"; "
		    "mv \"$W/etc/d\" \"$W/etc/d.old\"; ln -s \"$W/etc/away\" \"$W/etc/d\"");
		CHECK(run("", "-f", file, NULL) == 0);
		CHECK(holds("etc/away/rules", "# another file\n"));
		CHECK(holds("etc/d.old/rules", good_two));
		CHECK(!left_over("etc/away"));
		CHECK(!left_over("etc/d.old"));
	}

	/* The name itself made a link to another file: nothing is replaced. */
	start();
	write_file("etc/sudoers", good_one, 0440);
	write_file("other", "# another file\n", 0600);
	editor_is("edit", "printf 'root ALL=(ALL:ALL) ALL\\nkei ALL=ALL\\n' > \"$f\"; ln -sf \"$W/other\" \"$W/etc/sudoers\"");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("busy, try again later"));
	CHECK(holds("other", "# another file\n"));
	CHECK(S_ISLNK(status_of("etc/sudoers").st_mode));
	CHECK(holds(copy_of(), good_two));
	CHECK(!left_over("etc"));
}

/* An empty copy of a file that was not, and a copy that is no file. */
static void
test_copy_kinds(void)
{
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", ": > \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("left an empty file"));
	CHECK(holds("etc/sudoers", good_one));
	CHECK(!exists(copy_of()));

	/* After e as well. */
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", "if test -e \"$W/count\"; then : > \"$f\"; else : > \"$W/count\"; printf 'nonsense\\n' > \"$f\"; fi");
	CHECK(run("e\n", NULL, NULL, NULL) == 1);
	CHECK(said("left an empty file"));
	CHECK(holds("etc/sudoers", good_one));

	/* The rule a new /etc/sudoers begins with is not emptied either. */
	start();
	editor_is("edit", ": > \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("left an empty file"));
	CHECK(!exists("etc/sudoers"));
	CHECK(!exists(copy_of()));

	/* A file that was empty may stay so. */
	start();
	sudoers_put("", 0644);
	editor_is("edit", ":");
	CHECK(run("", NULL, NULL, NULL) == 0);
	CHECK(holds("etc/sudoers", ""));
	CHECK((status_of("etc/sudoers").st_mode & 07777) == 0440);

	/* A FIFO in the copy's place is not read as an empty file. */
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", "mv \"$f\" \"$W/moved\"; mkfifo \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("not a regular file"));
	CHECK(holds("etc/sudoers", good_one));
	CHECK(!exists(copy_of()));
	remove_tree(path_of("moved"));

	/* A new file too. */
	start();
	editor_is("edit", "mv \"$f\" \"$W/moved\"; mkfifo \"$f\"");
	CHECK(run("", NULL, NULL, NULL) == 1);
	CHECK(said("not a regular file"));
	CHECK(!exists("etc/sudoers"));
	remove_tree(path_of("moved"));
}

/* A signal that ends visudo takes the copy with it; then it ends by that signal. */
static void
test_signals(void)
{
	char file[4096];

	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", "printf 'nonsense\\n' > \"$f\"; kill -HUP $PPID");
	CHECK(run("", NULL, NULL, NULL) == 128 + SIGHUP);
	CHECK(!exists(copy_of()));
	CHECK(holds("etc/sudoers", good_one));

	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", "printf 'nonsense\\n' > \"$f\"; kill -TERM $PPID");
	CHECK(run("", NULL, NULL, NULL) == 128 + SIGTERM);
	CHECK(!exists(copy_of()));
	CHECK(holds("etc/sudoers", good_one));

	/* An interrupt at the question: the editor's end comes first, then the signals. */
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", "printf 'nonsense\\n' > \"$f\"; "
	    "( sleep 1; while kill -INT $PPID 2>/dev/null; do sleep 1; done ) > /dev/null 2>&1 &");
	CHECK(run(NULL, NULL, NULL, NULL) == 128 + SIGINT);
	CHECK(said("What now? "));
	CHECK(!exists(copy_of()));
	CHECK(holds("etc/sudoers", good_one));

	/* So does a quit. */
	start();
	sudoers_put(good_one, 0440);
	editor_is("edit", "printf 'nonsense\\n' > \"$f\"; "
	    "( sleep 1; while kill -QUIT $PPID 2>/dev/null; do sleep 1; done ) > /dev/null 2>&1 &");
	CHECK(run(NULL, NULL, NULL, NULL) == 128 + SIGQUIT);
	CHECK(!exists(copy_of()));
	CHECK(holds("etc/sudoers", good_one));

	/* The copy beside the file goes too. */
	if (geteuid() == 0)
		return;
	start();
	write_file("run/sudo", "not a directory\n", 0600);
	write_file("etc/rules", good_one, 0600);
	(void)snprintf(file, sizeof(file), "%s", path_of("etc/rules"));
	editor_is("edit", "kill -HUP $PPID");
	CHECK(run("", "-f", file, NULL) == 128 + SIGHUP);
	CHECK(!left_over("etc"));
	CHECK(holds("etc/rules", good_one));
}

static void
test_usage(void)
{
	start();
	editor_is("edit", ":");
	CHECK(run("", "-x", NULL, NULL) == 1);
	CHECK(said("usage: visudo [-cqs] [-f file | file]"));
	CHECK(run("", "extra", "more", NULL) == 1);
	CHECK(said("usage: visudo [-cqs] [-f file | file]"));
	CHECK(run("", "-f", "one", "two") == 1);
	CHECK(said("usage: visudo [-cqs] [-f file | file]"));
	CHECK(run("", "-f", NULL, NULL) == 1);
	CHECK(!exists("log"));
	CHECK(!exists("etc/sudoers"));
}
