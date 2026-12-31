/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the Secure PIN and recovery code of an account without a
 * password: userland/base/login/passkey-check.c alone, and login and passwd
 * (their main.c unchanged) that use it.
 *
 * passkey is a shell script of the test's that notes what it was started with
 * and answers what each case tells it to.  The accounts, the shadow file and
 * the typed lines are the test's own; the functions that would need root or a
 * terminal are stand-ins.
 *
 * Build and run with tests/login-passkey-host-test.sh.
 */

#include "userland/base/login/passkey-check.h"

#include <crypt.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <pwd.h>
#include <shadow.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

#define OUT		TEST_DIR
#define FAKE		TEST_DIR "/fake"

/* The sentences of a Secure PIN that cannot be checked. */
#define SAID_OFF	"Too many wrong PINs. Try again in 5 minutes, or use your recovery code."
#define SAID_CHIP	"The Secure PIN cannot be used now. Use your recovery code."
#define SAID_BUSY	"Busy. Try again."

/* A passkey that never ends, holds a lock and does not end on SIGTERM, with a child of its own. */
#define STUCK		"exec 9>\"$d/lock\"\nflock 9\ntrap '' TERM\nsleep 30 &\necho $! > \"$d/grandchild\"\nwait\n"

/* An account of the test's. */
struct test_account {
	const char *name;
	uid_t uid;
};

int login_main(int argc, char **argv);
int passwd_main(int argc, char **argv);

static const struct test_account accounts[] = {
	{ "root", 0 }, { "alice", 1000 }, { "bob", 1001 }, { "lock", 1002 }, { "gone", 1003 }, { "sys", 999 },
};

/* Who runs passwd. */
static uid_t current_uid;

/* What the stand-ins saw. */
static char prompts[512];
static char logged[1024];
static char utmp_user[64];
static unsigned slept;
static int echo_off;

/* What the last program wrote. */
static char output[2048];
static char errors[2048];

static int failures;

static void expect(int good, const char *what);
static void write_file(const char *path, const char *text);
static size_t read_file(const char *path, char *text, size_t size);
static void expect_file(const char *path, const char *text, const char *what);
static void write_shadow(void);
static void clear_notes(void);
static void check(const char *answer, const char *typed, int result, const char *said, const char *what);
static int run(int (*program)(int, char **), char **arguments, const char *typed);
static void test_without_password(void);
static void test_child(void);
static void test_answers(void);
static void test_stuck(void);
static void test_login(void);
static void test_passwd(void);

/* Stand-ins for what needs the accounts of the host, root or a terminal. */

static const struct test_account *
find_account(
	const char *name)
{
	size_t index;

	for (index = 0; index < sizeof(accounts) / sizeof(accounts[0]); index++) {
		if (strcmp(accounts[index].name, name) == 0)
			return &accounts[index];
	}
	return NULL;
}

static void
fill_account(
	const struct test_account *found,
	struct passwd *account)
{
	static char directory[] = OUT;
	static char shell[] = FAKE "/shell";

	memset(account, 0, sizeof(*account));
	account->pw_name = (char *)found->name;
	account->pw_uid = found->uid;
	account->pw_gid = found->uid;
	account->pw_dir = directory;
	account->pw_shell = shell;
}

int
test_getpwnam_r(
	const char *name,
	struct passwd *account,
	char *buffer,
	size_t size,
	struct passwd **result)
{
	const struct test_account *found;

	(void)buffer;
	(void)size;
	*result = NULL;
	found = find_account(name);
	if (found == NULL)
		return 0;
	fill_account(found, account);
	*result = account;
	return 0;
}

struct passwd *
test_getpwnam(
	const char *name)
{
	static struct passwd account;
	const struct test_account *found;

	found = find_account(name);
	if (found == NULL)
		return NULL;
	fill_account(found, &account);
	return &account;
}

struct passwd *
test_getpwuid(
	uid_t uid)
{
	size_t index;

	for (index = 0; index < sizeof(accounts) / sizeof(accounts[0]); index++) {
		if (accounts[index].uid == uid)
			return test_getpwnam(accounts[index].name);
	}
	return NULL;
}

