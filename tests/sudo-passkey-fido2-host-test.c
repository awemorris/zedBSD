/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of passkey-fido2 as sudo --passkey uses it: the device helper
 * (helper.c, with tap.c) logging in and unlocking with stand-in keys and
 * readers on a clock of its own, and main.c's reading of the request into the
 * helper's job.  A reader's slot holds a card at the times the test says; the
 * stand-ins note each card powered and let go.  The expected answers are
 * worked out from the rules: sudo's request takes only a card put on a reader
 * after it was empty for 800 ms; the login and the unlock take one lying
 * there.
 *
 *   sudo-passkey-fido2-host-test WORKDIR [dump]
 *
 * "dump" prints what each login and unlock did, to compare two builds of
 * helper.c.  Built by tests/sudo-passkey-host-test.sh.
 */

#include "userland/base/passkey-fido2/fido2.h"

#include "userland/base/libpasskey/crypto.h"
#include "userland/base/libpasskey/verify.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <shadow.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) check((condition) != 0, __LINE__, #condition)
#define CHECK_TEXT(actual, expected) check_text((actual), (expected), __LINE__)

/* For ever, in the clock of the stand-ins. */
#define ALWAYS		1000000000UL

/* What a slot's card is. */
#define CARD_NOT_KEY	0
#define CARD_OWN	1
#define CARD_OTHER	2

/* One slot of a reader: when a card is on it, when it fails to say and when the reader goes. */
struct slot_script {
	int kind;
	unsigned long from[3];
	unsigned long to[3];
	unsigned long error_from;
	unsigned long error_to;
	unsigned long gone;
};

/* The keys and readers of one run. */
struct world {
	unsigned usb;
	int usb_own;
	unsigned slots;
	struct slot_script slot[3];
	unsigned long terminate;	/* when SIGTERM comes, 0 never */
};

int fido2_main(void);

static int checks;
static int failures;
static const char *work;
static int dump;

static const struct world *world;
static unsigned long now_ms;
static int terminated;
static int delivered[3];
static int events_pipe = -1;

static void check(int good, int line, const char *text);
static void check_text(const char *actual, const char *expected, int line);
static void test_sudo_card(void);
static void test_login_card(void);
static void test_probe_verify(void);
static void test_job(void);
static void run_helper(const struct world *given, int fresh_card, int presence, char *answer, size_t answer_size,
    char *events, size_t events_size);
static void login_case(const char *name, const struct world *given, int presence, const char *expected_answer,
    const char *expected_events);
static void run_main(const char *options, const char *request, char *answer, size_t answer_size, char *job, size_t job_size);
static void read_all(int descriptor, char *text, size_t size);
static void note(const char *what, unsigned slot);
static int slot_present(unsigned slot, unsigned long at);

int test_poll(struct pollfd *waits, nfds_t count, int timeout);
int test_clock_gettime(clockid_t clock, struct timespec *time);
int test_chroot(const char *path);
int test_chdir(const char *path);
int test_setgroups(size_t count, const gid_t *groups);
int test_setgid(gid_t gid);
int test_setuid(uid_t uid);
uid_t test_getuid(void);
int test_getpwnam_r(const char *name, struct passwd *account, char *buffer, size_t size, struct passwd **found);
int test_getspnam_r(const char *name, struct spwd *shadow, char *buffer, size_t size, struct spwd **found);
int test_stat(const char *path, struct stat *status);

/* The password field of the stand-in account's shadow line: a hash, unless a test says otherwise. */
static char test_shadow_field[16] = "$6$x$y";

