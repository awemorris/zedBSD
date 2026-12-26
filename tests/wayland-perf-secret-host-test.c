/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that the timing report and the exit line tell nothing of a
 * secret's typing: the real main.c (the report, the slow pass's line and the
 * exit line), the timers
 * (threads.c), the clock (wire.c) and the predicates (input-secret.c), with
 * the rest of the compositor faked.  While a secret is typed, and in the
 * window it ends in, not one byte is written; the lines after it are the same whether few or
 * many passes were made under the secret, and count none of them.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-perf-secret-host-test.c \
 *    userland/desktop/wayland/threads.c userland/desktop/wayland/wire.c \
 *    userland/desktop/wayland/memory-short.c \
 *    userland/desktop/wayland/input-secret.c \
 *    userland/desktop/wayland/secret-log.c -o <out> -pthread && <out>
 */

#define main compositor_main
#include "userland/desktop/wayland/main.c"
#undef main

#include <sys/stat.h>

/* The server under test. */
static struct kwl_server test_server;

/* The time the loop says it is. */
static uint64_t test_now;

/* The counts the other parts keep, faked: each pass adds one, and dropping zeroes them. */
static unsigned test_bridge;
static unsigned test_headless;

/* The log taken instead of the standard output. */
static FILE *test_log;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the compositor's other parts. */
int kwl_system_dialog_showing(void) { return 0; }
int kwl_text_input_secret(struct kwl_server *server) { (void)server; return 0; }
int kwl_text_input_enabled(struct kwl_server *server) { (void)server; return 1; }
int kwl_network_secret(void) { return 0; }
int kwl_key_view_draining(struct kwl_server *server) { (void)server; return 0; }
int kwl_keyboard_at(int32_t x, int32_t y) { (void)x; (void)y; return 0; }
int kwl_keyboard_showing(void) { return 0; }
void kwl_bridge_forget(struct kwl_server *server) { (void)server; test_bridge = 0U; }
void kwl_rdp_forget(struct kwl_server *server) { (void)server; test_headless = 0U; }

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* The bytes written to the log so far. */
static long
log_size(void)
{
	struct stat status;

	fflush(stdout);
	fstat(fileno(test_log), &status);
	return (long)status.st_size;
}

/*
 * The log since an offset, without the times a slow pass's line and the exit
 * line give (they differ from run to run): of the slow pass's line only its
 * name and frame stay, and the exit line ends before its time.
 */
static void
log_counts(
	long since,
	char *text,
	size_t size)
{
	static char buffer[65536];
	char *line;
	char *next;
	char *frame;
	ssize_t got;
	size_t used;

	fflush(stdout);
	got = pread(fileno(test_log), buffer, sizeof(buffer) - 1U, (off_t)since);
	if (got < 0)
		got = 0;
	buffer[got] = '\0';

	used = 0U;
	text[0] = '\0';
	for (line = buffer; *line != '\0'; line = next) {
		next = strchr(line, '\n');
		if (next == NULL) {
			next = line + strlen(line);
		} else {
			*next = '\0';
			next++;
		}

		frame = strstr(line, " at_ms=");
		if (strncmp(line, "KWL EXIT", 8U) == 0 && frame != NULL)
			*frame = '\0';

		frame = strstr(line, "frame=");
		if (strncmp(line, "KWL SLOW_PASS", 13U) == 0 && frame != NULL)
			used += (size_t)snprintf(text + used, size - used, "KWL SLOW_PASS %s\n", frame);
		else
			used += (size_t)snprintf(text + used, size - used, "%s\n", line);
	}
}