/* The shadow entry, read from the test's file, which passwd replaces. */
int
test_getspnam_r(
	const char *name,
	struct spwd *shadow,
	char *buffer,
	size_t size,
	struct spwd **result)
{
	char text[4096];
	char *line;
	char *next;
	char *fields[9];
	char *at;
	int count;

	*result = NULL;
	(void)read_file(OUT "/shadow", text, sizeof(text));
	for (line = text; line != NULL && *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next != NULL)
			*next++ = '\0';
		count = 0;
		at = line;
		while (at != NULL && count < 9) {
			fields[count++] = at;
			at = strchr(at, ':');
			if (at != NULL)
				*at++ = '\0';
		}
		if (count < 8 || strcmp(fields[0], name) != 0)
			continue;
		memset(shadow, 0, sizeof(*shadow));
		(void)snprintf(buffer, size, "%s", fields[1]);
		shadow->sp_pwdp = buffer;
		shadow->sp_expire = -1;
		if (fields[7][0] != '\0')
			shadow->sp_expire = atol(fields[7]);
		*result = shadow;
		return 0;
	}
	return 0;
}

uid_t
test_getuid(
	void)
{
	return current_uid;
}

uid_t
test_geteuid(
	void)
{
	return 0;
}

/* Notes an identity change; the change itself is made in a child, so it goes to a file. */
static void
note_identity(
	const char *what,
	long value)
{
	char line[64];
	int descriptor;
	int length;

	length = snprintf(line, sizeof(line), "%s %ld\n", what, value);
	descriptor = open(FAKE "/ids", O_WRONLY | O_CREAT | O_APPEND, 0600);
	if (descriptor >= 0) {
		(void)write(descriptor, line, (size_t)length);
		(void)close(descriptor);
	}
}

int
test_setgroups(
	size_t count,
	const gid_t *list)
{
	note_identity(list == NULL ? "setgroups" : "setgroups-list", (long)count);
	return 0;
}

int
test_setgid(
	gid_t gid)
{
	note_identity("setgid", (long)gid);
	return 0;
}

int
test_setuid(
	uid_t uid)
{
	note_identity("setuid", (long)uid);
	return 0;
}

int
test_initgroups(
	const char *name,
	gid_t gid)
{
	(void)name;
	(void)gid;
	return 0;
}

struct utmpx *
test_pututxline(
	const struct utmpx *entry)
{
	static struct utmpx kept;

	kept = *entry;
	if (entry->ut_type == USER_PROCESS)
		(void)snprintf(utmp_user, sizeof(utmp_user), "%s", entry->ut_user);
	return &kept;
}

int
test_tcgetattr(
	int descriptor,
	struct termios *mode)
{
	(void)descriptor;
	memset(mode, 0, sizeof(*mode));
	mode->c_lflag = ECHO;
	return 0;
}

int
test_tcsetattr(
	int descriptor,
	int how,
	const struct termios *mode)
{
	(void)descriptor;
	(void)how;
	if ((mode->c_lflag & ECHO) == 0)
		echo_off++;
	return 0;
}

unsigned int
test_sleep(
	unsigned int seconds)
{
	slept += seconds;
	return 0;
}

void
test_openlog(
	const char *name,
	int option,
	int facility)
{
	(void)name;
	(void)option;
	(void)facility;
}

void
test_syslog(
	int priority,
	const char *format,
	...)
{
	va_list arguments;
	size_t used;

	(void)priority;
	used = strlen(logged);
	va_start(arguments, format);
	(void)vsnprintf(logged + used, sizeof(logged) - used, format, arguments);
	va_end(arguments);
}

/* passwd's reading of a secret: the prompt noted, one line of standard input. */
char *
test_readpassphrase(
	const char *prompt,
	char *buffer,
	size_t size,
	int flags)
{
	size_t used;
	size_t length;
	ssize_t count;
	char byte;

	(void)flags;
	length = strlen(prompts);
	(void)snprintf(prompts + length, sizeof(prompts) - length, "%s|", prompt);
	used = 0;
	for (;;) {
		count = read(0, &byte, 1);
		if (count != 1)
			break;
		if (byte == '\n')
			break;
		if (used + 1U < size)
			buffer[used++] = byte;
	}
	buffer[used] = '\0';
	if (count != 1 && used == 0)
		return NULL;
	return buffer;
}