int
main(int argc, char **argv)
{
	if (argc != 2 && argc != 3) {
		fprintf(stderr, "usage: sudo-passkey-fido2-host-test WORKDIR [dump]\n");
		return 2;
	}
	work = argv[1];
	dump = argc == 3;
	test_login_card();
	if (!dump) {
		test_sudo_card();
		test_probe_verify();
		test_job();
	}
	printf("sudo-passkey-fido2-host-test: %d checks, %d failures\n", checks, failures);
	if (failures != 0) {
		printf("sudo-passkey-fido2-host-test: FAIL\n");
		return 1;
	}
	printf("sudo-passkey-fido2-host-test: PASS\n");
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

/* sudo's request: only a card put on a reader now. */
static void
test_sudo_card(void)
{
	char answer[512];
	char events[512];
	/* A card lying on the reader, never moved. */
	static const struct world lying = { 0, 0, 1, { { CARD_OWN, { 0 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	/* Lifted at 1 s and put back at 2 s. */
	static const struct world again = { 0, 0, 1, { { CARD_OWN, { 0, 2000 }, { 1000, ALWAYS }, 0, 0, 0 } }, 0 };
	/* The account's USB key, and a card on the reader. */
	static const struct world usb = { 1, 1, 1, { { CARD_OWN, { 0 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	/* Another's USB key, and the card held to the reader later. */
	static const struct world usb_other = { 1, 0, 1, { { CARD_OWN, { 1500 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	static const struct world nothing = { 0, 0, 0, { { 0, { 0 }, { 0 }, 0, 0, 0 } }, 0 };
	/* Another's card first, then the account's on the second slot. */
	static const struct world two = { 0, 0, 2,
	    { { CARD_OTHER, { 1000 }, { 3000 }, 0, 0, 0 }, { CARD_OWN, { 4000 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	static const struct world gone = { 0, 0, 1, { { CARD_OWN, { 0 }, { ALWAYS }, 0, 0, 500 } }, 0 };
	static const struct world ended = { 0, 0, 1, { { CARD_OWN, { 0 }, { 0 }, 0, 0, 0 } }, 3000 };
	/* The reader misses the card for 500 ms. */
	static const struct world missed = { 0, 0, 1, { { CARD_OWN, { 0, 5500 }, { 5000, ALWAYS }, 0, 0, 0 } }, 0 };
	/* The reader fails to say for a second: not "empty". */
	static const struct world failing = { 0, 0, 1, { { CARD_OWN, { 0 }, { ALWAYS }, 3000, 4000, 0 } }, 0 };
	/* Held before the reader was seen empty for 800 ms. */
	static const struct world early = { 0, 0, 1, { { CARD_OWN, { 500 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	/* A SAM slot that always says a card, and the account's card later on the other. */
	static const struct world sam = { 0, 0, 2,
	    { { CARD_NOT_KEY, { 0 }, { ALWAYS }, 0, 0, 0 }, { CARD_OWN, { 2000 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	/* A card that is no key, held once. */
	static const struct world not_key = { 0, 0, 1, { { CARD_NOT_KEY, { 2000 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	/* Put on an empty reader. */
	static const struct world put = { 0, 0, 1, { { CARD_OWN, { 3000 }, { ALWAYS }, 0, 0, 0 } }, 0 };

	run_helper(&lying, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nfail timeout\n");
	CHECK_TEXT(events, "");
	run_helper(&again, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nassertion 01 02 03\n");
	CHECK_TEXT(events, "select 0@2000 ");
	run_helper(&put, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nassertion 01 02 03\n");
	CHECK_TEXT(events, "select 0@3000 ");
	run_helper(&usb, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nassertion 01 02 03\n");
	CHECK_TEXT(events, "");
	run_helper(&usb_other, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nassertion 01 02 03\n");
	CHECK(strstr(events, "select 0@") != NULL);
	run_helper(&nothing, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "fail no-key\n");
	run_helper(&two, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nassertion 01 02 03\n");
	/* The look after the card came, at most a step (100 ms) later. */
	CHECK(strncmp(events, "select 0@1000 off 0@1150 select 1@40", 36) == 0 || strcmp(events, "select 0@1000 off 0@1150 select 1@4100 ") == 0);
	run_helper(&gone, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nfail no-key\n");
	run_helper(&ended, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nfail canceled\n");
	run_helper(&missed, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nfail timeout\n");
	CHECK_TEXT(events, "");
	run_helper(&failing, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nfail timeout\n");
	CHECK_TEXT(events, "");
	run_helper(&early, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nfail timeout\n");
	CHECK_TEXT(events, "");
	run_helper(&sam, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nassertion 01 02 03\n");
	CHECK_TEXT(events, "select 1@2000 ");
	run_helper(&not_key, 1, 1, answer, sizeof(answer), events, sizeof(events));
	CHECK_TEXT(answer, "touch\nfail timeout\n");
	CHECK_TEXT(events, "select 0@2000 ");
}

/* The login and the unlock: as before sudo's request, a card lying there is taken. */
static void
test_login_card(void)
{
	static const struct world lying = { 0, 0, 1, { { CARD_OWN, { 0 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	static const struct world later = { 0, 0, 1, { { CARD_OWN, { 2000 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	static const struct world other = { 0, 0, 1, { { CARD_OTHER, { 0 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	static const struct world nothing = { 0, 0, 0, { { 0, { 0 }, { 0 }, 0, 0, 0 } }, 0 };
	static const struct world empty = { 0, 0, 1, { { CARD_OWN, { 0 }, { 0 }, 0, 0, 0 } }, 0 };
	static const struct world usb_other = { 1, 0, 1, { { CARD_OWN, { 1000 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	static const struct world usb = { 1, 1, 1, { { CARD_OWN, { 0 }, { ALWAYS }, 0, 0, 0 } }, 0 };
	static const struct world ended = { 0, 0, 1, { { CARD_OWN, { 0 }, { 0 }, 0, 0, 0 } }, 3000 };

	login_case("lying", &lying, 1, "touch\nassertion 01 02 03\n", "select 0@0 ");
	login_case("later", &later, 1, "touch\nassertion 01 02 03\n", "select 0@2000 ");
	login_case("unlock-lying", &lying, 0, "assertion 01 02 03\n", "select 0@0 ");
	login_case("other", &other, 1, "fail no-key\n", "select 0@0 off 0@150 ");
	login_case("nothing", &nothing, 1, "fail no-key\n", "");
	login_case("empty", &empty, 1, "touch\nfail timeout\n", "");
	login_case("usb-other", &usb_other, 1, "fail no-key\n", "");
	login_case("usb", &usb, 1, "touch\nassertion 01 02 03\n", "");
	/* The login's wait ended by sessiond says timeout, as it did. */
	login_case("ended", &ended, 1, "touch\nfail timeout\n", "");
}

/* One login or unlock: printed for a comparison, checked otherwise. */
static void
login_case(const char *name, const struct world *given, int presence, const char *expected_answer, const char *expected_events)
{
	char answer[512];
	char events[512];

	run_helper(given, 0, presence, answer, sizeof(answer), events, sizeof(events));
	if (dump) {
		printf("%s: answer=%s events=%s\n", name, answer, events);
		return;
	}
	CHECK_TEXT(answer, expected_answer);
	CHECK_TEXT(events, expected_events);
}

/* Runs the helper on the world's keys, keeping what it answered and powered. */
static void
run_helper(const struct world *given, int fresh_card, int presence, char *answer, size_t answer_size, char *events,
    size_t events_size)
{
	static struct fido2_devices devices;
	static struct fido2_job job;
	static uint8_t credential[1] = { 9 };
	int answer_pipe[2];
	int event_pipe[2];
	unsigned index;
	pid_t child;
	int status;

	memset(&devices, 0, sizeof(devices));
	memset(&job, 0, sizeof(job));
	job.kind = FIDO2_JOB_ASSERT;
	job.presence = presence;
	job.fresh_card = fresh_card;
	job.ids[0] = credential;
	job.id_sizes[0] = sizeof(credential);
	job.id_count = 1;
	devices.count = given->usb;
	for (index = 0; index < given->usb; index++)
		devices.handles[index].descriptor = 50 + (int)index;
	devices.card_count = given->slots;
	for (index = 0; index < given->slots; index++)
		devices.cards[index].descriptor = 100 + (int)index;
	if (pipe(answer_pipe) != 0 || pipe(event_pipe) != 0)
		exit(2);
	(void)fflush(stdout);
	child = fork();
	if (child == 0) {
		(void)close(answer_pipe[0]);
		(void)close(event_pipe[0]);
		world = given;
		now_ms = 0;
		terminated = 0;
		memset(delivered, 0, sizeof(delivered));
		events_pipe = event_pipe[1];
		fido2_helper(&devices, &job, -1, answer_pipe[1], 79, 79);
		_exit(99);
	}
	(void)close(answer_pipe[1]);
	(void)close(event_pipe[1]);
	read_all(answer_pipe[0], answer, answer_size);
	read_all(event_pipe[0], events, events_size);
	(void)waitpid(child, &status, 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* Verifies that the helper sends the PIN only to a key whose silent probe the parent accepted. */
static void
test_probe_verify(void)
{
	static const struct world two_usb = { 2, 1, 0, { { 0, { 0 }, { 0 }, 0, 0, 0 } }, 0 };
	static struct fido2_devices devices;
	static struct fido2_job job;
	static uint8_t credential[1] = { 9 };
	int answer_pipe[2];
	int reply_pipe[2];
	int event_pipe[2];
	char line[256];
	char events[256];
	FILE *reader;
	pid_t child;
	int status;
	int accept_second;

	/* Case 1: first USB key rejected, second accepted; Case 2: both rejected. */
	for (accept_second = 1; accept_second >= 0; accept_second--) {
		memset(&devices, 0, sizeof(devices));
		memset(&job, 0, sizeof(job));
		job.kind = FIDO2_JOB_ASSERT;
		job.presence = 1;
		(void)snprintf(job.pin, sizeof(job.pin), "1234");
		job.ids[0] = credential;
		job.id_sizes[0] = sizeof(credential);
		job.id_count = 1;
		devices.count = 2;
		devices.handles[0].descriptor = 50;
		devices.handles[1].descriptor = 51;
		if (pipe(answer_pipe) != 0 || pipe(reply_pipe) != 0 || pipe(event_pipe) != 0)
			exit(2);
		(void)fflush(stdout);
		child = fork();
		if (child == 0) {
			(void)close(answer_pipe[0]);
			(void)close(reply_pipe[1]);
			(void)close(event_pipe[0]);
			world = &two_usb;
			now_ms = 0;
			terminated = 0;
			memset(delivered, 0, sizeof(delivered));
			events_pipe = event_pipe[1];
			fido2_helper(&devices, &job, reply_pipe[0], answer_pipe[1], 79, 79);
			_exit(99);
		}
		(void)close(answer_pipe[1]);
		(void)close(reply_pipe[0]);
		(void)close(event_pipe[1]);
		reader = fdopen(answer_pipe[0], "r");
		if (reader == NULL)
			exit(2);

		/* Reject the first key's silent probe, then accept or reject the second. */
		CHECK(fgets(line, sizeof(line), reader) != NULL);
		CHECK_TEXT(line, "probe 01 02 03\n");
		CHECK(write(reply_pipe[1], "no\n", 3) == 3);
		CHECK(fgets(line, sizeof(line), reader) != NULL);
		CHECK_TEXT(line, "probe 01 02 04\n");
		if (accept_second) {
			CHECK(write(reply_pipe[1], "ok\n", 3) == 3);
			CHECK(fgets(line, sizeof(line), reader) != NULL);
			CHECK_TEXT(line, "touch\n");
			CHECK(fgets(line, sizeof(line), reader) != NULL);
			CHECK_TEXT(line, "assertion 01 02 04\n");
		} else {
			CHECK(write(reply_pipe[1], "no\n", 3) == 3);
			CHECK(fgets(line, sizeof(line), reader) != NULL);
			CHECK_TEXT(line, "fail no-key\n");
		}
		(void)fclose(reader);
		(void)close(reply_pipe[1]);
		read_all(event_pipe[0], events, sizeof(events));
		(void)waitpid(child, &status, 0);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
		CHECK(strstr(events, "pin 0@") == NULL);
		if (accept_second)
			CHECK(strstr(events, "pin 1@") != NULL);
		else
			CHECK(strstr(events, "pin ") == NULL);
	}
}

/* The request's words and what they ask of the helper. */
static void
test_job(void)
{
	char answer[256];
	char job[256];
	const char *both = "kei:1000:options:methods=password,fido2:key-pin=0:key-touch=0\n";
	const char *pin = "";

	run_main(both, "auth-fido2\nkei\nlogin\n\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(job, "fresh=0 presence=1 pin=");
	CHECK_TEXT(answer, "fail no-key\n");
	run_main(both, "auth-fido2\nkei\nunlock\n\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(job, "fresh=0 presence=0 pin=");
	run_main(both, "auth-fido2\nkei\nsudo\n\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(job, "fresh=1 presence=1 pin=");
	run_main(pin, "auth-fido2\nkei\nsudo\n1234\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(job, "fresh=1 presence=1 pin=1234");
	run_main(pin, "auth-fido2\nkei\nsudo\n\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(job, "");
	CHECK_TEXT(answer, "fail bad-request\n");
	run_main(pin, "auth\nkei\nfido2\n1234\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(job, "fresh=0 presence=1 pin=1234");
	run_main(both, "auth-fido2\nkei\nsu\n\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(answer, "fail bad-request\n");
	CHECK_TEXT(job, "");
	run_main(both, "auth-fido2\nkei\nsudox\n\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(answer, "fail bad-request\n");
	run_main(both, "auth-fido2\nkei\nSUDO\n\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(answer, "fail bad-request\n");
	CHECK_TEXT(job, "");

	/* An account without a password uses its key; a field that only starts like that one does not. */
	(void)strcpy(test_shadow_field, "*passkey");
	run_main(both, "auth-fido2\nkei\nlogin\n\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(job, "fresh=0 presence=1 pin=");
	CHECK_TEXT(answer, "fail no-key\n");
	(void)strcpy(test_shadow_field, "*passkeyx");
	run_main(both, "auth-fido2\nkei\nlogin\n\n", answer, sizeof(answer), job, sizeof(job));
	CHECK_TEXT(answer, "fail locked-account\n");
	CHECK_TEXT(job, "");
	(void)strcpy(test_shadow_field, "$6$x$y");
}

/* Runs passkey-fido2 with a request and the account's options, keeping its answer and the job it made. */
static void
run_main(const char *options, const char *request, char *answer, size_t answer_size, char *job, size_t job_size)
{
	char path[4096];
	FILE *file;
	pid_t child;
	int descriptor;
	int status;

	(void)snprintf(path, sizeof(path), "%s/passkey", work);
	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	fprintf(file, "kei:1000:fido2:AQI:pQECAyYgASFYIA:3:zedbsd.login:Key:2026-10-06\n%s", options);
	(void)fclose(file);
	(void)snprintf(path, sizeof(path), "%s/job", work);
	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	(void)fclose(file);
	(void)snprintf(path, sizeof(path), "%s/request", work);
	file = fopen(path, "w");
	if (file == NULL || fputs(request, file) < 0 || fclose(file) != 0)
		exit(2);
	(void)fflush(stdout);
	child = fork();
	if (child == 0) {
		descriptor = open(path, O_RDONLY);
		(void)dup2(descriptor, 0);
		(void)snprintf(path, sizeof(path), "%s/answer", work);
		descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		(void)dup2(descriptor, 1);
		status = fido2_main();
		(void)fflush(stdout);
		_exit(status);
	}
	(void)waitpid(child, &status, 0);
	(void)snprintf(path, sizeof(path), "%s/answer", work);
	descriptor = open(path, O_RDONLY);
	read_all(descriptor, answer, answer_size);
	(void)snprintf(path, sizeof(path), "%s/job", work);
	descriptor = open(path, O_RDONLY);
	read_all(descriptor, job, job_size);
}

/* Reads a descriptor to its end, and closes it. */
static void
read_all(int descriptor, char *text, size_t size)
{
	size_t used;
	ssize_t amount;

	used = 0;
	while (used + 1 < size) {
		amount = read(descriptor, text + used, size - 1 - used);
		if (amount <= 0)
			break;
		used += (size_t)amount;
	}
	text[used] = '\0';
	(void)close(descriptor);
}

/* Notes a card powered or let go, with the time. */
static void
note(const char *what, unsigned slot)
{
	char line[64];

	(void)snprintf(line, sizeof(line), "%s %u@%lu ", what, slot, now_ms);
	(void)!write(events_pipe, line, strlen(line));
}

/* Whether a card is on a slot at a time. */
static int
slot_present(unsigned slot, unsigned long at)
{
	const struct slot_script *script;
	unsigned index;

	script = &world->slot[slot];
	for (index = 0; index < 3; index++) {
		if (at >= script->from[index] && at < script->to[index])
			return 1;
	}
	return 0;
}

/* The clock and the waits: time passes only as the helper waits or talks to a card. */
int
test_clock_gettime(clockid_t clock, struct timespec *time)
{
	(void)clock;
	time->tv_sec = (time_t)(now_ms / 1000);
	time->tv_nsec = (long)(now_ms % 1000) * 1000000L;
	return 0;
}

int
test_poll(struct pollfd *waits, nfds_t count, int timeout)
{
	unsigned long until;
	unsigned long best;
	unsigned slot;
	unsigned index;
	nfds_t at;
	nfds_t found;

	until = now_ms + (unsigned long)timeout;
	best = ALWAYS;
	found = count;
	for (at = 0; at < count; at++) {
		slot = (unsigned)(waits[at].fd - 100);
		index = (unsigned)delivered[slot];
		if (index < 3 && world->slot[slot].to[index] > world->slot[slot].from[index] && world->slot[slot].from[index] < best) {
			best = world->slot[slot].from[index];
			found = at;
		}
	}
	if (world->terminate != 0 && !terminated && world->terminate <= until && world->terminate < best) {
		now_ms = world->terminate;
		terminated = 1;
		(void)raise(SIGTERM);
		errno = EINTR;
		return -1;
	}
	if (found < count && best <= until) {
		if (best > now_ms)
			now_ms = best;
		waits[found].revents = POLLIN;
		return 1;
	}
	now_ms = until;
	return 0;
}

/* The sandbox: noted as done, the test runs without root. */
int
test_chroot(const char *path)
{
	(void)path;
	return 0;
}

int
test_chdir(const char *path)
{
	(void)path;
	return 0;
}

int
test_setgroups(size_t count, const gid_t *groups)
{
	(void)count;
	(void)groups;
	return 0;
}

int
test_setgid(gid_t gid)
{
	(void)gid;
	return 0;
}

int
test_setuid(uid_t uid)
{
	(void)uid;
	return 0;
}

/* main.c runs as root, and knows kei and the helper's account. */
uid_t
test_getuid(void)
{
	return 0;
}

int
test_getpwnam_r(const char *name, struct passwd *account, char *buffer, size_t size, struct passwd **found)
{
	(void)buffer;
	(void)size;
	memset(account, 0, sizeof(*account));
	*found = NULL;
	if (strcmp(name, "kei") == 0) {
		account->pw_uid = 1000;
		account->pw_gid = 1000;
	} else if (strcmp(name, "_passkey") == 0) {
		account->pw_uid = 79;
		account->pw_gid = 79;
	} else {
		return 0;
	}
	*found = account;
	return 0;
}

int
test_getspnam_r(const char *name, struct spwd *shadow, char *buffer, size_t size, struct spwd **found)
{
	(void)name;
	(void)buffer;
	(void)size;
	memset(shadow, 0, sizeof(*shadow));
	shadow->sp_pwdp = test_shadow_field;
	shadow->sp_expire = -1;
	shadow->sp_max = -1;
	shadow->sp_inact = -1;
	*found = shadow;
	return 0;
}

/* /etc/passkey (the test's file) as root's and private. */
int
test_stat(const char *path, struct stat *status)
{
	int result;

	result = stat(path, status);
	status->st_uid = 0;
	status->st_mode &= ~(mode_t)077;
	return result;
}

/* The keys of the helper: each known by what its transport points at. */
void
pk_os_posix_io(struct pk_os_hid *handle, struct pk_hid_io *io)
{
	memset(io, 0, sizeof(*io));
	io->context = handle;
}

int
pk_hid_open(struct pk_hid *hid, const struct pk_hid_io *io, unsigned timeout_ms)
{
	(void)timeout_ms;
	hid->io = *io;
	return 0;
}

int
pk_hid_transport(struct pk_transport *transport, struct pk_hid *hid)
{
	memset(transport, 0, sizeof(*transport));
	transport->context = hid->io.context;
	return 0;
}

int
pk_hid_cancel(struct pk_hid *hid)
{
	(void)hid;
	return 0;
}

int
pk_os_card_select(struct pk_os_card *card, struct pk_nfc *nfc, struct pk_transport *transport, unsigned timeout_ms)
{
	unsigned slot;

	(void)nfc;
	(void)timeout_ms;
	slot = (unsigned)(card->descriptor - 100);
	note("select", slot);
	now_ms += 50;
	if (!slot_present(slot, now_ms) || world->slot[slot].kind == CARD_NOT_KEY)
		return EIO;
	memset(transport, 0, sizeof(*transport));
	transport->context = card;
	return 0;
}

void
pk_os_card_power_off(struct pk_os_card *card)
{
	note("off", (unsigned)(card->descriptor - 100));
}

int
pk_os_card_present(struct pk_os_card *card, int *present)
{
	const struct slot_script *script;
	unsigned slot;

	slot = (unsigned)(card->descriptor - 100);
	script = &world->slot[slot];
	if (script->gone != 0 && now_ms >= script->gone)
		return ENODEV;
	if (now_ms >= script->error_from && now_ms < script->error_to)
		return EIO;
	*present = slot_present(slot, now_ms);
	return 0;
}

int
pk_os_card_event(struct pk_os_card *card, int *inserted)
{
	const struct slot_script *script;
	unsigned slot;
	unsigned index;

	slot = (unsigned)(card->descriptor - 100);
	script = &world->slot[slot];
	index = (unsigned)delivered[slot];
	if (index >= 3 || script->to[index] <= script->from[index] || script->from[index] > now_ms)
		return EAGAIN;
	delivered[slot]++;
	*inserted = 1;
	return 0;
}

void
pk_device_init(struct pk_device *device, const struct pk_transport *transport, unsigned timeout_ms)
{
	memset(device, 0, sizeof(*device));
	device->transport = *transport;
	device->timeout_ms = timeout_ms;
}

int
pk_ctap2_get_info(struct pk_device *device, struct pk_info *info)
{
	(void)device;
	memset(info, 0, sizeof(*info));
	info->options = PK_OPTION_CLIENT_PIN_SET;
	info->pin_protocols = 1;
	return 0;
}

int
pk_ctap2_get_assertion(struct pk_device *device, const struct pk_assertion_request *request, struct pk_assertion_reply *reply)
{
	struct pk_os_hid *handle;
	struct pk_os_card *card;
	int own;

	now_ms += 100;
	handle = device->transport.context;
	card = device->transport.context;
	if (card->descriptor >= 100)
		own = world->slot[card->descriptor - 100].kind == CARD_OWN;
	else
		own = handle->descriptor >= 50 && world->usb_own;
	if (!own) {
		device->last_status = PK_CTAP2_NO_CREDENTIALS;
		return EPROTO;
	}
	if (request->presence && device->keepalive != NULL)
		device->keepalive(device->keepalive_context, PK_HID_KEEPALIVE_UP_NEEDED);
	memset(reply, 0, sizeof(*reply));
	reply->credential_id[0] = 1;
	reply->credential_id_size = 1;
	reply->auth_data[0] = 2;
	reply->auth_data_size = 1;
	reply->signature[0] = 3;
	if (card->descriptor < 100 && handle->descriptor > 50)
		reply->signature[0] = (uint8_t)(3 + (handle->descriptor - 50));
	reply->signature_size = 1;
	return 0;
}

unsigned
pk_ctap2_choose_protocol(const struct pk_info *info)
{
	(void)info;
	return 1;
}

void
pk_crypto_wipe(void *buffer, size_t size)
{
	memset(buffer, 0, size);
}

/* main.c's side: the keys are there, and the helper's job is noted instead of run. */
volatile sig_atomic_t fido2_ended;

void
fido2_catch_end(void)
{
}

int
fido2_devices_open(struct fido2_devices *devices)
{
	memset(devices, 0, sizeof(*devices));
	devices->count = 1;
	return 0;
}

void
fido2_devices_close(struct fido2_devices *devices)
{
	(void)devices;
}

int
fido2_run_helper(struct fido2_devices *devices, const struct fido2_job *job, uid_t uid, gid_t gid,
    struct fido2_message *message)
{
	char path[4096];
	FILE *file;

	(void)devices;
	(void)uid;
	(void)gid;
	(void)snprintf(path, sizeof(path), "%s/job", work);
	file = fopen(path, "w");
	if (file == NULL)
		exit(2);
	fprintf(file, "fresh=%d presence=%d pin=%s", job->fresh_card, job->presence, job->pin);
	(void)fclose(file);
	memset(message, 0, sizeof(*message));
	message->kind = FIDO2_MESSAGE_FAIL;
	(void)snprintf(message->reason, sizeof(message->reason), "no-key");
	return 0;
}

int
pk_crypto_random(uint8_t *bytes, size_t size)
{
	memset(bytes, 0x5a, size);
	return 0;
}

int
pk_crypto_sha256(const struct pk_crypto_part *parts, size_t count, uint8_t *hash)
{
	(void)parts;
	(void)count;
	memset(hash, 0, 32);
	return 0;
}

/* The key's other operations, which these runs never reach. */
int
pk_ctap2_pin_retries(struct pk_device *device, unsigned protocol, unsigned *retries)
{
	(void)device;
	(void)protocol;
	*retries = 8;
	return 0;
}

int
pk_ctap2_set_pin(struct pk_device *device, unsigned protocol, const char *pin)
{
	(void)device;
	(void)protocol;
	(void)pin;
	return EIO;
}

int
pk_ctap2_change_pin(struct pk_device *device, unsigned protocol, const char *current, const char *pin)
{
	(void)device;
	(void)protocol;
	(void)current;
	(void)pin;
	return EIO;
}

int
pk_ctap2_pin_token(struct pk_device *device, const struct pk_info *info, unsigned protocol, const char *pin,
    unsigned permissions, const char *rp_id, uint8_t *token, size_t *token_size)
{
	struct pk_os_hid *handle;

	handle = device->transport.context;
	if (handle != NULL && handle->descriptor >= 50 && handle->descriptor < 100)
		note("pin", (unsigned)(handle->descriptor - 50));
	(void)info;
	(void)protocol;
	(void)pin;
	(void)permissions;
	(void)rp_id;
	memset(token, 0, *token_size);
	return 0;
}

int
pk_ctap2_make_credential(struct pk_device *device, const struct pk_make_request *request, struct pk_made_credential *credential)
{
	(void)device;
	(void)request;
	(void)credential;
	return EIO;
}

int
pk_ctap2_reset(struct pk_device *device)
{
	(void)device;
	return EIO;
}

int
pk_ctap2_read_made(const char *rp_id, const uint8_t *data, size_t size, struct pk_made_credential *credential)
{
	(void)rp_id;
	(void)data;
	(void)size;
	(void)credential;
	return EIO;
}

int
pk_verify_assertion(const struct pk_expectation *expectation, const struct pk_assertion *assertion, size_t *matched,
    uint32_t *sign_count)
{
	(void)expectation;
	(void)assertion;
	(void)matched;
	(void)sign_count;
	return EIO;
}

int
pk_os_list(struct pk_os_device *devices, size_t capacity, size_t *count)
{
	(void)devices;
	(void)capacity;
	*count = 0;
	return 0;
}

int
pk_os_list_slots(struct pk_os_device *devices, size_t capacity, size_t *count)
{
	(void)devices;
	(void)capacity;
	*count = 0;
	return 0;
}

int
pk_os_card_attach(struct pk_os_card *card, const char *path)
{
	(void)card;
	(void)path;
	return EIO;
}

void
pk_os_card_close(struct pk_os_card *card)
{
	(void)card;
}
