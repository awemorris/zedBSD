/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of sudo's PIN and security key (--passkey, and an account without
 * a password): the reading of passkey's answer
 * (passkey-reply.c), the run of /usr/sbin/passkey and what sudo says, logs
 * and leaves behind (passkey.c, with authenticate.c's prompt, record.c's log
 * line and the C library's own readpassphrase), and the wait for a card just
 * put on a reader (tap.c of passkey-fido2).  passkey is the stand-in of
 * tests/sudo-passkey-fake.c; the child's change to root is noted by the
 * stand-ins below; the log is a file.  Each run has a session and a pseudo
 * terminal of its own, sudo a process group of its own under the session's
 * leader (as under a shell, so that a stop would stop it), and the test types
 * at the terminal, signals sudo and hangs the terminal up.  passkey.c's own
 * fork, waitpid, sigaction, write and close go through the test, which can
 * make a fork fail, interrupt a wait, send a signal while the signals are put
 * back, and see that the request's buffer is wiped.  The expected values are
 * worked out from the rules.
 *
 *   sudo-passkey-host-test FAKE_DIR
 *
 * Built by tests/sudo-passkey-host-test.sh.
 */

#include "userland/base/passkey-fido2/fido2.h"
#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) check((condition) != 0, __LINE__, #condition)
#define CHECK_TEXT(actual, expected) check_text((actual), (expected), __LINE__)

/* The longest a run may take before the test gives it up. */
#define RUN_MOST_MS	20000

/* What the terminal is in a run. */
#define RUN_TERMINAL		0
#define RUN_NO_TERMINAL		1
#define RUN_BACKGROUND		2

/* The sentences sudo says, and the lines of a touch. */
#define SAID_UNAVAILABLE	"sudo: --passkey is not available here; using the password\n"
#define SAID_TERMINAL		"sudo: a terminal is required for --passkey; using the password\n"
#define SAID_NOT_SET		"sudo: no PIN or security key is set up for kei; using the password\n"
#define SAID_PIN_WRONG		"sudo: the PIN is wrong\n"
#define SAID_PIN_THREE		"sudo: three wrong PINs\n"
#define SAID_PIN_SHAPE		"sudo: a PIN is four to six digits\n"
#define SAID_PIN_OFF		"sudo: the PIN is off after too many wrong tries\n"
#define SAID_PIN_UNUSABLE	"sudo: the PIN could not be used\n"
#define SAID_UNUSABLE		"sudo: the security key could not be used; using the password\n"
#define SAID_WRONG_PIN		"sudo: the PIN of the security key was wrong; using the password\n"
#define SAID_LOCKED		"sudo: the security key is locked, or must be plugged in again; using the password\n"
#define SAID_NOT_TOUCHED	"sudo: no registered security key was touched; using the password\n"
#define TOUCH_FIRST		"sudo: touch the security key, or lift it for a second and hold it to the NFC reader"
#define TOUCH_SECOND		"sudo: press Enter for the password (a USB key plugged in now is seen only by the next sudo)"
#define PIN_PROMPT		"[sudo] PIN of the security key for kei (empty for the password): "
#define SAID_NOT_ENROLLED	"sudo: the PIN and the security key could not be used; using the password\n"

/* The same for an account without a password: nothing says what comes next. */
#define ALONE_UNAVAILABLE	"sudo: passkey is not available here\n"
#define ALONE_TERMINAL		"sudo: a terminal is required to read the PIN; use -S to read it from standard input\n"
#define ALONE_NOT_SET		"sudo: no PIN or security key is set up for kei\n"
#define ALONE_NO_PIN		"sudo: no PIN is set up for kei\n"
#define ALONE_NOT_ENROLLED	"sudo: the PIN and the security key could not be used\n"
#define ALONE_NOT_TOUCHED	"sudo: no registered security key was touched\n"
#define ALONE_UNUSABLE		"sudo: the security key could not be used\n"
#define ALONE_PROMPT		"[sudo] PIN for kei: "
#define ALONE_KEY_PIN_PROMPT	"[sudo] PIN of the security key for kei: "
#define ALONE_TOUCH_SECOND	"sudo: press Enter to give up (a USB key plugged in now is seen only by the next sudo)"
#define ALONE_AGAIN		ALONE_PROMPT "\r\n" ALONE_PROMPT
#define ALONE_THIRD		ALONE_AGAIN "\r\n" ALONE_PROMPT
#define ACCOUNT_KEY_PROMPT	"[sudo] PIN for kei (empty for the security key): "
#define ACCOUNT_PASSWORD_PROMPT	"[sudo] PIN for kei (empty for the password): "

/* The account's prompt asked again, once and twice: the second and third tries. */
#define ACCOUNT_KEY_AGAIN	ACCOUNT_KEY_PROMPT "\r\n" ACCOUNT_KEY_PROMPT
#define ACCOUNT_KEY_THIRD	ACCOUNT_KEY_AGAIN "\r\n" ACCOUNT_KEY_PROMPT

/* An answer of "enrolled" for kei with a key that may sign in. */
#define ENROLLED_PIN		"w ok uid=1000 pin=0 fido2=1 key-pin=1 key-touch=1 methods=7\nx 0\n"
#define ENROLLED_NO_PIN		"w ok uid=1000 pin=0 fido2=1 key-pin=0 key-touch=1 methods=4\nx 0\n"
#define ENROLLED_BOTH		"w ok uid=1000 pin=1 fido2=1 key-pin=0 key-touch=1 methods=7\nx 0\n"
#define ENROLLED_BOTH_KEY_PIN	"w ok uid=1000 pin=1 fido2=1 key-pin=1 key-touch=1 methods=7\nx 0\n"
#define ENROLLED_ONLY_PIN	"w ok uid=1000 pin=1 fido2=0 key-pin=1 key-touch=1 methods=7\nx 0\n"
#define SIGNED			"w status touch\nw status touch\ns 100\nw ok uid=1000\nx 0\n"
#define PIN_RIGHT		"w ok uid=1000\nx 0\n"
#define PIN_BAD			"w fail bad-secret\nx 1\n"
#define WAITING			"w status touch\nh\n"

/* A step that hangs the terminal up: no text, this for the signal. */
#define STEP_HANG_UP	(-1)

/* What the test types or signals once the terminal shows a text (NULL: at once), after a while. */
struct step {
	const char *after;
	int delay_ms;
	const char *type;
	int signal_number;
};

/* What one run came to. */
struct run {
	int result;		/* what passkey_authenticate returned, -1 when it did not return */
	int status;		/* the process's wait status */
	int stopped;		/* whether it was ever stopped */
	int cpu;		/* sudo's own processor time in milliseconds, -1 when it did not return */
	int echo;		/* whether the terminal echoes after it */
	int milliseconds;
	char terminal[8192];
	char errors[4096];
	char log[4096];
	char calls[1024];
	char facts[1024];
	char request[1024];	/* auth-fido2's, empty when it was not asked */
	char pin_request[1024];	/* the last request of the account's PIN, empty when not asked */
	char enrolled[256];	/* enrolled's request, empty when passkey was not run */
	char wiped[256];	/* "seen" for each request with a secret written, "dirty" for each look that found it left */
	char rest[256];		/* what -S left of standard input, for the command */
	int left;		/* passkeys, and their children, still there */
};

static int checks;
static int failures;
static const char *work;

/* What one run makes fail or go wrong; set before it, the run's process has them. */
static int test_interrupted_waits;	/* how many waitpid calls for each child say EINTR first */
static int test_signal_release;		/* at which putting back of the signals SIGTERM comes, 0 for none */
static int test_fork_fails;		/* which fork fails, with SIGTERM waiting, 0 for none */
static int test_fork_signal;		/* whether that fork has the signal */
static int test_block_hang_up;		/* whether sudo runs with SIGHUP held */

/* The account's PIN's answers: every run's, and the first run's alone when given. */
static const char *test_auth_script = "w fail internal\nx 1\n";
static const char *test_auth_first_script;

/* How the account is asked: with a password or without one, and -S's standard input. */
static int test_password = 1;
static int test_stdin;
static const char *test_input = "";

/* The run's process, and what was seen in it. */
static pid_t test_sudo_pid;
static int test_releases;
static int test_forks;
static const unsigned char *test_request;
static size_t test_request_length;
static const unsigned char *test_pin_request;
static size_t test_pin_request_length;

static void check(int good, int line, const char *text);
static void check_text(const char *actual, const char *expected, int line);
static void test_reply(void);
static void test_tap(void);
static void test_signed(void);
static void test_pin(void);
static void test_account_pin(void);
static void test_no_password(void);
static void alone_both(void);
static void alone_one(void);
static void alone_failures(void);
static void alone_from_stdin(void);
static void alone_before(void);
static void check_no_word(const struct run *run, int line);
static void stdin_give(void);
static void stdin_rest(void);
static void account_pin_wrong(void);
static void account_pin_failures(void);
static void test_refusals(void);
static void test_answers(void);
static void test_waits(void);
static void test_signals(void);
static void test_before(void);
static void test_ended(void);
static void test_interrupted(void);
static void test_late_signals(void);
static void test_end_of_file(void);
static void request_look(void);
static void request_check(const unsigned char *request, size_t length);
static void run_sudo(struct run *run, const char *enrolled, const char *auth, uid_t uid, int terminal, const struct step *steps);
static void run_child(uid_t uid, int terminal, const char *slave);
static void run_authenticate(uid_t uid);
static void run_left(struct run *run);
static int run_now_ms(void);
static void file_path(char *path, size_t size, const char *name);
static void file_write(const char *name, const char *text, const char *mode);
static void file_read(const char *name, char *text, size_t size);
static void file_clear(const char *name);
static int count_of(const char *text, const char *part);

int test_setgroups(size_t count, const gid_t *groups);
int test_setgid(gid_t gid);
int test_setuid(uid_t uid);
void test_syslog(int priority, const char *format, ...);
void test_openlog(const char *name, int option, int facility);
void test_closelog(void);
pid_t test_fork(void);
pid_t test_waitpid(pid_t child, int *status, int options);
int test_sigaction(int number, const struct sigaction *action, struct sigaction *old);
ssize_t test_write(int descriptor, const void *bytes, size_t count);
int test_close(int descriptor);

int
main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: sudo-passkey-host-test FAKE_DIR\n");
		return 2;
	}
	work = argv[1];
	test_reply();
	test_tap();
	test_signed();
	test_pin();
	test_account_pin();
	test_refusals();
	test_answers();
	test_waits();
	test_signals();
	test_before();
	test_ended();
	test_interrupted();
	test_late_signals();
	test_end_of_file();
	test_no_password();
	printf("sudo-passkey-host-test: %d checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("sudo-passkey-host-test: FAIL\n");
		return 1;
	}
	printf("sudo-passkey-host-test: PASS\n");
	return 0;
}