/* The test's own tools. */

static void
expect(
	int good,
	const char *what)
{
	if (!good) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	/* passwd leaves the shadow it wrote readable only. */
	(void)chmod(path, 0600);
	file = fopen(path, "w");
	if (file == NULL) {
		expect(0, path);
		return;
	}
	(void)fputs(text, file);
	(void)fclose(file);
}

static size_t
read_file(
	const char *path,
	char *text,
	size_t size)
{
	FILE *file;
	size_t length;

	text[0] = '\0';
	file = fopen(path, "r");
	if (file == NULL)
		return 0;
	length = fread(text, 1, size - 1U, file);
	text[length] = '\0';
	(void)fclose(file);
	return length;
}

static void
expect_file(
	const char *path,
	const char *text,
	const char *what)
{
	char found[4096];

	(void)read_file(path, found, sizeof(found));
	if (strcmp(found, text) != 0) {
		fprintf(stderr, "FAIL: %s: \"%s\", not \"%s\"\n", what, found, text);
		failures++;
	}
}

/* The accounts' passwords as at the start. */
static void
write_shadow(
	void)
{
	char text[2048];
	char root_hash[128];
	char bob_hash[128];

	(void)snprintf(root_hash, sizeof(root_hash), "%s", crypt("root-pass-1", "$6$testsalt$"));
	(void)snprintf(bob_hash, sizeof(bob_hash), "%s", crypt("bobs-pass-1", "$6$testsalt$"));
	(void)snprintf(text, sizeof(text),
	    "root:%s:20000:0:99999:7:::\n"
	    "alice:*passkey:20000:0:99999:7:::\n"
	    "bob:%s:20000:0:99999:7:::\n"
	    "lock:!*passkey:20000:0:99999:7:::\n"
	    "gone:*passkey:20000:0:99999:7::1:\n"
	    "sys:*passkey:20000:0:99999:7:::\n",
	    root_hash, bob_hash);
	write_file(OUT "/shadow", text);
}

static void
clear_notes(
	void)
{
	write_file(FAKE "/request", "");
	write_file(FAKE "/ids", "");
	write_file(FAKE "/shell-ran", "");
	prompts[0] = '\0';
	logged[0] = '\0';
	utmp_user[0] = '\0';
	slept = 0;
	echo_off = 0;
}

/* Checks one secret of alice against one answer of passkey. */
static void
check(
	const char *answer,
	const char *typed,
	int result,
	const char *said,
	const char *what)
{
	char secret[256];
	const char *told;
	size_t index;
	size_t length;
	int got;
	int wiped;

	clear_notes();
	write_file(FAKE "/answer", answer);
	(void)snprintf(secret, sizeof(secret), "%s", typed);
	length = strlen(secret);
	told = "unset";
	got = login_passkey_check("alice", 1000, secret, &told);
	wiped = 1;
	for (index = 0; index < length; index++) {
		if (secret[index] != '\0')
			wiped = 0;
	}
	expect(wiped, what);
	if (got != result || (said == NULL && told != NULL) ||
	    (said != NULL && (told == NULL || strcmp(told, said) != 0))) {
		fprintf(stderr, "FAIL: %s: %d \"%s\"\n", what, got, told == NULL ? "(none)" : told);
		failures++;
	}
}

/* Runs login or passwd on what is typed, keeping what it writes. */
static int
run(
	int (*program)(int, char **),
	char **arguments,
	const char *typed)
{
	int count;
	int input;
	int out;
	int err;
	int saved_out;
	int saved_err;
	int status;

	write_file(OUT "/stdin", typed);
	input = open(OUT "/stdin", O_RDONLY);
	out = open(OUT "/stdout", O_WRONLY | O_CREAT | O_TRUNC, 0600);
	err = open(OUT "/stderr", O_WRONLY | O_CREAT | O_TRUNC, 0600);
	(void)fflush(stdout);
	saved_out = dup(1);
	saved_err = dup(2);
	(void)dup2(input, 0);
	(void)dup2(out, 1);
	(void)dup2(err, 2);
	for (count = 0; arguments[count] != NULL; count++)
		;
	optind = 0;
	status = program(count, arguments);
	(void)fflush(stdout);
	(void)fflush(stderr);
	(void)dup2(saved_out, 1);
	(void)dup2(saved_err, 2);
	(void)close(saved_out);
	(void)close(saved_err);
	(void)close(input);
	(void)close(out);
	(void)close(err);
	(void)read_file(OUT "/stdout", output, sizeof(output));
	(void)read_file(OUT "/stderr", errors, sizeof(errors));
	return status;
}

