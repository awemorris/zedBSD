/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the drawing threads' last lines and the stalled wait's
 * line (compose.c), with the threads faked: once anything was drawn while a
 * secret was typed, they name no count and no drawing's number, so that the
 * lines are the same whether little or much was drawn then; else they are
 * told in full.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-exit-lines-secret-host-test.c -o <out> -pthread && <out>
 */

#include "userland/desktop/wayland/compose.c"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* No window is out of sight here (suspended.c). */
int kwl_suspended_surface(struct kwl_object *surface) { (void)surface; return 0; }

/* The server and the compositor's state under test. */
static struct kwl_server test_server;
static struct kwl_compose test_compose;

/* How much the faked threads say they did. */
static uint64_t test_done;

/* The log taken instead of the standard output. */
static FILE *test_log;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the threads. */
void kwl_shown_stop(struct kwl_shown *shown) { (void)shown; }
void kwl_shown_destroy(struct kwl_shown *shown) { (void)shown; }
void kwl_thread_join(struct kwl_thread *thread) { (void)thread; }
uint64_t kwl_milliseconds(void) { return 100000U; }

void
kwl_render_status(
	struct kwl_render_thread *render,
	struct kwl_render_status *status)
{
	(void)render;
	memset(status, 0, sizeof(*status));
	status->want_number = test_done;
	status->answer_number = test_done;
	status->last_ready = test_done;
	status->last_completed = test_done;
}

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

/*
 * The lines of a run that drew so much: the stalled wait's, then the two
 * threads' last lines.
 */
static void
run(
	uint64_t done,
	uint64_t secret_drawings,
	char *text,
	size_t size)
{
	ssize_t got;
	off_t since;

	test_done = done;
	test_server.compose = &test_compose;
	test_server.secret_drawings = secret_drawings;

	memset(&test_compose, 0, sizeof(test_compose));
	test_compose.in_flight = 1U;
	test_compose.want_number = done;
	test_compose.ready.number = done;
	test_compose.shown_started = 1U;
	test_compose.shown.counts.shown = done;
	test_compose.shown.counts.failed = 2U;
	test_compose.shown.counts.waits = done;
	test_compose.shown.counts.sleeps = done;
	test_compose.shown.counts.fences_made = done;
	test_compose.render.counts.jobs = done;
	test_compose.render.counts.tasks = done;
	test_compose.render.counts.fence_waits = done;
	test_compose.render.counts.task_waits = done;
	test_compose.render.counts.acquires_waiting = done;
	test_compose.render.counts.acquires_now = done;
	test_compose.render.counts.acquires_missed = done;
	test_compose.render.counts.sleeps = done;

	fflush(stdout);
	since = lseek(fileno(test_log), 0, SEEK_END);
	compose_stalled(&test_server);
	compose_shown_end(&test_compose, test_server.secret_drawings != 0U);
	compose_render_counts(&test_compose.render, test_server.secret_drawings != 0U);
	fflush(stdout);

	got = pread(fileno(test_log), text, size - 1U, since);
	if (got < 0)
		got = 0;
	text[got] = '\0';
}

int
main(void)
{
	static char few[4096];
	static char many[4096];

	/* The log goes to a file that is read back. */
	test_log = tmpfile();
	if (test_log == NULL || dup2(fileno(test_log), STDOUT_FILENO) < 0) {
		fprintf(stderr, "cannot take the log\n");
		return 1;
	}

	/* Something drawn under a secret: the same lines however much. */
	run(41U, 4U, few, sizeof(few));
	run(97U, 9U, many, sizeof(many));
	check(strcmp(few, many) == 0, "the lines are the same after little and much drawn under a secret");
	if (strcmp(few, many) != 0)
		fprintf(stderr, "--- little\n%s--- much\n%s", few, many);
	check(strstr(few, "KWL SHOWN stopped failed=2\n") != NULL, "the shown thread names its failures alone");
	check(strstr(few, "KWL RENDER stopped\n") != NULL, "the render thread names no count");
	check(strstr(few, "KWL RENDER stalled waited_ms=") != NULL, "the stalled wait is still said");
	check(strstr(few, "number=") == NULL && strstr(few, "last_") == NULL, "the stalled wait names no drawing");

	/* Nothing drawn under one: in full. */
	run(41U, 0U, few, sizeof(few));
	check(strstr(few, "KWL SHOWN stopped shown=41 failed=2 waits=41 sleeps=41 fences=41\n") != NULL, "the shown thread's line in full");
	check(strstr(few, "KWL RENDER stopped jobs=41 tasks=41 ") != NULL, "the render thread's line in full");
	check(strstr(few, " last_completed=41\n") != NULL, "the stalled wait's numbers");

	fprintf(stderr, "exit-lines host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