/* Counts a check, and says where it failed. */
static void
check(int good, int line, const char *text)
{
	checks++;
	if (!good) {
		failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

/* Counts a comparison of texts, and shows both when they differ. */
static void
check_text(const char *actual, const char *expected, int line)
{
	checks++;
	if (strcmp(actual, expected) != 0) {
		failures++;
		printf("FAIL line %d: got '%s', expected '%s'\n", line, actual, expected);
	}
}

/* The answer's reading on its own. */
static void
test_reply(void)
{
	static char long_text[SUDO_PASSKEY_ANSWER_MAX + 2U];
	char line[SUDO_PASSKEY_ANSWER_MAX + 1U];
	char word[32];
	int key_pin;
	int touch;
	size_t index;
	static const char *const words[][2] = {
		{ "bad-key-pin", "the PIN of the security key was wrong" },
		{ "key-locked", "the security key is locked, or must be plugged in again" },
		{ "key-replug", "the security key is locked, or must be plugged in again" },
		{ "no-key", "no registered security key was touched" },
		{ "many-keys", "no registered security key was touched" },
		{ "timeout", "no registered security key was touched" },
		{ "busy", "the security key could not be used" },
		{ "no-pin", "the security key could not be used" },
		{ "style-off", "the security key could not be used" },
		{ "not-enrolled", "the security key could not be used" },
		{ "locked-account", "the security key could not be used" },
		{ "cloned", "the security key could not be used" },
		{ "bad-request", "the security key could not be used" },
		{ "device", "the security key could not be used" },
		{ "internal", "the security key could not be used" },
		{ "canceled", "the security key could not be used" },
		{ "no-such-word", "the security key could not be used" }
	};

#define READ(text, ended) passkey_reply_read(text, sizeof(text) - 1U, ended, &touch, line, sizeof(line))

	CHECK(READ("", 0) == PASSKEY_ANSWER_MORE && touch == 0);
	CHECK(READ("", 1) == PASSKEY_ANSWER_BAD);
	CHECK(READ("status touch\n", 0) == PASSKEY_ANSWER_MORE && touch == 1);
	CHECK(READ("status touch\nstatus touch\n", 1) == PASSKEY_ANSWER_BAD);
	CHECK(READ("status touch\nstatus touch\nok uid=1000\n", 1) == PASSKEY_ANSWER_OK && touch == 1);
	CHECK_TEXT(line, "ok uid=1000");
	CHECK(READ("ok uid=1000\n", 0) == PASSKEY_ANSWER_MORE);
	CHECK(READ("ok uid=1000\n", 1) == PASSKEY_ANSWER_OK && touch == 0);
	CHECK(READ("ok uid=1000", 0) == PASSKEY_ANSWER_MORE);
	CHECK(READ("ok uid=1000", 1) == PASSKEY_ANSWER_BAD);
	CHECK(READ("fail no-key\n", 1) == PASSKEY_ANSWER_FAIL);
	CHECK_TEXT(line, "fail no-key");
	CHECK(READ("ok uid=1000\nok uid=1000\n", 1) == PASSKEY_ANSWER_BAD);
	CHECK(READ("ok uid=1000\nx", 0) == PASSKEY_ANSWER_BAD);
	CHECK(READ("ok uid=1000\n\n", 1) == PASSKEY_ANSWER_BAD);
	CHECK(READ("status replug\n", 0) == PASSKEY_ANSWER_BAD);
	CHECK(READ("hello\n", 1) == PASSKEY_ANSWER_BAD);
	CHECK(READ("ok\n", 1) == PASSKEY_ANSWER_BAD);
	CHECK(READ("ok uid=\0001000\n", 1) == PASSKEY_ANSWER_BAD);

	/* 4096 bytes are an answer, one more is not. */
	memset(long_text, 'a', sizeof(long_text));
	memcpy(long_text, "ok ", 3U);
	long_text[SUDO_PASSKEY_ANSWER_MAX - 1U] = '\n';
	CHECK(passkey_reply_read(long_text, SUDO_PASSKEY_ANSWER_MAX, 1, &touch, line, sizeof(line)) == PASSKEY_ANSWER_OK);
	long_text[SUDO_PASSKEY_ANSWER_MAX - 1U] = 'a';
	long_text[SUDO_PASSKEY_ANSWER_MAX] = '\n';
	CHECK(passkey_reply_read(long_text, SUDO_PASSKEY_ANSWER_MAX + 1U, 1, &touch, line, sizeof(line)) == PASSKEY_ANSWER_BAD);

	/* Signed in: the caller's own user ID and nothing more. */
	CHECK(passkey_reply_signed("ok uid=1000", 1000) == 1);
	CHECK(passkey_reply_signed("ok uid=1001", 1000) == 0);
	CHECK(passkey_reply_signed("ok uid=100", 1000) == 0);
	CHECK(passkey_reply_signed("ok uid=10000", 1000) == 0);
	CHECK(passkey_reply_signed("ok uid=1000 x", 1000) == 0);
	CHECK(passkey_reply_signed("fail uid=1000", 1000) == 0);

	/* A key that may sign in: the caller's, one or more, the security key among the methods. */
	key_pin = 7;
	CHECK(passkey_reply_enrolled("ok uid=1000 pin=0 fido2=1 key-pin=1 key-touch=1 methods=7", 1000, &key_pin) == 1);
	CHECK(key_pin == 1);
	CHECK(passkey_reply_enrolled("ok uid=1000 pin=1 fido2=2 key-pin=0 key-touch=0 methods=4 key=0123/6b", 1000, &key_pin) == 1);
	CHECK(key_pin == 0);
	CHECK(passkey_reply_enrolled("ok uid=1001 fido2=1 key-pin=1 methods=7", 1000, &key_pin) == 0);
	CHECK(passkey_reply_enrolled("ok uid=10000 fido2=1 key-pin=1 methods=7", 1000, &key_pin) == 0);
	CHECK(passkey_reply_enrolled("ok uid=1000 fido2=0 key-pin=1 methods=7", 1000, &key_pin) == 0);
	CHECK(passkey_reply_enrolled("ok uid=1000 fido2=1 key-pin=1 methods=3", 1000, &key_pin) == 0);
	CHECK(passkey_reply_enrolled("ok uid=1000 fido2=1 key-pin=2 methods=7", 1000, &key_pin) == 0);
	CHECK(passkey_reply_enrolled("ok uid=1000 fido2=1 methods=7", 1000, &key_pin) == 0);
	CHECK(passkey_reply_enrolled("ok uid=1000 key-pin=1 methods=7", 1000, &key_pin) == 0);
	CHECK(passkey_reply_enrolled("ok uid=1000 fido2=x key-pin=1 methods=7", 1000, &key_pin) == 0);
	CHECK(passkey_reply_enrolled("ok uid=1000 fido2= key-pin=1 methods=7", 1000, &key_pin) == 0);

	/* A PIN that the sign-in methods take: the caller's, pin= 1, the PIN among the methods. */
	CHECK(passkey_reply_pin("ok uid=1000 pin=1 fido2=1 key-pin=0 key-touch=1 methods=7", 1000) == 1);
	CHECK(passkey_reply_pin("ok uid=1000 pin=1 fido2=0 key-pin=1 key-touch=1 methods=3", 1000) == 1);
	CHECK(passkey_reply_pin("ok uid=1000 pin=0 fido2=1 methods=7", 1000) == 0);
	CHECK(passkey_reply_pin("ok uid=1000 pin=1 fido2=1 methods=5", 1000) == 0);
	CHECK(passkey_reply_pin("ok uid=1000 pin=2 methods=7", 1000) == 0);
	CHECK(passkey_reply_pin("ok uid=1000 pin=11 methods=7", 1000) == 0);
	CHECK(passkey_reply_pin("ok uid=1000 pin=3 fido2=1 key-pin=0 key-touch=1 methods=7", 1000) == 1);
	CHECK(passkey_reply_pin("ok uid=1000 pin=13 methods=7", 1000) == 0);
	CHECK(passkey_reply_pin("ok uid=1000 pin=4 methods=7", 1000) == 0);
	CHECK(passkey_reply_pin("ok uid=1000 fido2=1 methods=7", 1000) == 0);
	CHECK(passkey_reply_pin("ok uid=1000 pin=1 fido2=1", 1000) == 0);
	CHECK(passkey_reply_pin("ok uid=1001 pin=1 methods=7", 1000) == 0);
	CHECK(passkey_reply_pin("fail pin-off", 1000) == 0);

	/* The word of a refusal, and what sudo says of each. */
	CHECK(passkey_reply_word("fail no-key", word, sizeof(word)) == 1);
	CHECK_TEXT(word, "no-key");
	CHECK(passkey_reply_word("fail ", word, sizeof(word)) == 0 && word[0] == '\0');
	CHECK(passkey_reply_word("fail abcdefghijklmnopqrstuvwxyz012345", word, sizeof(word)) == 0 && word[0] == '\0');
	for (index = 0U; index < sizeof(words) / sizeof(words[0]); index++)
		CHECK_TEXT(passkey_reply_reason(words[index][0]), words[index][1]);
#undef READ
}

/* One look after another at a slot, from nothing seen: '+' a card there, '-' none, each at its time. */
static int
looks(const char *what, const uint64_t *times)
{
	struct fido2_tap tap;
	int fresh;
	int count;
	size_t index;

	memset(&tap, 0, sizeof(tap));
	count = 0;
	for (index = 0U; what[index] != '\0'; index++) {
		fresh = fido2_tap_step(&tap, what[index] == '+', times[index]);
		if (fresh != 0)
			count++;
	}
	return count;
}

/* The wait for a card just put on a reader (tap.c). */
static void
test_tap(void)
{
	struct fido2_tap tap;
	uint64_t at;
	int fresh;
	int missed;

	/* Lying there from the start and never moved: never new. */
	memset(&tap, 0, sizeof(tap));
	fresh = 0;
	for (at = 0U; at <= 30000U; at += 100U)
		fresh += fido2_tap_step(&tap, 1, at);
	CHECK(fresh == 0);

	/* Lifted at 100 ms and back: new after 800 ms of empty, not after 799. */
	{
		const uint64_t back_799[] = { 0, 100, 300, 500, 700, 899 };
		const uint64_t back_800[] = { 0, 100, 300, 500, 700, 900 };

		CHECK(looks("+----+", back_799) == 0);
		CHECK(looks("+----+", back_800) == 1);
	}

	/* Empty from the start: the same. */
	{
		const uint64_t put_799[] = { 0, 200, 400, 600, 799 };
		const uint64_t put_800[] = { 0, 200, 400, 600, 800 };

		CHECK(looks("----+", put_799) == 0);
		CHECK(looks("----+", put_800) == 1);
	}

	/* One look missed for 500 ms, the card there all along: not new. */
	{
		const uint64_t once[] = { 0, 100, 300, 500, 600 };

		CHECK(looks("+---+", once) == 0);
	}

	/* Two misses with the card seen between them do not add up. */
	{
		const uint64_t twice[] = { 0, 100, 300, 500, 600, 700, 900, 1100, 1200 };

		CHECK(looks("+---+---+", twice) == 0);
	}

	/* A gap of 300 ms between two looks keeps the count, one of 301 ms starts it anew. */
	{
		const uint64_t gap_300[] = { 0, 300, 600, 900, 1100 };
		const uint64_t gap_301[] = { 0, 300, 601, 901, 1101 };

		CHECK(looks("----+", gap_300) == 1);
		CHECK(looks("----+", gap_301) == 0);
	}

	/* Once taken, the card there is not new again. */
	{
		const uint64_t after[] = { 0, 200, 400, 600, 800, 900, 1000 };

		CHECK(looks("----+++", after) == 1);
	}

	/* A clock that did not move counts no time. */
	memset(&tap, 0, sizeof(tap));
	missed = fido2_tap_step(&tap, 0, 5000U);
	missed += fido2_tap_step(&tap, 0, 5000U);
	missed += fido2_tap_step(&tap, 1, 5000U);
	CHECK(missed == 0);
}

/* A sign-in without a PIN: what is run, how, and what is said. */
static void
test_signed(void)
{
	static struct run run;

	run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.errors, "");
	CHECK_TEXT(run.log, "");
	CHECK_TEXT(run.enrolled, "enrolled\nkei\n");
	CHECK_TEXT(run.request, "auth-fido2\nkei\nsudo\n\n");
	CHECK(count_of(run.terminal, TOUCH_FIRST) == 1);
	CHECK(count_of(run.terminal, TOUCH_SECOND) == 1);
	CHECK(strstr(run.terminal, PIN_PROMPT) == NULL);
	CHECK_TEXT(run.calls, "setgroups 0\nsetgid 0\nsetuid 0\nsetgroups 0\nsetgid 0\nsetuid 0\n");
	CHECK_TEXT(run.facts,
	    "argv0=passkey env=0 fds=0,1,2, cwd=/ leader=1 handlers=0 blocked=0 umask=077 null2=1\n");
	CHECK(run.left == 0);
	CHECK(run.echo);
	CHECK_TEXT(run.wiped, "seen\n");
}

/* The PIN: asked when the account asks it, and what is sent. */
static void
test_pin(void)
{
	static struct run run;
	static char pin[128];
	static char expected[256];
	struct step steps[] = { { PIN_PROMPT, 0, NULL, 0 }, { NULL, 0, NULL, 0 } };

	/* Four bytes: sent, and never shown. */
	steps[0].type = "1234\n";
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, steps);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.request, "auth-fido2\nkei\nsudo\n1234\n");
	CHECK(strstr(run.terminal, "1234") == NULL);
	CHECK_TEXT(run.errors, "");
	CHECK_TEXT(run.log, "");
	CHECK_TEXT(run.wiped, "seen\n");

	/* Empty: the password, nothing said, the key not asked. */
	steps[0].type = "\n";
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, steps);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, "");
	CHECK_TEXT(run.request, "");

	/* Three bytes, 64 and 100, and a control character: not sent. */
	steps[0].type = "123\n";
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, steps);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_UNUSABLE);
	CHECK_TEXT(run.request, "");
	CHECK_TEXT(run.log, "");
	memset(pin, 'a', 64U);
	(void)strcpy(pin + 64, "\n");
	steps[0].type = pin;
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, steps);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_UNUSABLE);
	CHECK_TEXT(run.request, "");
	memset(pin, 'a', 100U);
	(void)strcpy(pin + 100, "\n");
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, steps);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.request, "");
	steps[0].type = "12\00134\n";
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, steps);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_UNUSABLE);
	CHECK_TEXT(run.request, "");

	/* 63 bytes: sent. */
	memset(pin, 'b', 63U);
	(void)strcpy(pin + 63, "\n");
	steps[0].type = pin;
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, steps);
	CHECK(run.result == PASSKEY_SIGNED);
	(void)snprintf(expected, sizeof(expected), "auth-fido2\nkei\nsudo\n%s", pin);
	CHECK_TEXT(run.request, expected);

	/* A wrong PIN is not asked again. */
	steps[0].type = "9999\n";
	run_sudo(&run, ENROLLED_PIN, "w fail bad-key-pin\nx 1\n", 1000, RUN_TERMINAL, steps);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_WRONG_PIN);
	CHECK(count_of(run.terminal, PIN_PROMPT) == 1);
	CHECK(strstr(run.log, "passkey: bad-key-pin") != NULL);
	CHECK(strstr(run.log, "9999") == NULL);

	/* ^C at the prompt gives it up: nothing runs, the key is not asked. */
	steps[0].type = "\003";
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, steps);
	CHECK(run.result == PASSKEY_GIVEN_UP);
	CHECK_TEXT(run.request, "");
	CHECK(strstr(run.log, "no password given") != NULL);
	CHECK(run.echo);
}