/* The cases. */

static void
test_without_password(
	void)
{
	expect(login_without_password("alice") == 1, "alice has no password");
	expect(login_without_password("bob") == 0, "bob has a password");
	expect(login_without_password("lock") == 0, "a locked account");
	expect(login_without_password("gone") == 0, "an expired account");
	expect(login_without_password("sys") == 0, "an account of the system");
	expect(login_without_password("root") == 0, "root");
	expect(login_without_password("nobody-such") == 0, "an unknown name");
}

/* What passkey is started with, and what reaches it. */
static void
test_child(
	void)
{
	struct sigaction action;
	struct sigaction after;
	sigset_t blocked;
	sigset_t previous;
	char secret[64];
	const char *told;
	int devnull;
	int got;

	/* A parent with an environment, an open descriptor and changed signals. */
	(void)setenv("LD_LIBRARY_PATH", "/nowhere", 1);
	devnull = open("/dev/null", O_RDONLY);
	(void)dup2(devnull, 9);
	(void)close(devnull);
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_IGN;
	(void)sigaction(SIGINT, &action, NULL);
	(void)sigaction(SIGPIPE, &action, NULL);
	action.sa_handler = SIG_DFL;
	(void)sigemptyset(&blocked);
	(void)sigaddset(&blocked, SIGUSR1);
	(void)sigprocmask(SIG_BLOCK, &blocked, &previous);
	(void)sigaction(SIGPIPE, &action, NULL);

	check("printf 'ok uid=1000\\n'\n", "1234", 0, NULL, "a right PIN");
	expect_file(FAKE "/request", "auth\nalice\npin\n1234\n", "the PIN's request");
	expect_file(FAKE "/environ", "", "an empty environment");
	expect_file(FAKE "/fds", "0\n1\n2\n3\n", "descriptors 0 to 2 alone (3 is ls's own)");
	expect_file(FAKE "/stderr", "/dev/null\n", "standard error");
	expect_file(FAKE "/cmdline", "/bin/sh\n" FAKE "/passkey\n", "no secret in the arguments");
	expect_file(FAKE "/signals", "SigBlk:\t0000000000000000\nSigIgn:\t0000000000000000\n", "default signals");
	expect_file(FAKE "/cwd", "/\n", "the root directory");
	expect_file(FAKE "/umask", "0077\n", "the mask");
	expect_file(FAKE "/ids", "setgroups 0\nsetgid 0\nsetuid 0\n", "root's identity alone");

	/* The parent's own signals are as before. */
	(void)sigaction(SIGPIPE, NULL, &after);
	expect(after.sa_handler == SIG_DFL, "SIGPIPE given back");

	/* A parent that ignores its children's ends still hears the answer. */
	action.sa_handler = SIG_IGN;
	(void)sigaction(SIGCHLD, &action, NULL);
	clear_notes();
	write_file(FAKE "/answer", "printf 'ok uid=1000\\n'\n");
	(void)snprintf(secret, sizeof(secret), "1234");
	got = login_passkey_check("alice", 1000, secret, &told);
	expect(got == 0, "SIGCHLD ignored");
	action.sa_handler = SIG_DFL;
	(void)sigaction(SIGCHLD, &action, NULL);
	(void)sigaction(SIGINT, &action, NULL);
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	(void)close(9);

	/* Four to six digits are a PIN, anything else a recovery code, as typed. */
	check("printf 'ok uid=1000\\n'\n", "123456", 0, NULL, "six digits");
	expect_file(FAKE "/request", "auth\nalice\npin\n123456\n", "six digits are a PIN");
	check("printf 'ok uid=1000\\n'\n", "123", 0, NULL, "three digits");
	expect_file(FAKE "/request", "auth\nalice\nrecovery\n123\n", "three digits are a code");
	check("printf 'ok uid=1000\\n'\n", "1234567", 0, NULL, "seven digits");
	expect_file(FAKE "/request", "auth\nalice\nrecovery\n1234567\n", "seven digits are a code");
	check("printf 'ok uid=1000\\n'\n", "12 34", 0, NULL, "digits with a space");
	expect_file(FAKE "/request", "auth\nalice\nrecovery\n12 34\n", "a space makes a code");
	check("printf 'ok uid=1000\\n'\n", "abcd-efgh-jkmn-pqrs-tvwx", 0, NULL, "a recovery code");
	expect_file(FAKE "/request", "auth\nalice\nrecovery\nabcd-efgh-jkmn-pqrs-tvwx\n", "the code as typed");

	/* A control character or a line end is not sent. */
	check("printf 'ok uid=1000\\n'\n", "12\t34", 1, NULL, "a control character");
	expect_file(FAKE "/ids", "", "a control character starts nothing");
	check("printf 'ok uid=1000\\n'\n", "1234\nx", 1, NULL, "a line end");
	expect_file(FAKE "/ids", "", "a line end starts nothing");
	clear_notes();
	(void)snprintf(secret, sizeof(secret), "1234");
	got = login_passkey_check("alice\nx", 1000, secret, &told);
	expect(got == 1 && told == NULL, "a name with a line end");
	expect_file(FAKE "/ids", "", "such a name starts nothing");
}

