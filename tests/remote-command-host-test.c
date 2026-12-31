/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of the remotefiles command (command.h) with the real parent and
 * its children.  This program plays the compositor and the user: it runs the
 * command, starts remotefilesd when the held marker appears (after a delay
 * where a test says so), types on a terminal of its own, and reads what the
 * command said.  The parent's protocols, secret store and kernel are
 * tests/remote-command-fakes.c and tests/cloud-kernel-fake.c.
 *
 *   remote-command-host-test DIRECTORY REMOTEFILES REMOTEFILESD
 *
 * Run through tests/remote-command-host-test.sh.
 */

#include "userland/desktop/libonline/json.h"

#include <dirent.h>
#include <errno.h>
#include "userland/desktop/remotefiles/words.h"

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define PASSWORD	"swordfish"
#define TEXT_SIZE	65536U
#define ARGUMENTS_MOST	16

/* One home: the user's directory, and the parent the compositor keeps for it. */
struct home {
	char path[1024];
	pid_t daemon;			/* 0: none runs */
	int64_t seen_ms;		/* when held was first seen; 0: not yet */
	int delay_ms;			/* from then until the parent starts */
	int daemon_status;		/* of the last parent that ended */
	int started;			/* how often it was started */
};

/* What one run of the command came to. */
struct outcome {
	int status;			/* the exit status, or 128 and the signal */
	char out[TEXT_SIZE];
	char err[TEXT_SIZE];
};

/* One exchange on the terminal: wait for expect, look at the echo, type send. */
struct step {
	const char *expect;
	const char *send;
	int echo;			/* what the echo must be then: 0, 1 or -1 for any */
};

static int failures;
static char command_path[PATH_MAX];
static char daemon_path[PATH_MAX];
static char everything[1U << 20];	/* all that the command ever said */
static size_t everything_length;
static const char *terminal_password;	/* given to a command on a terminal on descriptor 5 */

static void expect(const char *what, int good);
static void expect_status(const char *what, const struct outcome *outcome, int status);
static void expect_has(const char *what, const char *text, const char *part);
static void expect_lacks(const char *what, const char *text, const char *part);
static void expect_text(const char *what, const char *got, const char *want);
static void expect_number(const char *what, long got, long want);
static int64_t now_ms(void);
static void pause_ms(int milliseconds);
static void home_path(const struct home *home, const char *below, char *path);
static int home_exists(const struct home *home, const char *below);
static void home_write(const struct home *home, const char *below, const char *text);
static size_t home_read(const struct home *home, const char *below, char *text, size_t size);
static void home_make(struct home *home, const char *base, const char *name);
static void child_environment(const struct home *home);
static void tend(struct home *home);
static void show_stacks(const char *what, pid_t pid);
static void show_one_stack(const char *what, pid_t pid);
static void stop(struct home *home);
static pid_t start_command(const struct home *home, char *const *arguments, const char *password);
static void collect(const struct home *home, struct outcome *outcome, int wait_status);
static void heard(const char *text, size_t length);
static void run(struct home *home, struct outcome *outcome, const char *password, ...);
static void run_terminal(struct home *home, struct outcome *outcome, const struct step *steps, int count, ...);
static int find_id(const struct home *home, const char *name, char *id, size_t size);
static void read_list(const struct home *home, char *text, size_t size);
static void scan_tree(const struct home *home, const char *below);
static void test_usage(struct home *home);
static void test_basic(struct home *home);
static void test_busy(struct home *home);
static void test_password(struct home *home);
static void test_terminal(struct home *home);
static void test_refusals(struct home *home);
static void test_remove(struct home *home);
static void test_broken(const char *base);
static void test_start_delays(const char *base);
static void test_shares(struct home *home);
static void test_untold(const char *base, const char *still);
static void expect_words(const char *scheme, const char *word, const char *want);
static void test_words(void);

int
main(
	int argc,
	char **argv)
{
	struct home home;

	signal(SIGPIPE, SIG_IGN);
	if (argc != 5) {
		fprintf(stderr, "usage: %s directory remotefiles remotefilesd remotefilesd-that-tells-once\n", argv[0]);
		return 2;
	}
	snprintf(command_path, sizeof(command_path), "%s", argv[2]);
	snprintf(daemon_path, sizeof(daemon_path), "%s", argv[3]);
	memset(&home, 0, sizeof(home));
	home_make(&home, argv[1], "");

	test_words();
	test_usage(&home);
	test_basic(&home);
	test_busy(&home);
	test_password(&home);
	test_terminal(&home);
	test_refusals(&home);
	test_remove(&home);
	test_shares(&home);
	stop(&home);
	scan_tree(&home, "");
	test_broken(argv[1]);
	test_start_delays(argv[1]);
	test_untold(argv[1], argv[4]);

	expect("no password in what was said", memmem(everything, everything_length, PASSWORD, strlen(PASSWORD)) == NULL);
	expect("no password left in the heap", memmem(everything, everything_length, "secret left", 11) == NULL);
	if (failures != 0) {
		fprintf(stderr, "%d checks failed in %s\n", failures, argv[1]);
		return 1;
	}

	return 0;
}

static void
expect(
	const char *what,
	int good)
{
	if (good != 0)
		return;
	fprintf(stderr, "FAIL: %s\n", what);
	failures++;
}

static void
expect_status(
	const char *what,
	const struct outcome *outcome,
	int status)
{
	if (outcome->status == status)
		return;
	fprintf(stderr, "FAIL: %s: status %d, not %d\n  out: %s\n  err: %s\n", what, outcome->status, status, outcome->out, outcome->err);
	failures++;
}

static void
expect_has(
	const char *what,
	const char *text,
	const char *part)
{
	if (strstr(text, part) != NULL)
		return;
	fprintf(stderr, "FAIL: %s: \"%s\" lacks \"%s\"\n", what, text, part);
	failures++;
}

static void
expect_lacks(
	const char *what,
	const char *text,
	const char *part)
{
	if (strstr(text, part) == NULL)
		return;
	fprintf(stderr, "FAIL: %s: \"%s\" has \"%s\"\n", what, text, part);
	failures++;
}

static void
expect_number(
	const char *what,
	long got,
	long want)
{
	if (got == want)
		return;
	fprintf(stderr, "FAIL: %s: %ld, not %ld\n", what, got, want);
	failures++;
}

static void
expect_text(
	const char *what,
	const char *got,
	const char *want)
{
	if (strcmp(got, want) == 0)
		return;
	fprintf(stderr, "FAIL: %s: \"%s\", not \"%s\"\n", what, got, want);
	failures++;
}