/* The account's PIN: asked first, sent to passkey and never shown. */
static void
test_account_pin(void)
{
	static struct run run;
	struct step one[] = { { ACCOUNT_KEY_PROMPT, 0, "4829\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step empty[] = { { ACCOUNT_KEY_PROMPT, 0, "\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step empty_then_key[] = { { ACCOUNT_KEY_PROMPT, 0, "\n", 0 }, { PIN_PROMPT, 0, "1234\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step only[] = { { ACCOUNT_PASSWORD_PROMPT, 0, "\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step key_pin[] = { { PIN_PROMPT, 0, "1234\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step given_up[] = { { ACCOUNT_KEY_PROMPT, 0, "\003", 0 }, { NULL, 0, NULL, 0 } };

	/* A right PIN: signed in, the key and the password not asked, the PIN nowhere. */
	test_auth_script = PIN_RIGHT;
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, one);
	CHECK(run.result == PASSKEY_SIGNED_PIN);
	CHECK_TEXT(run.pin_request, "auth\nkei\npin\n4829\n");
	CHECK_TEXT(run.request, "");
	CHECK_TEXT(run.errors, "");
	CHECK_TEXT(run.log, "");
	CHECK(strstr(run.terminal, "4829") == NULL);
	CHECK(count_of(run.terminal, ACCOUNT_KEY_PROMPT) == 1);
	CHECK_TEXT(run.wiped, "seen\n");
	CHECK(run.left == 0);
	CHECK(run.echo);

	/* Empty, with a key: the key, nothing said. */
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, empty);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.pin_request, "");
	CHECK_TEXT(run.request, "auth-fido2\nkei\nsudo\n\n");
	CHECK_TEXT(run.errors, "");
	CHECK_TEXT(run.log, "");

	/* The key's own PIN is asked after it, as the account chose. */
	run_sudo(&run, ENROLLED_BOTH_KEY_PIN, SIGNED, 1000, RUN_TERMINAL, empty_then_key);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.request, "auth-fido2\nkei\nsudo\n1234\n");
	CHECK_TEXT(run.errors, "");

	/* Empty, without a key: the password, the prompt saying so. */
	run_sudo(&run, ENROLLED_ONLY_PIN, SIGNED, 1000, RUN_TERMINAL, only);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK(strstr(run.terminal, ACCOUNT_PASSWORD_PROMPT) != NULL);
	CHECK(strstr(run.terminal, ACCOUNT_KEY_PROMPT) == NULL);
	CHECK_TEXT(run.pin_request, "");
	CHECK_TEXT(run.request, "");
	CHECK_TEXT(run.errors, "");

	account_pin_wrong();
	account_pin_failures();

	/* ^C at the prompt: nothing runs, nothing is asked. */
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, given_up);
	CHECK(run.result == PASSKEY_GIVEN_UP);
	CHECK_TEXT(run.pin_request, "");
	CHECK_TEXT(run.request, "");
	CHECK(strstr(run.log, "no password given") != NULL);
	CHECK(run.echo);

	/* The PIN turned off by the methods, a key there: as before, no PIN spoken of. */
	run_sudo(&run, "w ok uid=1000 pin=1 fido2=1 key-pin=1 key-touch=1 methods=5\nx 0\n", SIGNED, 1000, RUN_TERMINAL, key_pin);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK(strstr(run.terminal, "PIN for kei") == NULL);
	CHECK(count_of(run.terminal, PIN_PROMPT) == 1);
	CHECK_TEXT(run.pin_request, "");
	CHECK_TEXT(run.errors, "");

	test_auth_script = "w fail internal\nx 1\n";
}

/* A wrong PIN and one that is not a PIN: three tries, then the next way. */
static void
account_pin_wrong(void)
{
	static struct run run;
	struct step again[] = { { ACCOUNT_KEY_PROMPT, 0, "1111\n", 0 }, { ACCOUNT_KEY_AGAIN, 0, "4829\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step three[] = { { ACCOUNT_KEY_PROMPT, 0, "1111\n", 0 }, { ACCOUNT_KEY_AGAIN, 0, "2222\n", 0 },
	    { ACCOUNT_KEY_THIRD, 0, "3333\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step shape[] = { { ACCOUNT_KEY_PROMPT, 0, "123\n", 0 }, { ACCOUNT_KEY_AGAIN, 0, "1234567\n", 0 },
	    { ACCOUNT_KEY_THIRD, 0, "12a4\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step mixed[] = { { ACCOUNT_KEY_PROMPT, 0, "abcd\n", 0 }, { ACCOUNT_KEY_AGAIN, 0, "4829\n", 0 }, { NULL, 0, NULL, 0 } };

	/* Wrong once, then right: the same prompt, and signed in. */
	test_auth_first_script = PIN_BAD;
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, again);
	CHECK(run.result == PASSKEY_SIGNED_PIN);
	CHECK_TEXT(run.errors, SAID_PIN_WRONG);
	CHECK(count_of(run.terminal, ACCOUNT_KEY_PROMPT) == 2);
	CHECK(count_of(run.log, "passkey: bad-secret") == 1);
	CHECK_TEXT(run.pin_request, "auth\nkei\npin\n4829\n");
	CHECK_TEXT(run.request, "");
	CHECK(strstr(run.log, "1111") == NULL && strstr(run.log, "4829") == NULL);
	CHECK_TEXT(run.wiped, "seen\nseen\n");
	test_auth_first_script = NULL;

	/* Wrong three times: the key is next, and it signs in. */
	test_auth_script = PIN_BAD;
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, three);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.errors, SAID_PIN_WRONG SAID_PIN_WRONG SAID_PIN_WRONG SAID_PIN_THREE);
	CHECK(count_of(run.terminal, ACCOUNT_KEY_PROMPT) == 3);
	CHECK(count_of(run.log, "passkey: bad-secret") == 3);
	CHECK_TEXT(run.request, "auth-fido2\nkei\nsudo\n\n");
	CHECK(strstr(run.log, "3333") == NULL);

	/* Not four to six digits: not sent, and counted among the three. */
	test_auth_script = PIN_RIGHT;
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, shape);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.errors, SAID_PIN_SHAPE SAID_PIN_SHAPE SAID_PIN_SHAPE SAID_PIN_THREE);
	CHECK_TEXT(run.pin_request, "");
	CHECK_TEXT(run.log, "");
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, mixed);
	CHECK(run.result == PASSKEY_SIGNED_PIN);
	CHECK_TEXT(run.errors, SAID_PIN_SHAPE);
	CHECK_TEXT(run.pin_request, "auth\nkei\npin\n4829\n");

	test_auth_script = "w fail internal\nx 1\n";
}