/* What passkey's answers come to. */
static void
test_answers(
	void)
{
	check("printf 'ok uid=1001\\n'\n", "1234", 1, NULL, "another's ok");
	check("printf 'ok uid=10000\\n'\n", "1234", 1, NULL, "a longer user ID");
	check("printf 'ok uid=1000 more\\n'\n", "1234", 1, NULL, "more on the line");
	check("printf 'ok uid=1000\\nok uid=1000\\n'\n", "1234", 1, NULL, "two lines");
	check("printf 'ok uid=1000'\n", "1234", 1, NULL, "no line end");
	check(":\n", "1234", 1, NULL, "no answer");
	check("printf 'fail bad-secret\\n'\n", "1234", 1, NULL, "a wrong one");
	check("printf 'fail not-enrolled\\n'\n", "1234", 1, NULL, "not enrolled");
	check("printf 'fail locked-account\\n'\n", "1234", 1, NULL, "a locked account");
	check("printf 'fail internal\\n'\n", "1234", 1, NULL, "an internal error");
	check("printf 'fail pin-off\\n'\n", "1234", 1, SAID_OFF, "pin-off");
	check("printf 'fail chip-gone\\n'\n", "1234", 1, SAID_CHIP, "chip-gone");
	check("printf 'fail chip-changed\\n'\n", "1234", 1, SAID_CHIP, "chip-changed");
	check("printf 'fail chip-locked\\n'\n", "1234", 1, SAID_CHIP, "chip-locked");
	check("printf 'fail chip-owned\\n'\n", "1234", 1, SAID_CHIP, "chip-owned");
	check("printf 'fail device\\n'\n", "1234", 1, SAID_CHIP, "device");
	check("printf 'fail busy\\n'\n", "1234", 1, SAID_BUSY, "busy");
}

/* A passkey that does not end is ended, all of its group, and reaped. */
static void
test_stuck(
	void)
{
	char text[64];
	char state[512];
	char path[64];
	char *at;
	time_t before;
	int descriptor;
	int status;
	long pid;
	pid_t reaped;

	before = time(NULL);
	check("exec sleep 30\n", "1234", 1, NULL, "no answer in time");
	expect(time(NULL) - before < 10, "the wait is bounded");

	before = time(NULL);
	write_file(FAKE "/grandchild", "");
	check(STUCK, "1234", 1, NULL, "a passkey that ignores SIGTERM");
	expect(time(NULL) - before < 10, "it is killed");

	/* The lock it held is free: nothing of it is left. */
	descriptor = open(FAKE "/lock", O_RDWR);
	expect(descriptor >= 0 && flock(descriptor, LOCK_EX | LOCK_NB) == 0, "its lock is free");
	if (descriptor >= 0)
		(void)close(descriptor);
	reaped = waitpid(-1, &status, WNOHANG);
	expect(reaped == -1 && errno == ECHILD, "no child is left unreaped");
	(void)read_file(FAKE "/grandchild", text, sizeof(text));
	pid = atol(text);
	expect(pid > 0, "the stand-in had a child");
	(void)snprintf(path, sizeof(path), "/proc/%ld/stat", pid);
	(void)read_file(path, state, sizeof(state));
	at = strrchr(state, ')');
	expect(at == NULL || at[2] == 'Z', "its child is gone too");

	before = time(NULL);
	check("printf 'ok uid=1000\\n'\nexec >&-\ntrap '' TERM\nexec sleep 30\n", "1234", 1, NULL,
	    "an answer of a passkey that had to be killed");
	expect(time(NULL) - before < 10, "it is killed after its answer too");
}