/* One pass of the loop that drew a frame, as long as asked, with a secret typed at its start and its end. */
static void
pass(
	unsigned secret_begin,
	unsigned secret_end,
	unsigned slow,
	uint64_t milliseconds)
{
	test_server.locked = secret_begin;
	perf_pass_begin(&test_server);
	if (slow)
		test_server.perf.pass_start_us -= 100000U;

	/* What a pass counts, the other parts' counts too. */
	test_server.perf.passes++;
	test_server.perf.compose_frames++;
	test_server.perf.rec_frames++;
	test_server.perf.shm_copies++;
	test_server.perf.walk_count++;
	test_server.perf.overlay_offers++;
	test_server.timers.told_total++;
	test_server.timers.told_other++;
	test_bridge++;
	test_headless++;
	kwl_count_frame(&test_server);

	test_server.locked = secret_end;
	perf_pass_end(&test_server, 0U);
	test_now += milliseconds;
	kwl_perf_report(&test_server, test_now);
}

/*
 * A desktop, then a locked screen with as many passes as keys were pressed,
 * the unlock, and the desktop again; gives the lines written from the lock
 * on.
 */
static void
run(
	unsigned presses,
	char *text,
	size_t size)
{
	long locked;
	unsigned index;

	memset(&test_server, 0, sizeof(test_server));
	test_now = 1000U;
	test_bridge = 0U;
	test_headless = 0U;
	kwl_perf_report(&test_server, test_now);

	/* An ordinary pass of the window the lock begins in. */
	pass(0U, 0U, 0U, 100U);

	/* The lock comes during a pass, then the presses, each window's time apart, some of them slow. */
	locked = log_size();
	pass(0U, 1U, 1U, 6000U);
	for (index = 0U; index < presses; index++)
		pass(1U, 1U, index % 2U, 6000U);
	check(log_size() == locked, "no byte while the secret is typed");

	/* The pass that unlocks. */
	pass(1U, 0U, 1U, 6000U);
	check(log_size() == locked, "no byte for the pass that unlocks");
	check(test_bridge == 0U && test_headless == 0U, "the other parts' counts are dropped");

	/* The desktop again: a slow pass, and the window's lines. */
	pass(0U, 0U, 1U, 1000U);
	pass(0U, 0U, 0U, 5000U);
	exit_report(&test_server, 0, 0);
	log_counts(locked, text, size);
}

/* The lines after few and after many presses are the same, and count the passes after alone. */
static void
case_presses(void)
{
	static char few[65536];
	static char many[65536];

	run(4U, few, sizeof(few));
	run(9U, many, sizeof(many));
	check(strcmp(few, many) == 0, "the lines after 4 and after 9 presses are the same");
	if (strcmp(few, many) != 0)
		fprintf(stderr, "--- 4\n%s--- 9\n%s", few, many);
	check(strstr(few, "passes=2 timeouts=0") != NULL, "the passes after the unlock alone are counted");
	check(strstr(few, "KWL PERF compose frames=2 ") != NULL, "the frames composed after it alone");
	check(strstr(few, "KWL PERF rec frames=2 ") != NULL, "the frames recorded after it alone");
	check(strstr(few, "KWL PERF timers fired=2 ") != NULL, "the timers fired after it alone");
	check(strstr(few, "KWL PERF shm copies=2 ") != NULL, "the copies after it alone");

	/* The exit line: the frames of the desktop's passes alone, the same after few and many presses. */
	check(strstr(few, "KWL EXIT frames=4 error=0 ") != NULL, "the exit line leaves out the frames under the secret");

	/* The frame the slow pass names leaves out those given under the lock. */
	check(strstr(few, "KWL SLOW_PASS frame=3\n") != NULL, "the frames under the secret are not counted");
}

/* A count from before a secret said after it does not go below none. */
static void
case_log_count(void)
{
	check(kwl_log_count(10U, 3U) == 7U, "the secret's part is left out");
	check(kwl_log_count(2U, 3U) == 0U, "no less than none");
}

int
main(void)
{
	/* The log goes to a file whose size is watched. */
	test_log = tmpfile();
	if (test_log == NULL || dup2(fileno(test_log), STDOUT_FILENO) < 0) {
		fprintf(stderr, "cannot take the log\n");
		return 1;
	}

	/* The cases. */
	case_presses();
	case_log_count();

	fprintf(stderr, "perf-secret host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