/* The PIN off, or not usable: said once, and the next way at once. */
static void
account_pin_failures(void)
{
	static struct run run;
	struct step key[] = { { ACCOUNT_KEY_PROMPT, 0, "4829\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step password[] = { { ACCOUNT_PASSWORD_PROMPT, 0, "4829\n", 0 }, { NULL, 0, NULL, 0 } };
	static const char *const scripts[][2] = {
		{ "w fail not-enrolled\nx 1\n", "passkey: not-enrolled" },
		{ "w fail style-off\nx 1\n", "passkey: style-off" },
		{ "w fail \nx 1\n", "passkey: unknown" },
		{ "w ok uid=1001\nx 0\n", "passkey: bad answer" },
		{ "w ok uid=1000\nx 1\n", "passkey: bad answer" },
		{ "p ok uid=1000\nx 0\n", "passkey: bad answer" },
		{ "h\n", "passkey: no answer" }
	};
	size_t index;

	/* Off: the key at once, without a key the password. */
	test_auth_script = "w fail pin-off\nx 1\n";
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, key);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.errors, SAID_PIN_OFF);
	CHECK(strstr(run.log, "passkey: pin-off") != NULL);
	CHECK(count_of(run.terminal, ACCOUNT_KEY_PROMPT) == 1);
	run_sudo(&run, ENROLLED_ONLY_PIN, SIGNED, 1000, RUN_TERMINAL, password);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_PIN_OFF);
	CHECK_TEXT(run.request, "");

	/* Any other refusal, a wrong answer or none. */
	for (index = 0U; index < sizeof(scripts) / sizeof(scripts[0]); index++) {
		test_auth_script = scripts[index][0];
		run_sudo(&run, ENROLLED_ONLY_PIN, SIGNED, 1000, RUN_TERMINAL, password);
		CHECK(run.result == PASSKEY_USE_PASSWORD);
		CHECK_TEXT(run.errors, SAID_PIN_UNUSABLE);
		CHECK(strstr(run.log, scripts[index][1]) != NULL);
		CHECK(count_of(run.terminal, ACCOUNT_PASSWORD_PROMPT) == 1);
		CHECK_TEXT(run.request, "");
		CHECK(run.left == 0);
	}

	test_auth_script = "w fail internal\nx 1\n";
}