static void
test_login(
	void)
{
	char program[] = "login";
	char *arguments[] = { program, NULL };
	const char *passwordless[] = { "lock", "gone", "sys", "nobody-such" };
	char typed[64];
	size_t index;
	int status;

	write_shadow();

	clear_notes();
	write_file(FAKE "/answer", "printf 'ok uid=1000\\n'\n");
	status = run(login_main, arguments, "alice\n1234\n");
	expect(status == 0, "login with a PIN");
	expect(strcmp(output, "login: Secure PIN or recovery code: \n") == 0, "the question");
	expect(echo_off > 0, "what is typed is not shown");
	expect_file(FAKE "/shell-ran", OUT " alice\n", "the shell");
	expect(strcmp(utmp_user, "alice") == 0, "utmp");
	expect_file(FAKE "/request", "auth\nalice\npin\n1234\n", "login's request");

	clear_notes();
	write_file(FAKE "/answer", "printf 'fail bad-secret\\n'\n");
	status = run(login_main, arguments, "alice\n9999\n");
	expect(status == 1, "a wrong PIN");
	expect(strcmp(output, "login: Secure PIN or recovery code: \nLogin incorrect\n") == 0, "Login incorrect");
	expect_file(FAKE "/shell-ran", "", "no shell");

	clear_notes();
	write_file(FAKE "/answer", "printf 'fail pin-off\\n'\n");
	status = run(login_main, arguments, "alice\n1234\n");
	expect(status == 1, "a PIN that is off");
	expect(strcmp(output, "login: Secure PIN or recovery code: \n" SAID_OFF "\n") == 0, "why");
	expect_file(FAKE "/shell-ran", "", "no shell");

	clear_notes();
	status = run(login_main, arguments, "bob\nbobs-pass-1\n");
	expect(status == 0, "a password still signs in");
	expect(strcmp(output, "login: Password: \n") == 0, "the password's question");
	expect_file(FAKE "/shell-ran", OUT " bob\n", "bob's shell");
	expect_file(FAKE "/request", "", "passkey is not asked about a password");

	for (index = 0; index < sizeof(passwordless) / sizeof(passwordless[0]); index++) {
		clear_notes();
		write_file(FAKE "/answer", "printf 'ok uid=1000\\n'\n");
		(void)snprintf(typed, sizeof(typed), "%s\n1234\n", passwordless[index]);
		status = run(login_main, arguments, typed);
		expect(status == 1, passwordless[index]);
		expect(strcmp(output, "login: Password: \nLogin incorrect\n") == 0, passwordless[index]);
		expect_file(FAKE "/request", "", passwordless[index]);
	}
}