static int64_t
now_ms(
	void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void
pause_ms(
	int milliseconds)
{
	struct timespec wait;

	wait.tv_sec = milliseconds / 1000;
	wait.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	nanosleep(&wait, NULL);
}

static void
home_path(
	const struct home *home,
	const char *below,
	char *path)
{
	snprintf(path, PATH_MAX, "%s/%s", home->path, below);
}

static int
home_exists(
	const struct home *home,
	const char *below)
{
	char path[PATH_MAX];
	struct stat status;

	home_path(home, below, path);
	return lstat(path, &status) == 0;
}

static void
home_write(
	const struct home *home,
	const char *below,
	const char *text)
{
	char path[PATH_MAX];
	FILE *file;

	home_path(home, below, path);
	file = fopen(path, "w");
	if (file == NULL) {
		expect("a test file is written", 0);
		return;
	}
	fputs(text, file);
	fclose(file);
}

static size_t
home_read(
	const struct home *home,
	const char *below,
	char *text,
	size_t size)
{
	char path[PATH_MAX];
	FILE *file;
	size_t length;

	home_path(home, below, path);
	text[0] = '\0';
	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	length = fread(text, 1, size - 1U, file);
	fclose(file);
	text[length] = '\0';
	return length;
}

static void
home_make(
	struct home *home,
	const char *base,
	const char *name)
{
	char path[PATH_MAX];

	if (name[0] != '\0')
		snprintf(home->path, sizeof(home->path), "%s/%s", base, name);
	else
		snprintf(home->path, sizeof(home->path), "%s", base);
	mkdir(home->path, 0700);
	home_path(home, "secrets", path);
	mkdir(path, 0700);
}

static void
child_environment(
	const struct home *home)
{
	setenv("HOME", home->path, 1);
	setenv("XDG_RUNTIME_DIR", home->path, 1);
	unsetenv("WAYLAND_DISPLAY");
	unsetenv("WAYLAND_SOCKET");
}

/* What the compositor does: keeps the parent while held is there. */
static void
tend(
	struct home *home)
{
	char path[PATH_MAX];
	char *arguments[2];
	int status;
	int descriptor;
	pid_t ended;

	if (home->daemon != 0) {
		ended = waitpid(home->daemon, &status, WNOHANG);
		if (ended != home->daemon)
			return;
		home->daemon = 0;
		home->daemon_status = status;
		home->seen_ms = 0;
	}
	if (home_exists(home, ".local/share/keiland/remote/held") == 0) {
		home->seen_ms = 0;
		return;
	}
	if (home->seen_ms == 0)
		home->seen_ms = now_ms();
	if (now_ms() - home->seen_ms < home->delay_ms)
		return;
	home->daemon = fork();
	if (home->daemon == 0) {
		child_environment(home);
		home_path(home, "daemon-err", path);
		descriptor = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
		dup2(descriptor, 2);
		descriptor = open("/dev/null", O_RDWR);
		dup2(descriptor, 0);
		dup2(descriptor, 1);
		arguments[0] = daemon_path;
		arguments[1] = NULL;
		execv(daemon_path, arguments);
		_exit(127);
	}
	home->started++;
}

/* Says where the threads of a process stand, when a debugger is on this system. */
static void
show_one_stack(
	const char *what,
	pid_t pid)
{
	char number[32];
	int64_t end;
	int status;
	pid_t debugger;

	fprintf(stderr, "-- stacks of %s, process %ld --\n", what, (long)pid);
	(void)fflush(stderr);
	snprintf(number, sizeof(number), "%ld", (long)pid);
	debugger = fork();
	if (debugger == 0) {
		dup2(2, 1);
		execlp("gdb", "gdb", "-batch", "-nx", "-p", number, "-ex", "thread apply all backtrace 24", (char *)NULL);
		_exit(127);
	}
	if (debugger < 0)
		return;
	end = now_ms() + 60000;
	while (waitpid(debugger, &status, WNOHANG) != debugger) {
		if (now_ms() > end) {
			kill(debugger, SIGKILL);
			waitpid(debugger, &status, 0);
			break;
		}
		pause_ms(20);
	}
}

/* A process that did not end in time, and those it started. */
static void
show_stacks(
	const char *what,
	pid_t pid)
{
	char path[PATH_MAX];
	FILE *file;
	long child;

	if (pid == 0)
		return;
	show_one_stack(what, pid);
	snprintf(path, sizeof(path), "/proc/%ld/task/%ld/children", (long)pid, (long)pid);
	file = fopen(path, "r");
	if (file == NULL)
		return;
	while (fscanf(file, "%ld", &child) == 1)
		show_one_stack("a child of it", (pid_t)child);
	(void)fclose(file);
}

/* Ends the parent as a logout does. */
static void
stop(
	struct home *home)
{
	int64_t end;
	int status;
	pid_t ended;

	if (home->daemon == 0)
		return;
	kill(home->daemon, SIGTERM);
	end = now_ms() + 10000;
	for (;;) {
		ended = waitpid(home->daemon, &status, WNOHANG);
		if (ended == home->daemon)
			break;
		if (now_ms() > end) {
			expect("the parent ends at SIGTERM", 0);
			kill(home->daemon, SIGKILL);
			waitpid(home->daemon, &status, 0);
			break;
		}
		pause_ms(20);
	}
	expect("the parent ended well", WIFEXITED(status) && WEXITSTATUS(status) == 0);
	home->daemon = 0;
}

/* Starts the command without a terminal; a password goes on descriptor 5. */
static pid_t
start_command(
	const struct home *home,
	char *const *arguments,
	const char *password)
{
	char path[PATH_MAX];
	int pipes[2] = { -1, -1 };
	int descriptor;
	pid_t pid;
	ssize_t written;

	if (password != NULL) {
		if (pipe(pipes) != 0)
			return 0;
		written = write(pipes[1], password, strlen(password));
		written = write(pipes[1], "\n", 1);
		(void)written;
		close(pipes[1]);
	}
	pid = fork();
	if (pid == 0) {
		child_environment(home);
		descriptor = open("/dev/null", O_RDONLY);
		dup2(descriptor, 0);
		home_path(home, "out", path);
		descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		dup2(descriptor, 1);
		home_path(home, "err", path);
		descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		dup2(descriptor, 2);
		if (password != NULL)
			dup2(pipes[0], 5);
		execv(command_path, arguments);
		_exit(127);
	}
	if (password != NULL)
		close(pipes[0]);
	return pid;
}

static void
heard(
	const char *text,
	size_t length)
{
	if (everything_length + length >= sizeof(everything))
		return;
	memcpy(everything + everything_length, text, length);
	everything_length += length;
}

static void
collect(
	const struct home *home,
	struct outcome *outcome,
	int wait_status)
{
	size_t length;

	outcome->status = WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : 128 + WTERMSIG(wait_status);
	length = home_read(home, "out", outcome->out, sizeof(outcome->out));
	heard(outcome->out, length);
	length = home_read(home, "err", outcome->err, sizeof(outcome->err));
	heard(outcome->err, length);
}

/* Runs the command and waits for it, keeping the parent meanwhile; the arguments end with NULL. */
static void
run(
	struct home *home,
	struct outcome *outcome,
	const char *password,
	...)
{
	char *arguments[ARGUMENTS_MOST];
	va_list list;
	int64_t end;
	int count;
	int status;
	pid_t pid;
	pid_t ended;

	count = 0;
	arguments[count++] = command_path;
	va_start(list, password);
	while (count < ARGUMENTS_MOST - 1) {
		arguments[count] = va_arg(list, char *);
		if (arguments[count] == NULL)
			break;
		count++;
	}
	va_end(list);
	arguments[count] = NULL;

	pid = start_command(home, arguments, password);
	end = now_ms() + 60000;
	for (;;) {
		tend(home);
		ended = waitpid(pid, &status, WNOHANG);
		if (ended == pid)
			break;
		if (now_ms() > end) {
			expect("the command ends", 0);
			show_stacks("the command", pid);
			show_stacks("the parent", home->daemon);
			kill(pid, SIGKILL);
			waitpid(pid, &status, 0);
			break;
		}
		pause_ms(10);
	}
	collect(home, outcome, status);
}

/* Runs the command on a terminal of its own and types at its prompts; the arguments end with NULL. */
static void
run_terminal(
	struct home *home,
	struct outcome *outcome,
	const struct step *steps,
	int count,
	...)
{
	char *arguments[ARGUMENTS_MOST];
	struct pollfd descriptor;
	struct termios settings;
	va_list list;
	char *found;
	int64_t end;
	size_t used;
	size_t seen;
	ssize_t length;
	ssize_t written;
	int master;
	int slave;
	int status;
	int argument;
	int index;
	int echo;
	int pipes[2] = { -1, -1 };
	pid_t pid;
	pid_t ended;

	argument = 0;
	arguments[argument++] = command_path;
	va_start(list, count);
	while (argument < ARGUMENTS_MOST - 1) {
		arguments[argument] = va_arg(list, char *);
		if (arguments[argument] == NULL)
			break;
		argument++;
	}
	va_end(list);
	arguments[argument] = NULL;

	memset(outcome, 0, sizeof(*outcome));
	if (openpty(&master, &slave, NULL, NULL, NULL) != 0) {
		expect("a terminal is made", 0);
		return;
	}
	if (terminal_password != NULL) {
		expect("a pipe is made", pipe(pipes) == 0);
		written = write(pipes[1], terminal_password, strlen(terminal_password));
		written = write(pipes[1], "\n", 1);
		(void)written;
		close(pipes[1]);
	}
	pid = fork();
	if (pid == 0) {
		child_environment(home);
		setsid();
		ioctl(slave, TIOCSCTTY, 0);
		dup2(slave, 0);
		dup2(slave, 1);
		dup2(slave, 2);
		close(master);
		close(slave);
		if (pipes[0] >= 0)
			dup2(pipes[0], 5);
		execv(command_path, arguments);
		_exit(127);
	}

	if (pipes[0] >= 0)
		close(pipes[0]);
	used = 0;
	seen = 0;
	index = 0;
	end = now_ms() + 60000;
	for (;;) {
		tend(home);
		descriptor.fd = master;
		descriptor.events = POLLIN;
		descriptor.revents = 0;
		if (poll(&descriptor, 1, 10) > 0 && used + 1U < sizeof(outcome->out)) {
			length = read(master, outcome->out + used, sizeof(outcome->out) - 1U - used);
			if (length > 0) {
				used += (size_t)length;
				outcome->out[used] = '\0';
			}
		}
		if (index < count) {
			found = strstr(outcome->out + seen, steps[index].expect);
			if (found != NULL) {
				seen = (size_t)(found - outcome->out) + strlen(steps[index].expect);

				/* The prompt is written after the echo was set. */
				if (steps[index].echo >= 0 && tcgetattr(slave, &settings) == 0) {
					echo = (settings.c_lflag & ECHO) != 0;
					expect(steps[index].echo != 0 ? "the echo is on at the prompt" : "the echo is off at the prompt",
					       echo == steps[index].echo);
				}
				written = write(master, steps[index].send, strlen(steps[index].send));
				(void)written;
				index++;
				continue;
			}
		}
		ended = waitpid(pid, &status, WNOHANG);
		if (ended == pid) {
			/* What it wrote last. */
			descriptor.revents = 0;
			while (poll(&descriptor, 1, 100) > 0 && used + 1U < sizeof(outcome->out)) {
				length = read(master, outcome->out + used, sizeof(outcome->out) - 1U - used);
				if (length <= 0)
					break;
				used += (size_t)length;
				outcome->out[used] = '\0';
			}
			break;
		}
		if (now_ms() > end) {
			expect("the command on a terminal ends", 0);
			show_stacks("the command", pid);
			show_stacks("the parent", home->daemon);
			kill(pid, SIGKILL);
			waitpid(pid, &status, 0);
			break;
		}
	}
	expect("every prompt came", index == count);
	if (tcgetattr(slave, &settings) == 0)
		expect("the echo is back", (settings.c_lflag & ECHO) != 0);
	outcome->status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
	heard(outcome->out, used);
	close(master);
	close(slave);
}

/* The id of the registration of a name, from the list's file. */
static int
find_id(
	const struct home *home,
	const char *name,
	char *id,
	size_t size)
{
	static char text[TEXT_SIZE];
	struct mj_value *root;
	struct mj_value *servers;
	struct mj_value *server;
	const char *found;
	const char *kept;
	size_t length;
	int result;

	id[0] = '\0';
	length = home_read(home, ".config/keiland/remote-servers.json", text, sizeof(text));
	root = NULL;
	if (ol_json_parse(text, length, &root) != 0)
		return 0;
	result = 0;
	servers = ol_json_array(root, "servers");
	for (server = servers != NULL ? servers->child : NULL; server != NULL; server = server->next) {
		found = ol_json_text(server, "name");
		kept = ol_json_text(server, "id");
		if (found != NULL && kept != NULL && strcmp(found, name) == 0) {
			snprintf(id, size, "%s", kept);
			result = 1;
		}
	}
	mj_free(root);
	return result;
}

static void
read_list(
	const struct home *home,
	char *text,
	size_t size)
{
	home_read(home, ".config/keiland/remote-servers.json", text, size);
}

/* Looks through every file but the secret store's for the password. */
static void
scan_tree(
	const struct home *home,
	const char *below)
{
	char path[PATH_MAX];
	char name[PATH_MAX];
	static char bytes[1U << 20];
	struct dirent *found;
	struct stat status;
	size_t length;
	FILE *file;
	DIR *folder;

	home_path(home, below, path);
	folder = opendir(path);
	if (folder == NULL)
		return;
	for (;;) {
		found = readdir(folder);
		if (found == NULL)
			break;
		if (strcmp(found->d_name, ".") == 0 || strcmp(found->d_name, "..") == 0 || strcmp(found->d_name, "secrets") == 0)
			continue;
		snprintf(name, sizeof(name), "%s%s%s", below, below[0] != '\0' ? "/" : "", found->d_name);
		home_path(home, name, path);
		if (lstat(path, &status) != 0)
			continue;
		if (S_ISDIR(status.st_mode)) {
			scan_tree(home, name);
			continue;
		}
		if (!S_ISREG(status.st_mode))
			continue;
		file = fopen(path, "r");
		if (file == NULL)
			continue;
		length = fread(bytes, 1, sizeof(bytes), file);
		fclose(file);
		if (memmem(bytes, length, PASSWORD, strlen(PASSWORD)) != NULL) {
			fprintf(stderr, "FAIL: the password is in %s\n", path);
			failures++;
		}
	}
	closedir(folder);
}

/* How it is called, and what an empty list does. */
static void
test_usage(
	struct home *home)
{
	static struct outcome out;

	run(home, &out, NULL, NULL);
	expect_status("no verb", &out, 2);
	expect_has("usage", out.err, "usage: remotefiles add URL");
	run(home, &out, NULL, "bogus", NULL);
	expect_status("an unknown verb", &out, 2);
	run(home, &out, NULL, "list", "extra", NULL);
	expect_status("list takes nothing", &out, 2);
	run(home, &out, NULL, "add", NULL);
	expect_status("add needs a URL", &out, 2);
	run(home, &out, NULL, "add", "not-a-url", NULL);
	expect_status("a bad URL", &out, 2);
	expect_has("a bad URL is told", out.err, "not the URL of a server");
	run(home, &out, NULL, "add", "sftp://tester:pw@openhost", NULL);
	expect_status("a URL with a password", &out, 2);
	run(home, &out, NULL, "connect", "x", "--force", NULL);
	expect_status("an option of another verb", &out, 2);
	run(home, &out, NULL, "add", "sftp://openhost", "--password-fd", "x", NULL);
	expect_status("a descriptor that is no number", &out, 2);

	/* Nothing registered: nothing is started. */
	run(home, &out, NULL, "list", NULL);
	expect_status("an empty list", &out, 0);
	expect_text("an empty list prints nothing", out.out, "");
	run(home, &out, NULL, "connect", "nobody", NULL);
	expect_status("an unknown name", &out, 1);
	expect_has("an unknown name is told", out.err, "no server is named \"nobody\"");
	expect("nothing was started", home->started == 0 && home_exists(home, ".local/share/keiland/remote/held") == 0);
}

/* add, list, connect and disconnect with a server that asks nothing. */
static void
test_basic(
	struct home *home)
{
	static struct outcome out;
	char text[TEXT_SIZE];
	char want[PATH_MAX * 2];

	run(home, &out, NULL, "add", "sftp://tester@openhost", "--name", "plain", "--no-connect", NULL);
	expect_status("add without connecting", &out, 0);
	expect_text("saved", out.out, "Saved \"plain\".\n");
	expect("the parent was started", home->started == 1);

	run(home, &out, NULL, "list", NULL);
	expect_status("list", &out, 0);
	expect_text("a server that is off", out.out, "plain\toff\tsftp://tester@openhost\t\n");

	run(home, &out, NULL, "connect", "plain", NULL);
	expect_status("connect", &out, 0);
	snprintf(want, sizeof(want), "Connected: %s/Servers/plain\n", home->path);
	expect_text("connected", out.out, want);
	expect("mounted", home_exists(home, "Servers/plain"));
	run(home, &out, NULL, "connect", "PLAIN", NULL);
	expect_status("connect again, the name in capitals", &out, 0);
	expect_text("connected already", out.out, want);

	run(home, &out, NULL, "list", NULL);
	snprintf(want, sizeof(want), "plain\tconnected\tsftp://tester@openhost\t%s/Servers/plain\n", home->path);
	expect_text("a server that is connected", out.out, want);

	run(home, &out, NULL, "add", "sftp://tester@openhost2", "--name", "plain", NULL);
	expect_status("a name that is taken", &out, 1);
	expect_has("the name is told", out.err, "a server named \"plain\" is already there");

	run(home, &out, NULL, "add", "sftp://tester@openhost3", "--name", "quiet", "--no-connect", "--no-login", NULL);
	expect_status("add for no login", &out, 0);
	read_list(home, text, sizeof(text));
	expect_has("automatic is off", text, "\"automatic\": false");
	run(home, &out, NULL, "remove", "quiet", NULL);
	expect_status("remove", &out, 0);
	read_list(home, text, sizeof(text));
	expect_lacks("removed from the list", text, "quiet");

	run(home, &out, NULL, "disconnect", "plain", NULL);
	expect_status("disconnect", &out, 0);
	expect_text("silent", out.out, "");
	run(home, &out, NULL, "disconnect", "plain", NULL);
	expect_status("disconnect what is not connected", &out, 0);
}

/* A file a program holds open. */
static void
test_busy(
	struct home *home)
{
	static struct outcome out;

	run(home, &out, NULL, "connect", "plain", NULL);
	expect_status("connect", &out, 0);
	home_write(home, "busy", "2");
	run(home, &out, NULL, "disconnect", "plain", NULL);
	expect_status("files are open", &out, 1);
	expect_text("two files", out.err, "remotefiles: 2 files are open. Use --force to disconnect anyway.\n");
	run(home, &out, NULL, "remove", "plain", NULL);
	expect_status("remove with files open", &out, 1);
	expect_has("remove says so", out.err, "files are open");
	home_write(home, "busy", "1");
	run(home, &out, NULL, "disconnect", "plain", NULL);
	expect_has("one file", out.err, "1 file is open.");
	run(home, &out, NULL, "list", NULL);
	expect_has("still connected", out.out, "plain\tconnected\t");
	run(home, &out, NULL, "disconnect", "plain", "--force", NULL);
	expect_status("forced", &out, 0);
	home_write(home, "busy", "0");
}

/* Passwords by a descriptor and from the store, without a terminal. */
static void
test_password(
	struct home *home)
{
	static struct outcome out;

	run(home, &out, PASSWORD, "add", "sftp://tester@secrethost", "--name", "fd", "--password-fd", "5", NULL);
	expect_status("a password by a descriptor", &out, 0);
	expect_has("connected", out.out, "Connected: ");
	run(home, &out, NULL, "disconnect", "fd", NULL);
	expect_status("disconnect", &out, 0);
	run(home, &out, NULL, "connect", "fd", NULL);
	expect_status("the kept password", &out, 0);
	run(home, &out, NULL, "remove", "fd", NULL);
	expect_status("remove a connected one", &out, 0);

	run(home, &out, "wrong", "add", "sftp://tester@secretbad", "--name", "bad", "--password-fd", "5", NULL);
	expect_status("a wrong password", &out, 1);
	expect_has("saved but not connected", out.out, "Saved \"bad\", but it is not connected.");
	expect_has("the password is not right", out.err, "password is not right");
	run(home, &out, NULL, "remove", "bad", NULL);
	expect_status("remove it", &out, 0);

	run(home, &out, NULL, "add", "sftp://tester@secretnone", "--name", "none", NULL);
	expect_status("nobody to ask", &out, 1);
	expect_has("needs an answer", out.err, "needs your answer");
	run(home, &out, NULL, "remove", "none", NULL);
	expect_status("remove it", &out, 0);
}

/* The questions on a terminal. */
static void
test_terminal(
	struct home *home)
{
	static struct outcome out;
	static const struct step typed[] = {
		{ "Password for tester@secrettty: ", PASSWORD "\n", 0 }
	};
	static const struct step again[] = {
		{ "Password for tester@secretagain: ", "wrong\n", 0 },
		{ "That was not right.\r\nPassword for tester@secretagain: ", PASSWORD "\n", 0 }
	};
	static const struct step taken[] = {
		{ "Connect? (yes/no): ", "maybe\n", 1 },
		{ "Type yes or no: ", "yes\n", 1 }
	};
	static const struct step refused[] = {
		{ "Its key is ED25519 SHA256:abc.\r\nConnect? (yes/no): ", "no\n", 1 }
	};
	static const struct step interrupted[] = {
		{ "Password for tester@secretint: ", "half\x03", 0 }
	};
	static const struct step ended[] = {
		{ "Password for tester@secretint: ", "\x04", 0 }
	};

	run_terminal(home, &out, typed, 1, "add", "sftp://tester@secrettty", "--name", "tty", "--no-remember", NULL);
	expect_status("a typed password", &out, 0);
	expect_has("connected", out.out, "Connected: ");
	run_terminal(home, &out, NULL, 0, "remove", "tty", NULL);
	expect_status("remove it", &out, 0);

	run_terminal(home, &out, again, 2, "add", "sftp://tester@secretagain", "--name", "again", NULL);
	expect_status("wrong then right", &out, 0);
	run_terminal(home, &out, NULL, 0, "remove", "again", NULL);
	expect_status("remove it", &out, 0);

	run_terminal(home, &out, taken, 2, "add", "sftp://tester@newkeyyes", "--name", "key", NULL);
	expect_status("a new key taken", &out, 0);
	run_terminal(home, &out, NULL, 0, "remove", "key", NULL);
	expect_status("remove it", &out, 0);

	run_terminal(home, &out, refused, 1, "add", "sftp://tester@newkeyno", "--name", "nokey", NULL);
	expect_status("a new key refused", &out, 1);
	expect_has("canceled", out.out, "canceled");
	run_terminal(home, &out, NULL, 0, "remove", "nokey", NULL);
	expect_status("remove it", &out, 0);

	run(home, &out, NULL, "add", "sftp://tester@secretint", "--name", "int", "--no-connect", NULL);
	expect_status("saved", &out, 0);
	run_terminal(home, &out, interrupted, 1, "connect", "int", NULL);
	expect_status("SIGINT at the prompt", &out, 128 + SIGINT);
	expect_lacks("what was typed is not shown", out.out, "half");
	run_terminal(home, &out, ended, 1, "connect", "int", NULL);
	expect_status("the end of input", &out, 1);
	expect_has("canceled", out.out, "canceled");
	run(home, &out, NULL, "remove", "int", NULL);
	expect_status("remove it", &out, 0);
}

/* Servers that do not take the connection. */
static void
test_refusals(
	struct home *home)
{
	static struct outcome out;

	run(home, &out, NULL, "add", "sftp://tester@err-refused", "--name", "ref", NULL);
	expect_status("refused", &out, 1);
	expect_has("why", out.err, "\"err-refused\" does not accept connections on port 22.");
	expect_has("it keeps trying", out.err, "keeps trying in the background and may connect later");
	expect_has("saved", out.out, "Saved \"ref\", but it is not connected.");
	run(home, &out, NULL, "list", NULL);
	expect_has("offline", out.out, "ref\toffline\t");
	run(home, &out, NULL, "connect", "ref", NULL);
	expect_status("refused again", &out, 1);
	run(home, &out, NULL, "remove", "ref", NULL);
	expect_status("remove it", &out, 0);

	run(home, &out, NULL, "add", "sftp://tester@err-password", "--name", "perm", NULL);
	expect_status("the sign-in refused", &out, 1);
	expect_has("why", out.err, "The user name or the password is not right.");
	expect_has("the server's words", out.err, "(password: no)");
	expect_lacks("failed does not try", out.err, "keeps trying");
	run(home, &out, NULL, "connect", "perm", NULL);
	expect_status("refused again", &out, 1);
	run(home, &out, NULL, "remove", "perm", NULL);
	expect_status("remove it", &out, 0);
}

/* Changes that were not sent are not lost without --discard. */
static void
test_remove(
	struct home *home)
{
	static struct outcome out;
	char id[32];
	char path[PATH_MAX];
	char below[PATH_MAX];
	char text[TEXT_SIZE];

	run(home, &out, NULL, "connect", "plain", NULL);
	expect_status("connect", &out, 0);
	expect("the id is found", find_id(home, "plain", id, sizeof(id)));
	snprintf(below, sizeof(below), ".local/share/keiland/remote/%s/edit", id);
	home_path(home, below, path);
	mkdir(path, 0700);
	snprintf(below, sizeof(below), ".local/share/keiland/remote/%s/edit/1", id);
	home_write(home, below, "change");

	run(home, &out, NULL, "remove", "plain", NULL);
	expect_status("changes not sent", &out, 1);
	expect_text("told", out.err, "remotefiles: 1 change made to \"plain\" was not sent and would be lost. Use --discard to remove it anyway.\n");
	read_list(home, text, sizeof(text));
	expect_has("kept", text, "plain");
	run(home, &out, NULL, "remove", "plain", "--discard", NULL);
	expect_status("discarded", &out, 0);
	read_list(home, text, sizeof(text));
	expect_lacks("gone", text, "plain");
	run(home, &out, NULL, "list", NULL);
	expect_status("an empty list again", &out, 0);
	expect_text("nothing", out.out, "");
}

/* A list that cannot be read. */
static void
test_broken(
	const char *base)
{
	static struct outcome out;
	struct home home;
	char path[PATH_MAX];

	memset(&home, 0, sizeof(home));
	home_make(&home, base, "x");
	home_path(&home, ".config", path);
	mkdir(path, 0700);
	home_path(&home, ".config/keiland", path);
	mkdir(path, 0700);
	home_write(&home, ".config/keiland/remote-servers.json", "not json");
	run(&home, &out, NULL, "list", NULL);
	expect_status("a broken list", &out, 1);
	expect_has("told", out.err, "cannot be read");
	stop(&home);
}

/*
 * A parent that tells no status after the first one, as one does whose server
 * came back to what it told within its pause: the command still learns that a
 * server it saw connecting was refused.
 */
static void
test_untold(
	const char *base,
	const char *still)
{
	static struct outcome out;
	struct home home;

	memset(&home, 0, sizeof(home));
	home_make(&home, base, "s");
	snprintf(daemon_path, sizeof(daemon_path), "%s", still);
	run(&home, &out, NULL, "add", "sftp://tester@err-slow", "--name", "slow", NULL);
	expect_status("the late refusal is learnt", &out, 1);
	expect_has("told why", out.err, "The user name or the password is not right.");
	run(&home, &out, NULL, "connect", "slow", NULL);
	expect_status("the late refusal is learnt again", &out, 1);
	stop(&home);
}

/* A parent that starts late, and one that does not. */
static void
test_start_delays(
	const char *base)
{
	static const int delays[3] = { 5000, 14000, 20000 };
	static const char *const names[3] = { "a", "b", "c" };
	static struct outcome out;
	struct home homes[3];
	char *arguments[8];
	char add[] = "add";
	char url[] = "sftp://tester@openhost";
	char quiet[] = "--no-connect";
	pid_t pids[3];
	int64_t started_ms;
	int64_t ended_ms[3];
	int status[3];
	int left;
	int index;

	arguments[0] = command_path;
	arguments[1] = add;
	arguments[2] = url;
	arguments[3] = quiet;
	arguments[4] = NULL;
	started_ms = now_ms();
	for (index = 0; index < 3; index++) {
		memset(&homes[index], 0, sizeof(homes[index]));
		home_make(&homes[index], base, names[index]);
		homes[index].delay_ms = delays[index];
		pids[index] = start_command(&homes[index], arguments, NULL);
		ended_ms[index] = 0;
	}
	left = 3;
	while (left > 0 && now_ms() - started_ms < 40000) {
		for (index = 0; index < 3; index++) {
			if (ended_ms[index] != 0)
				continue;
			tend(&homes[index]);
			if (waitpid(pids[index], &status[index], WNOHANG) == pids[index]) {
				ended_ms[index] = now_ms();
				left--;
			}
		}
		pause_ms(20);
	}
	expect("the three commands end", left == 0);
	for (index = 0; index < 3; index++) {
		if (ended_ms[index] == 0) {
			kill(pids[index], SIGKILL);
			waitpid(pids[index], &status[index], 0);
		}
		collect(&homes[index], &out, status[index]);
		if (index < 2) {
			expect_status("a late parent", &out, 0);
			expect_has("saved", out.out, "Saved \"openhost\".");
			expect("after the delay", ended_ms[index] - started_ms >= delays[index]);
		} else {
			expect_status("no parent in 15 seconds", &out, 1);
			expect_text("told", out.err, "remotefiles: Remote Files did not start.\n");
			expect("not before 15 seconds", ended_ms[index] - started_ms >= 15000);
		}
		stop(&homes[index]);
	}
}

/* How often a part is in a text. */
static int
count_of(
	const char *text,
	const char *part)
{
	const char *at;
	int count;

	count = 0;
	for (at = strstr(text, part); at != NULL; at = strstr(at + 1, part))
		count++;
	return count;
}

/* A command on a terminal of its own that is left at a prompt. */
struct held {
	pid_t pid;
	int master;
};

static void
held_start(
	struct home *home,
	struct held *held,
	const char *prompt,
	const char *name)
{
	char *arguments[4];
	char text[1024];
	struct pollfd descriptor;
	int64_t end;
	size_t used;
	ssize_t length;
	int slave;

	arguments[0] = command_path;
	arguments[1] = "connect";
	arguments[2] = (char *)name;
	arguments[3] = NULL;
	held->pid = 0;
	if (openpty(&held->master, &slave, NULL, NULL, NULL) != 0) {
		expect("a terminal is made", 0);
		return;
	}
	held->pid = fork();
	if (held->pid == 0) {
		child_environment(home);
		setsid();
		ioctl(slave, TIOCSCTTY, 0);
		dup2(slave, 0);
		dup2(slave, 1);
		dup2(slave, 2);
		close(held->master);
		close(slave);
		execv(command_path, arguments);
		_exit(127);
	}
	close(slave);

	used = 0;
	text[0] = '\0';
	end = now_ms() + 30000;
	while (strstr(text, prompt) == NULL && now_ms() < end) {
		tend(home);
		descriptor.fd = held->master;
		descriptor.events = POLLIN;
		descriptor.revents = 0;
		if (poll(&descriptor, 1, 10) > 0 && used + 1U < sizeof(text)) {
			length = read(held->master, text + used, sizeof(text) - 1U - used);
			if (length > 0) {
				used += (size_t)length;
				text[used] = '\0';
			}
		}
	}
	expect("the other command asks", strstr(text, prompt) != NULL);
	heard(text, used);
}

static void
held_end(
	struct home *home,
	struct held *held,
	const char *send,
	int status)
{
	char text[1024];
	struct pollfd descriptor;
	int64_t end;
	ssize_t length;
	ssize_t written;
	pid_t ended;
	int wait_status;

	written = write(held->master, send, strlen(send));
	(void)written;
	end = now_ms() + 30000;
	wait_status = 0;
	for (;;) {
		tend(home);
		descriptor.fd = held->master;
		descriptor.events = POLLIN;
		descriptor.revents = 0;
		if (poll(&descriptor, 1, 10) > 0) {
			length = read(held->master, text, sizeof(text));
			if (length > 0)
				heard(text, (size_t)length);
		}
		ended = waitpid(held->pid, &wait_status, WNOHANG);
		if (ended == held->pid)
			break;
		if (now_ms() > end) {
			kill(held->pid, SIGKILL);
			waitpid(held->pid, &wait_status, 0);
			break;
		}
	}
	expect("the other command ends", WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == status);
	close(held->master);
}

/* Nothing of the name is in the list of servers. */
static void
expect_unsaved(
	const struct home *home,
	const char *part)
{
	static char text[TEXT_SIZE];

	read_list(home, text, sizeof(text));
	expect_lacks("nothing is saved", text, part);
}

/* add of an SMB server without a share: the list, the pick and the connection. */
static void
test_shares(
	struct home *home)
{
	static struct outcome out;
	static char want[TEXT_SIZE];
	static char text[TEXT_SIZE];
	static const struct step picked[] = {
		{ "Password for tester@secretsmb: ", PASSWORD "\n", 0 },
		{ "Folder to open (1-2): ", "2\n", 1 }
	};
	static const struct step again[] = {
		{ "Password for tester@secretsmbagain: ", "wrong\n", 0 },
		{ "That was not right.\r\nPassword for tester@secretsmbagain: ", PASSWORD "\n", 0 },
		{ "Folder to open (1-2): ", "1\n", 1 }
	};
	static const struct step asked[] = {
		{ "Folder to open (1-2): ", "3\n", 1 },
		{ "Type a number from 1 to 2: ", "x\n", 1 },
		{ "Type a number from 1 to 2: ", "0\n", 1 },
		{ "Type a number from 1 to 2: ", "\n", 1 },
		{ "Type a number from 1 to 2: ", "-1\n", 1 },
		{ "Type a number from 1 to 2: ", "1\n", 1 }
	};
	static const struct step ended[] = {
		{ "Folder to open (1-2): ", "\x04", 1 }
	};
	static const struct step interrupted[] = {
		{ "Folder to open (1-2): ", "1\x03", 1 }
	};
	static const struct step unsigned_in[] = {
		{ "Password for tester@secretsmbend: ", "\x04", 0 }
	};
	static const struct step one[] = {
		{ "Folder to open (1-1): ", "1\n", 1 }
	};
	static const struct step two[] = {
		{ "Folder to open (1-2): ", "1\n", 1 }
	};
	static const struct step many[] = {
		{ "Folder to open (1-12): ", "12\n", 1 }
	};
	struct held held;

	/* A typed password is typed once, for the list and for the connection. */
	run_terminal(home, &out, picked, 2, "add", "smb://tester@secretsmb", "--no-remember", NULL);
	expect_status("a picked share", &out, 0);
	snprintf(want, sizeof(want),
		 "Password for tester@secretsmb: \r\nShared folders on secretsmb:\r\n  1  Documents   Family papers\r\n  2  Photos\r\n"
		 "Folder to open (1-2): 2\r\nConnecting to Photos...\r\nConnected: %s/Servers/Photos\r\n", home->path);
	expect_text("what is said", out.out, want);
	read_list(home, text, sizeof(text));
	expect_has("the share is saved", text, "\"place\": \"Photos\"");
	run(home, &out, NULL, "remove", "Photos", NULL);
	expect_status("remove it", &out, 0);

	/* A wrong password is asked again, and only then. */
	run_terminal(home, &out, again, 3, "add", "smb://tester@secretsmbagain", "--no-remember", NULL);
	expect_status("wrong then right", &out, 0);
	expect_number("two password questions", count_of(out.out, "Password for"), 2);
	expect_has("connected", out.out, "Connected: ");
	run(home, &out, NULL, "remove", "Documents", NULL);
	expect_status("remove it", &out, 0);

	/* A password by a descriptor serves the list and the connection. */
	terminal_password = PASSWORD;
	run_terminal(home, &out, two, 1, "add", "smb://tester@secretsmbfd", "--no-remember", "--password-fd", "5", NULL);
	terminal_password = NULL;
	expect_status("a descriptor's password", &out, 0);
	expect_lacks("nothing is asked", out.out, "Password for");
	expect_has("connected", out.out, "Connected: ");
	run(home, &out, NULL, "remove", "Documents", NULL);
	expect_status("remove it", &out, 0);

	/* What is not a number of the list is asked again. */
	run_terminal(home, &out, asked, 6, "add", "smb://tester@opensmbasked", NULL);
	expect_status("a number at last", &out, 0);
	expect_has("the first folder", out.out, "Connecting to Documents...");
	run(home, &out, NULL, "remove", "Documents", NULL);
	expect_status("remove it", &out, 0);

	run_terminal(home, &out, ended, 1, "add", "smb://tester@opensmbd", NULL);
	expect_status("the end of input", &out, 1);
	expect_has("canceled", out.out, "remotefiles: The connection was canceled.");
	expect_unsaved(home, "opensmbd");
	run_terminal(home, &out, interrupted, 1, "add", "smb://tester@opensmbc", NULL);
	expect_status("SIGINT at the prompt", &out, 128 + SIGINT);
	expect_unsaved(home, "opensmbc");

	run_terminal(home, &out, unsigned_in, 1, "add", "smb://tester@secretsmbend", NULL);
	expect_status("the end of input at the password", &out, 1);
	expect_has("canceled", out.out, "remotefiles: The connection was canceled.");
	expect_lacks("no list", out.out, "Shared folders");
	expect_unsaved(home, "secretsmbend");

	run_terminal(home, &out, one, 1, "add", "smb://tester@openlockx", NULL);
	expect_status("a share that may not be opened", &out, 1);
	expect_has("saved", out.out, "Saved \"Locked\", but it is not connected.");
	expect_has("why", out.out, "remotefiles: The server does not let you open this folder.");
	run(home, &out, NULL, "remove", "Locked", NULL);
	expect_status("remove it", &out, 0);

	/* The names' column is as wide as the widest, in columns, and the server's controls do not reach the terminal. */
	run_terminal(home, &out, NULL, 0, "add", "smb://tester@openwide", "--no-connect", NULL);
	expect_status("--no-connect needs a share", &out, 2);

	run_terminal(home, &out, two, 1, "add", "smb://tester@openwide", NULL);
	expect_status("a Japanese share", &out, 0);
	expect_has("aligned", out.out, "Shared folders on openwide:\r\n  1  \xe5\x86\x99\xe7\x9c\x9f    family\r\n  2  Music   x ]0;y ?\r\nFolder to open (1-2): ");
	expect_lacks("no escape", out.out, "\x1b");
	expect_lacks("no bell", out.out, "\x07");
	expect_has("connected", out.out, "/Servers/\xe5\x86\x99\xe7\x9c\x9f\r\n");
	run(home, &out, NULL, "remove", "\xe5\x86\x99\xe7\x9c\x9f", NULL);
	expect_status("remove it", &out, 0);

	run_terminal(home, &out, ended, 1, "add", "smb://tester@openlong", NULL);
	expect_has("a long name is not padded past 32", out.out,
		   "  1  abcdefghijabcdefghijabcdefghijabcdefghij   one\r\n  2  ab                                 two\r\n");

	run_terminal(home, &out, many, 1, "add", "smb://tester@openmany", NULL);
	expect_status("the twelfth", &out, 0);
	expect_has("numbers aligned", out.out, "\r\n   1  s01\r\n");
	expect_has("the last", out.out, "\r\n  12  s12\r\n");
	run(home, &out, NULL, "remove", "s12", NULL);
	expect_status("remove it", &out, 0);

	/* A share in the URL is connected without a list, as before. */
	run(home, &out, NULL, "add", "smb://tester@openshares/Photos", "--name", "direct", NULL);
	expect_status("a share in the URL", &out, 0);
	expect_has("connected", out.out, "Connected: ");
	home_read(home, "opens", text, sizeof(text));
	expect_has("opened for the share", text, "open openshares [Photos]\n");
	expect_lacks("no test", text, "open openshares []\n");
	run(home, &out, NULL, "remove", "direct", NULL);
	expect_status("remove it", &out, 0);

	/* Only the questions of the test are answered. */
	run(home, &out, NULL, "add", "sftp://tester@secretother", "--name", "other", "--no-connect", NULL);
	expect_status("another server", &out, 0);
	held_start(home, &held, "Password for tester@secretother: ", "other");
	run_terminal(home, &out, two, 1, "add", "smb://tester@openbusy", NULL);
	expect_status("add beside another question", &out, 0);
	expect_lacks("the other's question is not shown", out.out, "secretother");
	expect_lacks("nor any password", out.out, "Password for");
	held_end(home, &held, "\x04", 1);
	run(home, &out, NULL, "remove", "Documents", NULL);
	expect_status("remove it", &out, 0);
	run(home, &out, NULL, "remove", "other", NULL);
	expect_status("remove it", &out, 0);

	/* Without a terminal the list is printed and nothing is saved. */
	run(home, &out, NULL, "add", "smb://tester@openlist", NULL);
	expect_status("without a terminal", &out, 1);
	expect_text("the list", out.out, "Documents\tFamily papers\nPhotos\t\n");
	expect_text("how to add one", out.err, "remotefiles: Give its name: smb://tester@openlist/NAME\n");
	expect_unsaved(home, "openlist");
	run(home, &out, PASSWORD, "add", "smb://tester@secretlist", "--password-fd", "5", NULL);
	expect_status("with a descriptor", &out, 1);
	expect_text("the list", out.out, "Documents\tFamily papers\nPhotos\t\n");
	run(home, &out, "wrong", "add", "smb://tester@secretlistbad", "--password-fd", "5", NULL);
	expect_status("a wrong password", &out, 1);
	expect_has("not right", out.err, "remotefiles: The user name or the password is not right.");
	expect_text("no list", out.out, "");
	run(home, &out, NULL, "add", "smb://tester@secretnolist", NULL);
	expect_status("nobody to ask", &out, 1);
	expect_text("needs an answer", out.err, "remotefiles: signing in to \"secretnolist\" needs your answer. Run this command in a terminal.\n");
	expect_unsaved(home, "secretnolist");

	run(home, &out, NULL, "add", "smb://tester@openmore", NULL);
	expect_status("more than are told", &out, 1);
	expect_number("256 lines", count_of(out.out, "\n"), 256);
	expect_has("there are more", out.err, "remotefiles: Not all shared folders are shown.\n");

	/* Nothing to list, or not told. */
	run(home, &out, NULL, "add", "smb://tester@openempty", NULL);
	expect_status("no shares", &out, 1);
	expect_text("none", out.err, "remotefiles: \"openempty\" has no shared folders to show. Give its name: smb://tester@openempty/NAME\n");
	run(home, &out, NULL, "add", "smb://opendeny", NULL);
	expect_status("refused", &out, 1);
	expect_text("refused", out.err, "remotefiles: The server does not let you open this folder.\nremotefiles: Give its name: smb://opendeny/NAME\n");
	run(home, &out, NULL, "add", "smb://tester@opencannot", NULL);
	expect_status("cannot list", &out, 1);
	expect_text("cannot list", out.err, "remotefiles: The connection did not work.\nremotefiles: Give its name: smb://tester@opencannot/NAME\n");
	run(home, &out, NULL, "add", "smb://tester@err-guest", NULL);
	expect_status("a guest only", &out, 1);
	expect_text("a guest only", out.err,
		    "remotefiles: err-guest does not know the name \"tester\", but it lets guests in.\nremotefiles: (guest: x)\n");
	run(home, &out, NULL, "add", "smb://openshares", "--no-connect", NULL);
	expect_status("--no-connect", &out, 2);
	expect_has("needs the name", out.err, "--no-connect needs the name of the shared folder (smb://openshares/NAME).");
	expect_unsaved(home, "openempty");
	expect_unsaved(home, "opendeny");
}

/* One word's sentence about a server of a scheme. */
static void
expect_words(
	const char *scheme,
	const char *word,
	const char *want)
{
	struct rf_registration entry;
	char said[512];

	memset(&entry, 0, sizeof(entry));
	snprintf(entry.name, sizeof(entry.name), "Work");
	snprintf(entry.place.scheme, sizeof(entry.place.scheme), "%s", scheme);
	snprintf(entry.place.host, sizeof(entry.place.host), "h");
	snprintf(entry.place.user, sizeof(entry.place.user), "ann");
	rf_word_say(word, &entry, said, sizeof(said));
	expect_text(word, said, want);
}

/* The sentences of the words the command and the window share. */
static void
test_words(
	void)
{
	expect_words("sftp", "version", "\"h\" and this computer have no way to connect in common.");
	expect_words("smb", "version", "\"h\" is too old. SMB 2.1 or later is needed.");
	expect_words("sftp", "no-files", "\"h\" does not offer its files over SFTP.");
	expect_words("smb", "no-files", "The connection did not work.");
	expect_words("sftp", "lost", "The connection to \"h\" ended.");
	expect_words("sftp", "mount", "The server could not be shown as a folder.");
	expect_words("sftp", "occupied", "\"~/Servers/Work\" is not empty, so the server cannot be shown there.");
	expect_words("smb", "guest", "h does not know the name \"ann\", but it lets guests in.");
}