/* A refusal of the key's: the sentence and the word in the log. */
static void
test_refusals(void)
{
	static struct run run;
	static const char *const words[][2] = {
		{ "key-locked", SAID_LOCKED },
		{ "no-key", SAID_NOT_TOUCHED },
		{ "timeout", SAID_NOT_TOUCHED },
		{ "style-off", SAID_UNUSABLE },
		{ "bad-request", SAID_UNUSABLE }
	};
	char script[128];
	char logged[64];
	size_t index;

	for (index = 0U; index < sizeof(words) / sizeof(words[0]); index++) {
		(void)snprintf(script, sizeof(script), "w fail %s\nx 1\n", words[index][0]);
		run_sudo(&run, ENROLLED_NO_PIN, script, 1000, RUN_TERMINAL, NULL);
		CHECK(run.result == PASSKEY_USE_PASSWORD);
		CHECK_TEXT(run.errors, words[index][1]);
		(void)snprintf(logged, sizeof(logged), "passkey: %s", words[index][0]);
		CHECK(strstr(run.log, logged) != NULL);
	}

	/* enrolled refuses: passkey's word too, and the key not asked. */
	run_sudo(&run, "w fail internal\nx 1\n", SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_NOT_ENROLLED);
	CHECK(strstr(run.log, "passkey: internal") != NULL);
	CHECK_TEXT(run.request, "");

	/* No key that may sign in. */
	run_sudo(&run, "w ok uid=1000 fido2=0 key-pin=1 key-touch=1 methods=7\nx 0\n", SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK_TEXT(run.errors, SAID_NOT_SET);
	CHECK_TEXT(run.log, "");
	CHECK_TEXT(run.request, "");
	run_sudo(&run, "w ok uid=1000 fido2=1 key-pin=1 key-touch=1 methods=3\nx 0\n", SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK_TEXT(run.errors, SAID_NOT_SET);
	run_sudo(&run, "w ok uid=1001 fido2=1 key-pin=0 key-touch=1 methods=7\nx 0\n", SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK_TEXT(run.errors, SAID_NOT_SET);
	CHECK_TEXT(run.request, "");
}

/* Answers that do not sign the caller in, though they look like it. */
static void
test_answers(void)
{
	static struct run run;
	static const char *const scripts[] = {
		"w ok uid=1001\nx 0\n",
		"w ok uid=1000\nw ok uid=1000\nx 0\n",
		"w ok uid=1000\nx 1\n",
		"p ok uid=1000\nx 0\n",
		"b 4097\nw ok uid=1000\nx 0\n",
		"w ok uid=1000\nz\nx 0\n",
		"w ok uid=1000 id=x\nx 0\n",
		"x 0\n"
	};
	size_t index;

	for (index = 0U; index < sizeof(scripts) / sizeof(scripts[0]); index++) {
		run_sudo(&run, ENROLLED_NO_PIN, scripts[index], 1000, RUN_TERMINAL, NULL);
		CHECK(run.result == PASSKEY_USE_PASSWORD);
		CHECK_TEXT(run.errors, SAID_UNUSABLE);
		CHECK(strstr(run.log, "passkey: bad answer") != NULL);
		CHECK(run.left == 0);
	}

	/* enrolled's answer too must end with status 0. */
	run_sudo(&run, "w ok uid=1000 fido2=1 key-pin=0 key-touch=1 methods=7\nx 2\n", SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_NOT_ENROLLED);
	CHECK_TEXT(run.request, "");
}

/* Time and Enter: passkey is ended, with all it started. */
static void
test_waits(void)
{
	static struct run run;
	struct step enter[] = { { TOUCH_SECOND, 200, "\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step early[] = { { NULL, 100, "\n", 0 }, { NULL, 0, NULL, 0 } };

	/* The key waited for too long (the test's deadline is 3 s). */
	run_sudo(&run, ENROLLED_NO_PIN, WAITING, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_UNUSABLE);
	CHECK(strstr(run.log, "passkey: no answer") != NULL);
	CHECK(run.milliseconds >= 2900 && run.milliseconds < 6000);
	CHECK(run.left == 0);
	CHECK(run.echo);

	/* An answer never ended. */
	run_sudo(&run, ENROLLED_NO_PIN, "w ok uid=1000\nh\n", 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK(run.left == 0);

	/* One that ignores SIGTERM is killed; its own child goes with the group. */
	run_sudo(&run, ENROLLED_NO_PIN, "t\ng\nw status touch\nh\n", 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK(run.left == 0);
	run_sudo(&run, ENROLLED_NO_PIN, "g\nw status touch\nh\n", 1000, RUN_TERMINAL, NULL);
	CHECK(run.left == 0);

	/* enrolled waited for too long (2 s here). */
	run_sudo(&run, "h\n", SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_NOT_ENROLLED);
	CHECK(strstr(run.log, "passkey: no answer") != NULL);
	CHECK(run.milliseconds >= 1900 && run.milliseconds < 4000);
	CHECK_TEXT(run.request, "");
	CHECK(run.left == 0);

	/* Enter: the password at once, nothing more said. */
	run_sudo(&run, ENROLLED_NO_PIN, WAITING, 1000, RUN_TERMINAL, enter);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, "");
	CHECK_TEXT(run.log, "");
	CHECK(run.milliseconds < 2500);
	CHECK(run.left == 0);
	CHECK(run.echo);

	/* A line typed before the key was waited for is dropped. */
	run_sudo(&run, ENROLLED_NO_PIN, "s 500\nw status touch\ns 300\nw ok uid=1000\nx 0\n", 1000, RUN_TERMINAL, early);
	CHECK(run.result == PASSKEY_SIGNED);
}

/* Signals while the key is waited for: passkey ends first, then sudo by the signal. */
static void
test_signals(void)
{
	static struct run run;
	static const int ending[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT };
	struct step steps[] = { { TOUCH_SECOND, 200, NULL, 0 }, { NULL, 0, NULL, 0 } };
	struct step stop[] = { { TOUCH_SECOND, 200, NULL, SIGTSTP }, { NULL, 500, "\n", 0 }, { NULL, 0, NULL, 0 } };
	size_t index;

	for (index = 0U; index < sizeof(ending) / sizeof(ending[0]); index++) {
		steps[0].signal_number = ending[index];
		run_sudo(&run, ENROLLED_NO_PIN, WAITING, 1000, RUN_TERMINAL, steps);
		CHECK(run.result == -1);
		CHECK(WIFSIGNALED(run.status) && WTERMSIG(run.status) == ending[index]);
		CHECK(run.left == 0);
		CHECK(run.echo);
		CHECK_TEXT(run.errors, "");
	}

	/* SIGTSTP is held off: sudo goes on, and Enter still answers. */
	run_sudo(&run, ENROLLED_NO_PIN, WAITING, 1000, RUN_TERMINAL, stop);
	CHECK(!run.stopped);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK(run.left == 0);
}

/* What keeps passkey from being run at all. */
static void
test_before(void)
{
	static struct run run;
	char program[4096];
	char aside[4096];

	/* A system account. */
	run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 999, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_UNAVAILABLE);
	CHECK_TEXT(run.enrolled, "");

	/* No terminal, or not in its foreground. */
	run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 1000, RUN_NO_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_TERMINAL);
	CHECK_TEXT(run.enrolled, "");
	run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 1000, RUN_BACKGROUND, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_TERMINAL);
	CHECK_TEXT(run.enrolled, "");

	/* No program that can be run. */
	file_path(program, sizeof(program), "passkey");
	CHECK(chmod(program, 0644) == 0);
	run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_UNAVAILABLE);
	CHECK(chmod(program, 0755) == 0);

	/* One that cannot be executed: sudo goes on to the password. */
	file_path(aside, sizeof(aside), "passkey.real");
	CHECK(rename(program, aside) == 0);
	file_write("passkey", "not a program\n", "w");
	CHECK(chmod(program, 0755) == 0);
	run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_NOT_ENROLLED);
	CHECK(rename(aside, program) == 0);
}

/* A passkey that had to be ended has not succeeded, whatever it wrote and however it then exits. */
static void
test_ended(void)
{
	static struct run run;
	static const char *const answered = "e\nw status touch\nw ok uid=1000\nc\nh\n";
	struct step cancel[] = { { TOUCH_SECOND, 200, NULL, SIGTERM }, { NULL, 0, NULL, 0 } };

	/* Out of time (3 s here) after "ok": passkey exits with 0 on SIGTERM, and nobody is signed in. */
	run_sudo(&run, ENROLLED_NO_PIN, answered, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_UNUSABLE);
	CHECK(strstr(run.log, "passkey: bad answer") != NULL);
	CHECK(run.milliseconds >= 2900 && run.milliseconds < 6000);
	CHECK(run.left == 0);
	CHECK(run.echo);

	/* The same of "enrolled" (2 s here): the key is not asked. */
	run_sudo(&run, "e\nw ok uid=1000 fido2=1 key-pin=0 key-touch=1 methods=7\nc\nh\n", SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_NOT_ENROLLED);
	CHECK_TEXT(run.request, "");
	CHECK(run.left == 0);

	/* Given up after "ok": sudo ends by the signal. */
	run_sudo(&run, ENROLLED_NO_PIN, answered, 1000, RUN_TERMINAL, cancel);
	CHECK(run.result == -1);
	CHECK(WIFSIGNALED(run.status) && WTERMSIG(run.status) == SIGTERM);
	CHECK(run.left == 0);
	CHECK(run.echo);
}

/* A wait that says EINTR is gone on with. */
static void
test_interrupted(void)
{
	static struct run run;

	test_interrupted_waits = 3;

	/* passkey ending on its own. */
	run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.errors, "");
	CHECK(run.left == 0);

	/* passkey being ended, one that ignores SIGTERM: it is still killed and waited for. */
	run_sudo(&run, ENROLLED_NO_PIN, "t\nw status touch\nh\n", 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK(run.left == 0);
	CHECK(run.milliseconds >= 3400);

	test_interrupted_waits = 0;
}

/* A signal that comes while the signals are put back, or with a fork that fails, is not lost. */
static void
test_late_signals(void)
{
	static struct run run;
	int which;

	/* As "enrolled"'s run, then the key's, puts them back. */
	for (which = 1; which <= 2; which++) {
		test_signal_release = which;
		run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 1000, RUN_TERMINAL, NULL);
		CHECK(run.result == -1);
		CHECK(WIFSIGNALED(run.status) && WTERMSIG(run.status) == SIGTERM);
		CHECK_TEXT(run.request, which == 1 ? "" : "auth-fido2\nkei\nsudo\n\n");
		CHECK(run.left == 0);
		CHECK(run.echo);
	}
	test_signal_release = 0;

	/* The fork of either run fails: the password, or the signal that waited. */
	for (which = 1; which <= 2; which++) {
		test_fork_fails = which;
		test_fork_signal = 0;
		run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 1000, RUN_TERMINAL, NULL);
		CHECK(run.result == PASSKEY_USE_PASSWORD);
		CHECK_TEXT(run.errors, which == 1 ? SAID_NOT_ENROLLED : SAID_UNUSABLE);
		CHECK_TEXT(run.request, "");

		test_fork_signal = 1;
		run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 1000, RUN_TERMINAL, NULL);
		CHECK(run.result == -1);
		CHECK(WIFSIGNALED(run.status) && WTERMSIG(run.status) == SIGTERM);
		CHECK_TEXT(run.errors, "");
	}
	test_fork_fails = 0;
	test_fork_signal = 0;
}