static void
test_passwd(
	void)
{
	char program[] = "passwd";
	char batch[] = "-s";
	char alice[] = "alice";
	char login[] = "login";
	char *own[] = { program, NULL };
	char *own_batch[] = { program, batch, NULL };
	char *other_batch[] = { program, batch, alice, NULL };
	char *login_arguments[] = { login, NULL };
	char shadow[4096];
	char after[4096];
	char *line;
	int status;

	write_shadow();
	current_uid = 1000;
	clear_notes();
	write_file(FAKE "/answer", "printf 'ok uid=1000\\n'\n");
	status = run(passwd_main, own, "1234\naat-pass-1\naat-pass-1\n");
	expect(status == 0, "passwd of an account without one");
	expect(strcmp(prompts, "Secure PIN or recovery code: |New password: |Retype the new password: |") == 0, "its questions");
	expect(strcmp(output, "Changing the password of alice.\npasswd: the password of alice is changed.\n") == 0, "success");
	(void)read_file(OUT "/shadow", shadow, sizeof(shadow));
	line = strstr(shadow, "\nalice:");
	expect(line != NULL && strncmp(line, "\nalice:$6$", 10) == 0, "a hash is written");
	expect(login_without_password("alice") == 0, "it has a password now");

	clear_notes();
	status = run(login_main, login_arguments, "alice\naat-pass-1\n");
	expect(status == 0, "the password signs in");
	clear_notes();
	status = run(login_main, login_arguments, "alice\nabcd-efgh-jkmn-pqrs-tvwx\n");
	expect(status == 1, "the recovery code no longer signs in");
	expect(strcmp(output, "login: Password: \nLogin incorrect\n") == 0, "a password is asked");
	expect_file(FAKE "/request", "", "passkey is not asked");

	write_shadow();
	(void)read_file(OUT "/shadow", shadow, sizeof(shadow));
	clear_notes();
	write_file(FAKE "/answer", "printf 'fail bad-secret\\n'\n");
	status = run(passwd_main, own, "9999\naat-pass-1\naat-pass-1\n");
	expect(status == 3, "a wrong PIN");
	expect(strcmp(errors, "passwd: the Secure PIN or the recovery code is wrong\n") == 0, "said");
	expect(slept == 2, "two seconds");
	expect(strstr(logged, "refused") != NULL, "logged");
	expect(strcmp(prompts, "Secure PIN or recovery code: |") == 0, "no new password is asked");
	(void)read_file(OUT "/shadow", after, sizeof(after));
	expect(strcmp(shadow, after) == 0, "nothing written");

	clear_notes();
	write_file(FAKE "/answer", "printf 'fail pin-off\\n'\n");
	status = run(passwd_main, own, "1234\n");
	expect(status == 3, "a PIN that is off");
	expect(strcmp(errors, "passwd: " SAID_OFF "\n") == 0, "why");
	expect(slept == 2, "two seconds too");

	clear_notes();
	write_file(FAKE "/answer", "printf 'ok uid=1000\\n'\n");
	status = run(passwd_main, own, "1234\naat-pass-1\naat-pass-2\n");
	expect(status == 5, "two that differ");

	clear_notes();
	status = run(passwd_main, own_batch, "1234\nshort\n");
	expect(status == 4, "a short new password");
	(void)read_file(OUT "/shadow", after, sizeof(after));
	expect(strcmp(shadow, after) == 0, "nothing written for it");

	clear_notes();
	status = run(passwd_main, own_batch, "ABCD-EFGH-JKMN-PQRS-TVWX\naat-pass-2\n");
	expect(status == 0, "a batch with a recovery code");
	expect_file(FAKE "/request", "auth\nalice\nrecovery\nABCD-EFGH-JKMN-PQRS-TVWX\n", "the code's request");
	expect(output[0] == '\0', "a batch says nothing");

	/* Root sets it, asking nothing. */
	write_shadow();
	current_uid = 0;
	clear_notes();
	status = run(passwd_main, other_batch, "root-new-1\n");
	expect(status == 0, "root sets a password");
	expect(strcmp(prompts, "New password: |") == 0, "asking nothing else");
	expect_file(FAKE "/request", "", "root asks passkey nothing");

	/* An account with a password is as before. */
	write_shadow();
	current_uid = 1001;
	clear_notes();
	status = run(passwd_main, own, "bobs-pass-1\nbob-new-pass\nbob-new-pass\n");
	expect(status == 0, "bob changes his password");
	expect(strcmp(prompts, "Current password: |New password: |Retype the new password: |") == 0, "bob's questions");
	expect_file(FAKE "/request", "", "bob's is not passkey's");
}

int
main(
	void)
{
	write_shadow();
	clear_notes();
	test_without_password();
	test_child();
	test_answers();
	test_stuck();
	test_login();
	test_passwd();

	if (failures != 0) {
		fprintf(stderr, "login-passkey-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	fprintf(stderr, "login-passkey-host-test: PASS\n");
	return 0;
}