/* Ctrl-D leaves Enter watched for; a terminal that is gone is read no more; neither spins. */
static void
test_end_of_file(void)
{
	static struct run run;
	struct step enter[] = { { TOUCH_SECOND, 200, "\004", 0 }, { NULL, 500, "\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step alone[] = { { TOUCH_SECOND, 200, "\004", 0 }, { NULL, 0, NULL, 0 } };
	struct step gone[] = { { TOUCH_SECOND, 200, NULL, STEP_HANG_UP }, { NULL, 0, NULL, 0 } };

	/* Enter after Ctrl-D still gives the key up. */
	run_sudo(&run, ENROLLED_NO_PIN, WAITING, 1000, RUN_TERMINAL, enter);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, "");
	CHECK_TEXT(run.log, "");
	CHECK(run.milliseconds < 2500);
	CHECK(run.left == 0);
	CHECK(run.echo);

	/* Waited out after Ctrl-D (3 s here), the processor hardly used. */
	run_sudo(&run, ENROLLED_NO_PIN, WAITING, 1000, RUN_TERMINAL, alone);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_UNUSABLE);
	CHECK(run.milliseconds >= 2900);
	CHECK(run.cpu >= 0 && run.cpu < 1000);
	CHECK(run.left == 0);
	CHECK(run.echo);

	/* The terminal gone, with SIGHUP held so that sudo goes on. */
	test_block_hang_up = 1;
	run_sudo(&run, ENROLLED_NO_PIN, WAITING, 1000, RUN_TERMINAL, gone);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK(run.milliseconds >= 2900);
	CHECK(run.cpu >= 0 && run.cpu < 1000);
	CHECK(run.left == 0);
	test_block_hang_up = 0;
}

/* An account without a password: no password is spoken of or asked, and only the PIN and the key sign in. */
static void
test_no_password(void)
{
	test_password = 0;
	alone_both();
	alone_one();
	alone_failures();
	alone_from_stdin();
	alone_before();
	test_password = 1;
	test_stdin = 0;
	test_input = "";
	test_auth_script = "w fail internal\nx 1\n";
}

/* The PIN and a key: the PIN first, an empty one the key, the Enter of the touch giving up. */
static void
alone_both(void)
{
	static struct run run;
	struct step right[] = { { ACCOUNT_KEY_PROMPT, 0, "4829\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step empty[] = { { ACCOUNT_KEY_PROMPT, 0, "\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step key_pin[] = { { ACCOUNT_KEY_PROMPT, 0, "\n", 0 }, { ALONE_KEY_PIN_PROMPT, 0, "1234\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step give_up[] = { { ACCOUNT_KEY_PROMPT, 0, "\n", 0 }, { ALONE_TOUCH_SECOND, 200, "\n", 0 }, { NULL, 0, NULL, 0 } };

	test_auth_script = PIN_RIGHT;
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, right);
	CHECK(run.result == PASSKEY_SIGNED_PIN);
	CHECK_TEXT(run.pin_request, "auth\nkei\npin\n4829\n");
	CHECK_TEXT(run.request, "");
	CHECK_TEXT(run.errors, "");
	check_no_word(&run, __LINE__);

	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, empty);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.request, "auth-fido2\nkei\nsudo\n\n");
	CHECK(count_of(run.terminal, ALONE_TOUCH_SECOND) == 1);
	CHECK(count_of(run.terminal, TOUCH_SECOND) == 0);
	CHECK_TEXT(run.errors, "");
	check_no_word(&run, __LINE__);

	/* The key's own PIN, its prompt without a next way. */
	run_sudo(&run, ENROLLED_BOTH_KEY_PIN, SIGNED, 1000, RUN_TERMINAL, key_pin);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.request, "auth-fido2\nkei\nsudo\n1234\n");
	check_no_word(&run, __LINE__);

	/* The touch given up with Enter: nothing said by passkey.c. */
	run_sudo(&run, ENROLLED_BOTH, WAITING, 1000, RUN_TERMINAL, give_up);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK(count_of(run.terminal, ALONE_TOUCH_SECOND) == 1);
	CHECK_TEXT(run.errors, "");
	CHECK(run.left == 0);
	CHECK(run.echo);
	check_no_word(&run, __LINE__);
}

/* One of the two alone: its prompt names no next way, and an empty PIN is a wrong shape. */
static void
alone_one(void)
{
	static struct run run;
	struct step empty_then_right[] = { { ALONE_PROMPT, 0, "\n", 0 }, { ALONE_AGAIN, 0, "4829\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step empty[] = { { ALONE_PROMPT, 0, "\n", 0 }, { ALONE_AGAIN, 0, "\n", 0 }, { ALONE_THIRD, 0, "\n", 0 },
	    { NULL, 0, NULL, 0 } };
	struct step key_empty[] = { { ALONE_KEY_PIN_PROMPT, 0, "\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step key_pin[] = { { ALONE_KEY_PIN_PROMPT, 0, "1234\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step key_short[] = { { ALONE_KEY_PIN_PROMPT, 0, "123\n", 0 }, { NULL, 0, NULL, 0 } };

	test_auth_script = PIN_RIGHT;
	run_sudo(&run, ENROLLED_ONLY_PIN, SIGNED, 1000, RUN_TERMINAL, empty_then_right);
	CHECK(run.result == PASSKEY_SIGNED_PIN);
	CHECK_TEXT(run.errors, SAID_PIN_SHAPE);
	CHECK(strstr(run.terminal, "(empty for") == NULL);
	CHECK_TEXT(run.pin_request, "auth\nkei\npin\n4829\n");
	CHECK_TEXT(run.request, "");
	check_no_word(&run, __LINE__);

	/* Three empty ones are the three tries. */
	run_sudo(&run, ENROLLED_ONLY_PIN, SIGNED, 1000, RUN_TERMINAL, empty);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_PIN_SHAPE SAID_PIN_SHAPE SAID_PIN_SHAPE SAID_PIN_THREE);
	CHECK_TEXT(run.pin_request, "");
	CHECK_TEXT(run.request, "");
	check_no_word(&run, __LINE__);

	/* A key alone: its PIN's prompt, an empty one the end. */
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, key_empty);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, "");
	CHECK_TEXT(run.request, "");
	check_no_word(&run, __LINE__);
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, key_pin);
	CHECK(run.result == PASSKEY_SIGNED);
	CHECK_TEXT(run.request, "auth-fido2\nkei\nsudo\n1234\n");
	check_no_word(&run, __LINE__);
	run_sudo(&run, ENROLLED_PIN, SIGNED, 1000, RUN_TERMINAL, key_short);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_UNUSABLE);
	CHECK_TEXT(run.request, "");
	check_no_word(&run, __LINE__);
}

/* Neither signs in: each says why, and there is no next way. */
static void
alone_failures(void)
{
	static struct run run;
	struct step three[] = { { ALONE_PROMPT, 0, "1111\n", 0 }, { ALONE_AGAIN, 0, "2222\n", 0 },
	    { ALONE_THIRD, 0, "3333\n", 0 }, { NULL, 0, NULL, 0 } };
	struct step one[] = { { ALONE_PROMPT, 0, "4829\n", 0 }, { NULL, 0, NULL, 0 } };

	test_auth_script = PIN_BAD;
	run_sudo(&run, ENROLLED_ONLY_PIN, SIGNED, 1000, RUN_TERMINAL, three);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_PIN_WRONG SAID_PIN_WRONG SAID_PIN_WRONG SAID_PIN_THREE);
	CHECK(count_of(run.log, "passkey: bad-secret") == 3);
	check_no_word(&run, __LINE__);

	test_auth_script = "w fail pin-off\nx 1\n";
	run_sudo(&run, ENROLLED_ONLY_PIN, SIGNED, 1000, RUN_TERMINAL, one);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, SAID_PIN_OFF);
	check_no_word(&run, __LINE__);

	run_sudo(&run, ENROLLED_NO_PIN, "w fail no-key\nx 1\n", 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_NOT_TOUCHED);
	check_no_word(&run, __LINE__);

	run_sudo(&run, "w ok uid=1000 pin=0 fido2=0 key-pin=1 key-touch=1 methods=7\nx 0\n", SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_NOT_SET);
	CHECK_TEXT(run.request, "");
	check_no_word(&run, __LINE__);

	run_sudo(&run, "w fail internal\nx 1\n", SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_NOT_ENROLLED);
	CHECK_TEXT(run.request, "");
	check_no_word(&run, __LINE__);
}

/* -S: one line of standard input is the PIN, once, and no key; no terminal is needed. */
static void
alone_from_stdin(void)
{
	static struct run run;
	static const char *const enrolled[] = { ENROLLED_ONLY_PIN, ENROLLED_BOTH };
	size_t index;

	test_stdin = 1;
	test_input = "4829\nfor the command\n";
	test_auth_script = PIN_RIGHT;
	for (index = 0U; index < sizeof(enrolled) / sizeof(enrolled[0]); index++) {
		run_sudo(&run, enrolled[index], SIGNED, 1000, RUN_NO_TERMINAL, NULL);
		CHECK(run.result == PASSKEY_SIGNED_PIN);
		CHECK_TEXT(run.errors, ALONE_PROMPT);
		CHECK_TEXT(run.pin_request, "auth\nkei\npin\n4829\n");
		CHECK_TEXT(run.request, "");
		CHECK_TEXT(run.rest, "for the command\n");
		CHECK_TEXT(run.wiped, "seen\n");
		check_no_word(&run, __LINE__);
	}

	/* The terminal there is not asked. */
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_SIGNED_PIN);
	CHECK_TEXT(run.terminal, "");

	/* A wrong one, checked once, and the key not asked. */
	test_auth_script = PIN_BAD;
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_NO_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_PROMPT SAID_PIN_WRONG);
	CHECK(count_of(run.log, "passkey: bad-secret") == 1);
	CHECK_TEXT(run.wiped, "seen\n");
	CHECK_TEXT(run.request, "");
	check_no_word(&run, __LINE__);

	/* Turned off: the same, and the key not asked. */
	test_auth_script = "w fail pin-off\nx 1\n";
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_NO_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_PROMPT SAID_PIN_OFF);
	CHECK_TEXT(run.request, "");
	check_no_word(&run, __LINE__);

	/* Empty, or the input at its end: not sent. */
	test_auth_script = PIN_RIGHT;
	test_input = "\n4829\n";
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_NO_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_PROMPT SAID_PIN_SHAPE);
	CHECK_TEXT(run.pin_request, "");
	CHECK_TEXT(run.request, "");
	check_no_word(&run, __LINE__);
	test_input = "";
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_NO_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_PROMPT SAID_PIN_SHAPE);
	CHECK_TEXT(run.pin_request, "");
	check_no_word(&run, __LINE__);

	/* No PIN set up: said, the line not read, the key not asked. */
	test_input = "4829\n";
	run_sudo(&run, ENROLLED_NO_PIN, SIGNED, 1000, RUN_NO_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_NO_PIN);
	CHECK_TEXT(run.pin_request, "");
	CHECK_TEXT(run.request, "");
	CHECK_TEXT(run.rest, "4829\n");
	check_no_word(&run, __LINE__);
	test_stdin = 0;
}

/* What keeps passkey from being run, or the PIN from being asked. */
static void
alone_before(void)
{
	static struct run run;
	char program[4096];

	run_sudo(&run, ENROLLED_BOTH, SIGNED, 999, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_UNAVAILABLE);
	CHECK_TEXT(run.enrolled, "");
	check_no_word(&run, __LINE__);

	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_NO_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_TERMINAL);
	CHECK_TEXT(run.enrolled, "");
	check_no_word(&run, __LINE__);
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_BACKGROUND, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_TERMINAL);
	check_no_word(&run, __LINE__);

	file_path(program, sizeof(program), "passkey");
	CHECK(chmod(program, 0644) == 0);
	run_sudo(&run, ENROLLED_BOTH, SIGNED, 1000, RUN_TERMINAL, NULL);
	CHECK(run.result == PASSKEY_USE_PASSWORD);
	CHECK_TEXT(run.errors, ALONE_UNAVAILABLE);
	check_no_word(&run, __LINE__);
	CHECK(chmod(program, 0755) == 0);
}

/* Nothing sudo says of an account without a password names one. */
static void
check_no_word(const struct run *run, int line)
{
	check(strstr(run->errors, "password") == NULL, line, "no password in the errors");
	check(strstr(run->terminal, "password") == NULL, line, "no password at the terminal");
}

/* Puts test_input on standard input, its end after it. */
static void
stdin_give(void)
{
	int pipes[2];

	if (pipe(pipes) != 0)
		_exit(97);
	(void)!write(pipes[1], test_input, strlen(test_input));
	(void)close(pipes[1]);
	if (dup2(pipes[0], 0) < 0)
		_exit(98);
	(void)close(pipes[0]);
}

/* What is left of standard input. */
static void
stdin_rest(void)
{
	char rest[256];
	ssize_t amount;
	size_t used;

	used = 0U;
	for (;;) {
		amount = read(0, rest + used, sizeof(rest) - 1U - used);
		if (amount <= 0)
			break;
		used += (size_t)amount;
	}
	rest[used] = '\0';
	file_write("rest", rest, "w");
}

/*
 * Runs passkey_authenticate in a session of its own, with passkey's scripts,
 * the terminal and the steps (ended by one without a text or a signal).
 */
static void
run_sudo(struct run *run, const char *enrolled, const char *auth, uid_t uid, int terminal, const struct step *steps)
{
	struct termios settings;
	struct pollfd waits;
	const char *name;
	char text[64];
	pid_t child;
	pid_t reaped;
	size_t used;
	ssize_t amount;
	int master;
	int slave;
	int start;
	int since;
	int step;

	memset(run, 0, sizeof(*run));
	run->result = -1;
	file_clear("facts");
	file_clear("request-enrolled");
	file_clear("request-auth-fido2");
	file_clear("request-auth");
	file_clear("script-auth-first");
	file_clear("pids");
	file_clear("grandchild");
	file_clear("calls");
	file_clear("log");
	file_clear("errors");
	file_clear("result");
	file_clear("sudo-pid");
	file_clear("stopped");
	file_clear("cpu");
	file_clear("wiped");
	file_clear("rest");
	file_write("script-enrolled", enrolled, "w");
	file_write("script-auth-fido2", auth, "w");
	file_write("script-auth", test_auth_script, "w");
	if (test_auth_first_script != NULL)
		file_write("script-auth-first", test_auth_first_script, "w");

	master = posix_openpt(O_RDWR | O_NOCTTY);
	if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) {
		fprintf(stderr, "no pseudo terminal\n");
		exit(2);
	}
	name = ptsname(master);
	slave = open(name, O_RDWR | O_NOCTTY);
	if (slave < 0)
		exit(2);
	start = run_now_ms();
	(void)fflush(stdout);
	child = fork();
	if (child == 0) {
		(void)close(master);
		(void)close(slave);
		run_child(uid, terminal, name);
	}

	/* The terminal's output is kept, and each step taken once it may be. */
	used = 0U;
	step = 0;
	since = -1;
	reaped = 0;
	for (;;) {
		waits.fd = master;
		waits.events = POLLIN;
		waits.revents = 0;
		if (poll(&waits, 1U, 20) > 0 && (waits.revents & POLLIN) != 0) {
			amount = read(master, run->terminal + used, sizeof(run->terminal) - 1U - used);
			if (amount > 0)
				used += (size_t)amount;
			run->terminal[used] = '\0';
		}
		if (steps != NULL && (steps[step].type != NULL || steps[step].signal_number != 0) &&
		    (steps[step].after == NULL || strstr(run->terminal, steps[step].after) != NULL)) {
			if (since < 0)
				since = run_now_ms();
			if (run_now_ms() - since >= steps[step].delay_ms) {
				file_read("sudo-pid", text, sizeof(text));
				if (steps[step].signal_number == STEP_HANG_UP) {
					(void)close(master);
					master = -1;
				} else if (steps[step].signal_number != 0 && atol(text) > 0)
					(void)kill((pid_t)atol(text), steps[step].signal_number);
				else if (steps[step].signal_number == 0)
					(void)!write(master, steps[step].type, strlen(steps[step].type));
				step++;
				since = -1;
			}
		}
		reaped = waitpid(child, &run->status, WNOHANG);
		if (reaped == child)
			break;
		if (run_now_ms() - start > RUN_MOST_MS) {
			(void)kill(child, SIGKILL);
			(void)waitpid(child, &run->status, 0);
			break;
		}
	}
	run->milliseconds = run_now_ms() - start;

	/* What the terminal had left to say, and what it was left as. */
	for (;;) {
		waits.fd = master;
		waits.events = POLLIN;
		waits.revents = 0;
		if (poll(&waits, 1U, 50) <= 0 || (waits.revents & POLLIN) == 0)
			break;
		amount = read(master, run->terminal + used, sizeof(run->terminal) - 1U - used);
		if (amount <= 0)
			break;
		used += (size_t)amount;
		run->terminal[used] = '\0';
	}
	if (tcgetattr(slave, &settings) == 0)
		run->echo = (settings.c_lflag & ECHO) != 0;
	(void)close(slave);
	if (master >= 0)
		(void)close(master);

	file_read("cpu", text, sizeof(text));
	run->cpu = -1;
	if (text[0] != '\0')
		run->cpu = atoi(text);
	file_read("wiped", run->wiped, sizeof(run->wiped));
	file_read("stopped", text, sizeof(text));
	run->stopped = text[0] != '\0';
	file_read("result", text, sizeof(text));
	if (text[0] != '\0')
		run->result = atoi(text);
	file_read("errors", run->errors, sizeof(run->errors));
	file_read("log", run->log, sizeof(run->log));
	file_read("calls", run->calls, sizeof(run->calls));
	file_read("facts", run->facts, sizeof(run->facts));
	file_read("request-enrolled", run->enrolled, sizeof(run->enrolled));
	file_read("request-auth-fido2", run->request, sizeof(run->request));
	file_read("request-auth", run->pin_request, sizeof(run->pin_request));
	file_read("rest", run->rest, sizeof(run->rest));
	run_left(run);
}

/* The process of one run: its session, its terminal, sudo's errors in a file. */
static void
run_child(uid_t uid, int terminal, const char *slave)
{
	struct rlimit none;
	char path[4096];
	char text[32];
	pid_t child;
	int descriptor;
	int status;

	(void)signal(SIGINT, SIG_DFL);
	(void)signal(SIGQUIT, SIG_DFL);
	(void)signal(SIGHUP, SIG_DFL);
	(void)signal(SIGTERM, SIG_DFL);
	(void)signal(SIGTSTP, SIG_DFL);
	(void)signal(SIGPIPE, SIG_DFL);
	none.rlim_cur = 0;
	none.rlim_max = 0;
	(void)setrlimit(RLIMIT_CORE, &none);
	if (test_block_hang_up) {
		sigset_t held;

		(void)sigemptyset(&held);
		(void)sigaddset(&held, SIGHUP);
		(void)sigprocmask(SIG_BLOCK, &held, NULL);
	}
	if (setsid() < 0)
		_exit(90);
	descriptor = -1;
	if (terminal != RUN_NO_TERMINAL) {
		/* The first terminal a session leader opens is its controlling one. */
		descriptor = open(slave, O_RDWR);
		if (descriptor < 0)
			_exit(91);
	}
	file_path(path, sizeof(path), "errors");
	if (freopen(path, "w", stderr) == NULL)
		_exit(92);

	/* sudo in a process group of its own, under the session's leader as under a shell; in the background not given the terminal. */
	child = fork();
	if (child == 0) {
		if (setpgid(0, 0) != 0)
			_exit(93);
		if (terminal == RUN_TERMINAL) {
			(void)signal(SIGTTOU, SIG_IGN);
			if (tcsetpgrp(descriptor, getpgrp()) != 0)
				_exit(94);
			(void)signal(SIGTTOU, SIG_DFL);
		}
		(void)snprintf(text, sizeof(text), "%ld\n", (long)getpid());
		file_write("sudo-pid", text, "w");
		run_authenticate(uid);
	}

	/* A stop is noted and undone; the end is passed on as it was. */
	for (;;) {
		if (waitpid(child, &status, WUNTRACED) != child)
			_exit(95);
		if (!WIFSTOPPED(status))
			break;
		file_write("stopped", "stopped\n", "w");
		(void)kill(child, SIGCONT);
	}
	if (WIFSIGNALED(status)) {
		(void)signal(WTERMSIG(status), SIG_DFL);
		(void)raise(WTERMSIG(status));
	}
	_exit(WIFEXITED(status) ? WEXITSTATUS(status) : 96);
}

/* Asks passkey.c, and notes what it returned. */
static void
run_authenticate(uid_t uid)
{
	static const char *const variables[] = { "A=1" };
	static char *arguments[] = { NULL };
	struct passkey_who who;
	struct sudo_record record;
	struct rusage before;
	struct rusage after;
	char text[32];
	long used;
	int result;

	memset(&record, 0, sizeof(record));
	record.caller = "kei";
	record.terminal = "/dev/pts/7";
	record.directory = "/home/kei";
	record.target = "root";
	record.variables = variables;
	record.path = "/bin/true";
	record.arguments = arguments;
	test_sudo_pid = getpid();
	memset(&who, 0, sizeof(who));
	who.name = "kei";
	who.uid = uid;
	who.password = test_password;
	who.from_stdin = test_stdin;
	if (test_stdin)
		stdin_give();
	(void)getrusage(RUSAGE_SELF, &before);
	result = passkey_authenticate(&who, &record);
	(void)getrusage(RUSAGE_SELF, &after);
	if (test_stdin)
		stdin_rest();
	used = (after.ru_utime.tv_sec - before.ru_utime.tv_sec + after.ru_stime.tv_sec - before.ru_stime.tv_sec) * 1000L +
	    (after.ru_utime.tv_usec - before.ru_utime.tv_usec + after.ru_stime.tv_usec - before.ru_stime.tv_usec) / 1000L;
	(void)fflush(stderr);
	(void)snprintf(text, sizeof(text), "%ld\n", used);
	file_write("cpu", text, "w");
	(void)snprintf(text, sizeof(text), "%d\n", result);
	file_write("result", text, "w");
	_exit(0);
}

/* Counts the passkeys, and their children, still there after a little while. */
static void
run_left(struct run *run)
{
	char pids[512];
	char more[64];
	char *word;
	int tries;
	int alive;

	file_read("pids", pids, sizeof(pids));
	file_read("grandchild", more, sizeof(more));
	(void)snprintf(pids + strlen(pids), sizeof(pids) - strlen(pids), "%s", more);
	for (word = strtok(pids, "\n"); word != NULL; word = strtok(NULL, "\n")) {
		alive = 1;
		for (tries = 0; tries < 100 && alive; tries++) {
			alive = kill((pid_t)atol(word), 0) == 0;
			if (alive)
				(void)poll(NULL, 0, 10);
		}
		if (alive) {
			run->left++;
			(void)kill((pid_t)atol(word), SIGKILL);
		}
	}
}

static int
run_now_ms(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int)((uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U);
}

static void
file_path(char *path, size_t size, const char *name)
{
	(void)snprintf(path, size, "%s/%s", work, name);
}

static void
file_write(const char *name, const char *text, const char *mode)
{
	char path[4096];
	FILE *file;

	file_path(path, sizeof(path), name);
	file = fopen(path, mode);
	if (file == NULL || fputs(text, file) < 0 || fclose(file) != 0) {
		fprintf(stderr, "cannot write %s\n", path);
		exit(2);
	}
}

static void
file_read(const char *name, char *text, size_t size)
{
	char path[4096];
	FILE *file;
	size_t length;

	text[0] = '\0';
	file_path(path, sizeof(path), name);
	file = fopen(path, "r");
	if (file == NULL)
		return;
	length = fread(text, 1U, size - 1U, file);
	text[length] = '\0';
	(void)fclose(file);
}

/* Empties a file of the run before. */
static void
file_clear(const char *name)
{
	file_write(name, "", "w");
}

static int
count_of(const char *text, const char *part)
{
	int count;

	for (count = 0; (text = strstr(text, part)) != NULL; count++)
		text += strlen(part);
	return count;
}

/* passkey.c's fork: the chosen one fails, a signal waiting when the test says so. */
pid_t
test_fork(void)
{
	if (test_fork_fails != 0 && ++test_forks == test_fork_fails) {
		if (test_fork_signal)
			(void)raise(SIGTERM);
		errno = EAGAIN;
		return -1;
	}
	return fork();
}

/* passkey.c's waitpid: each child's first calls are interrupted when the test says so. */
pid_t
test_waitpid(pid_t child, int *status, int options)
{
	static pid_t last;
	static int said;

	request_look();
	if (test_interrupted_waits != 0) {
		if (child != last) {
			last = child;
			said = 0;
		}
		if (said < test_interrupted_waits) {
			said++;
			errno = EINTR;
			return -1;
		}
	}
	return waitpid(child, status, options);
}

/* passkey.c's sigaction: SIGTERM comes as the chosen run starts to put the signals back. */
int
test_sigaction(int number, const struct sigaction *action, struct sigaction *old)
{
	if (test_signal_release != 0 && getpid() == test_sudo_pid && number == SIGINT && action != NULL && old == NULL) {
		if (++test_releases == test_signal_release)
			(void)raise(SIGTERM);
	}
	return sigaction(number, action, old);
}

/* passkey.c's write: a request with a secret is remembered where it lies. */
ssize_t
test_write(int descriptor, const void *bytes, size_t count)
{
	if (test_request == NULL && count > 11U && memcmp(bytes, "auth-fido2\n", 11U) == 0) {
		test_request = bytes;
		test_request_length = count;
		file_write("wiped", "seen\n", "a");
	}
	if (count > 5U && memcmp(bytes, "auth\n", 5U) == 0) {
		test_pin_request = bytes;
		test_pin_request_length = count;
		file_write("wiped", "seen\n", "a");
	}
	return write(descriptor, bytes, count);
}

/* passkey.c's close, the last one right after the key's run returns. */
int
test_close(int descriptor)
{
	request_look();
	return close(descriptor);
}

/*
 * Notes a request still in its buffer.  The key's (passkey.c keeps it while it
 * runs) is looked at from then on; the account's PIN's, whose buffer ends with
 * its try, only at the first close after it is written, which is passkey_run's
 * own while the buffer lives.
 */
static void
request_look(void)
{
	if (test_pin_request != NULL) {
		request_check(test_pin_request, test_pin_request_length);
		test_pin_request = NULL;
	}
	if (test_request != NULL)
		request_check(test_request, test_request_length);
}

/* Writes "dirty" when a request is not wiped. */
static void
request_check(const unsigned char *request, size_t length)
{
	size_t index;

	for (index = 0U; index < length; index++) {
		if (request[index] != 0U) {
			file_write("wiped", "dirty\n", "a");
			return;
		}
	}
}

/* The child's change to root, noted: the test runs without root. */
int
test_setgroups(size_t count, const gid_t *groups)
{
	char text[64];

	(void)groups;
	(void)snprintf(text, sizeof(text), "setgroups %zu\n", count);
	file_write("calls", text, "a");
	return 0;
}

int
test_setgid(gid_t gid)
{
	char text[64];

	(void)snprintf(text, sizeof(text), "setgid %u\n", (unsigned)gid);
	file_write("calls", text, "a");
	return 0;
}

int
test_setuid(uid_t uid)
{
	char text[64];

	(void)snprintf(text, sizeof(text), "setuid %u\n", (unsigned)uid);
	file_write("calls", text, "a");
	return 0;
}

/* The system log: a file the test reads. */
void
test_syslog(int priority, const char *format, ...)
{
	va_list list;
	char line[2048];

	(void)priority;
	va_start(list, format);
	(void)vsnprintf(line, sizeof(line) - 1U, format, list);
	va_end(list);
	(void)strcat(line, "\n");
	file_write("log", line, "a");
}

void
test_openlog(const char *name, int option, int facility)
{
	(void)name;
	(void)option;
	(void)facility;
}

void
test_closelog(void)
{
}
