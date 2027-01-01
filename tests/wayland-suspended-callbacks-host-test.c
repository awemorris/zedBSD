/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the frame callbacks of a window out of sight: the real
 * suspended.c, suspended-rules.c, damage.c and popup.c, with the clock, the
 * configures, the callbacks' sending and the looks of the windows faked.
 *
 * A window out of sight, its popups and sub-surfaces ask for a callback at
 * every frame and are answered once a second, and their commits do not ask
 * for the screen to be drawn again.  A window seen is not touched.  When the
 * window is seen again it is told, every callback is answered at once and
 * the screen is drawn again, in this order.
 *
 * Built and run by wayland-suspended-callbacks-host-test.sh.
 */

#include "kwl.h"
#include "record.h"
#include "record-window.h"
#include "toplevel.h"

#include <stdio.h>
#include <string.h>

/* The surfaces of the test: a hidden window with its popups and sub-surfaces, a seen window and a cursor. */
enum test_surface {
	TEST_WINDOW,
	TEST_POPUP,
	TEST_SUBPOPUP,
	TEST_SUB,
	TEST_SUBSUB,
	TEST_POPUP_SUB,
	TEST_SEEN,
	TEST_CURSOR,
	TEST_SURFACES
};

/* The surfaces that follow the hidden window. */
#define TEST_FOLLOWERS		6U

/* The names of the surfaces, for the failures. */
static const char *const test_names[TEST_SURFACES] = {
	"window", "popup", "popup of a popup", "sub-surface", "sub of a sub-surface", "sub of a popup", "seen window", "cursor"
};

/* The server under test, its client and objects. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_object test_surface[TEST_SURFACES];
static struct kwl_object test_role[TEST_SURFACES];
static struct kwl_object test_top[TEST_SURFACES];
static struct kwl_object test_sub_role[TEST_SURFACES];
static struct kwl_object test_buffer_old;
static struct kwl_object test_buffer_new;
static struct kwl_object test_callback[TEST_SURFACES];

/* The clock, the order of events and the timers asked. */
static uint64_t test_now;
static unsigned test_sequence;
static unsigned test_configure_at;
static unsigned test_answer_wakes;
static uint64_t test_answer_wake_ms;

/* What was answered: the times, the place in the order and the screen's mark then. */
static unsigned test_answers[TEST_SURFACES];
static uint64_t test_answered_ms[TEST_SURFACES];
static uint64_t test_gap_ms[TEST_SURFACES];
static unsigned test_answered_at[TEST_SURFACES];
static int test_dirty_then[TEST_SURFACES];

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_check(int passed, const char *what, const char *name);
static void test_build(void);
static void test_window_add(unsigned index);
static void test_commit(unsigned index);
static void test_ask(unsigned index);
static void test_pass(unsigned ms);
static void test_rest(void);
static void test_seconds(void);
static void test_seen_window(void);
static void test_images(void);
static void test_idle(void);
static void test_resume(void);

uint64_t kwl_milliseconds(void) { return test_now; }
float kwl_home_progress(struct kwl_server *server) { (void)server; return 0.0f; }
int kwl_record_wants_frames(void) { return 0; }
int kwl_record_window_owns(struct kwl_object *surface) { (void)surface; return 0; }
struct kwl_object *kwl_sheet_parent(const struct kwl_object *surface) { (void)surface; return NULL; }
struct kwl_object *kwl_glass_alone(struct kwl_server *server) { (void)server; return NULL; }
int kwl_glass_window_drawn(struct kwl_server *server, struct kwl_object *surface) { (void)server; return !surface->minimized; }

int
kwl_window_send_configure(struct kwl_object *surface)
{
	(void)surface;
	test_configure_at = ++test_sequence;
	return 0;
}

void
kwl_timer_wake_at(struct kwl_server *server, struct kwl_timer *timer, const char *name, uint64_t at_ms)
{
	(void)server;
	(void)timer;
	if (strcmp(name, "suspended-answer") != 0)
		return;
	test_answer_wakes++;
	test_answer_wake_ms = at_ms;
}

void
kwl_buffer_size(const struct kwl_object *buffer, uint32_t *width, uint32_t *height)
{
	(void)buffer;
	*width = 800U;
	*height = 600U;
}

/* Sends a surface's callbacks: the time, the order and the screen's mark are kept. */
void
kwl_callbacks_done(
	struct kwl_object **callbacks)
{
	unsigned index;

	if (*callbacks == NULL)
		return;
	for (index = 0U; index < TEST_SURFACES; index++) {
		if (callbacks != &test_surface[index].committed_callbacks)
			continue;
		if (test_answers[index] != 0U &&
		    (test_gap_ms[index] == 0U || test_now - test_answered_ms[index] < test_gap_ms[index]))
			test_gap_ms[index] = test_now - test_answered_ms[index];
		test_answers[index]++;
		test_answered_ms[index] = test_now;
		test_answered_at[index] = ++test_sequence;
		test_dirty_then[index] = test_server.dirty;
	}
	*callbacks = NULL;
}

/* Counts one check and says a failed one. */
static void
test_check(
	int passed,
	const char *what,
	const char *name)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	fprintf(stderr, "FAIL: %s (%s)\n", what, name);
}

/* A surface with a toplevel's role, mapped, with an image. */
static void
test_window_add(
	unsigned index)
{
	test_surface[index].role = &test_role[index];
	test_surface[index].mapped = 1U;
	test_surface[index].current = &test_buffer_new;
	test_role[index].kind = KWL_XDG_SURFACE;
	test_role[index].client = &test_client;
	test_role[index].top = &test_top[index];
	test_role[index].surface = &test_surface[index];
	test_top[index].kind = KWL_TOPLEVEL;
	test_top[index].version = 6U;
	test_top[index].client = &test_client;
	test_top[index].surface = &test_surface[index];
}

/* The server, its client and the surfaces; the first window is minimized. */
static void
test_build(
	void)
{
	unsigned index;

	test_server.glass = 1U;
	test_server.gpu_state = KWL_GPU_RUNNING;
	test_server.clients = &test_client;
	test_client.server = &test_server;
	test_client.number = 1U;
	test_now = 10000U;

	/* Each surface in the client's list. */
	for (index = 0U; index < TEST_SURFACES; index++) {
		test_surface[index].kind = KWL_SURFACE;
		test_surface[index].id = 100U + index;
		test_surface[index].client = &test_client;
		test_surface[index].current = &test_buffer_new;
		test_callback[index].client = &test_client;
		if (index + 1U < TEST_SURFACES)
			test_surface[index].next = &test_surface[index + 1U];
	}
	test_client.objects = &test_surface[0];

	/* The hidden window and the seen one. */
	test_window_add(TEST_WINDOW);
	test_window_add(TEST_SEEN);
	test_surface[TEST_WINDOW].minimized = 1U;

	/* A popup of the window and one of that popup. */
	for (index = TEST_POPUP; index <= TEST_SUBPOPUP; index++) {
		test_surface[index].role = &test_role[index];
		test_role[index].kind = KWL_XDG_SURFACE;
		test_role[index].top = &test_top[index];
		test_top[index].kind = KWL_POPUP;
		test_top[index].popup_parent = &test_surface[index - 1U];
	}

	/* Sub-surfaces of the window, of that sub-surface and of the popup. */
	test_surface[TEST_SUB].sub_parent = &test_surface[TEST_WINDOW];
	test_surface[TEST_SUBSUB].sub_parent = &test_surface[TEST_SUB];
	test_surface[TEST_POPUP_SUB].sub_parent = &test_surface[TEST_POPUP];
	for (index = TEST_SUB; index <= TEST_POPUP_SUB; index++) {
		test_sub_role[index].kind = KWL_SUBSURFACE;
		test_surface[index].sub_role = &test_sub_role[index];
	}

	/* The cursor has no window. */
	test_surface[TEST_CURSOR].cursor_role = 1U;
}

/* A commit of a new image over an old one is taken (damage.c). */
static void
test_commit(
	unsigned index)
{
	test_surface[index].current = &test_buffer_new;
	kwl_damage_commit(&test_server, &test_surface[index], &test_buffer_old);
}

/* A surface asks for a frame callback, if it has none waiting. */
static void
test_ask(
	unsigned index)
{
	test_surface[index].committed_callbacks = &test_callback[index];
}

/* A pass some time later. */
static void
test_pass(
	unsigned ms)
{
	test_now += ms;
	kwl_suspended_sync(&test_server);
}

/* The minimized window is out of sight long enough to rest. */
static void
test_rest(
	void)
{
	test_pass(0U);
	test_pass(500U);
	test_check(test_surface[TEST_WINDOW].suspended == 1U, "the window rests", test_names[TEST_WINDOW]);
}

/* Five seconds of commits at every frame. */
static void
test_seconds(
	void)
{
	unsigned elapsed;
	unsigned index;

	test_server.dirty = 0;
	memset(test_answers, 0, sizeof(test_answers));
	memset(test_gap_ms, 0, sizeof(test_gap_ms));
	for (elapsed = 0U; elapsed < 5000U; elapsed += 16U) {
		for (index = 0U; index < TEST_FOLLOWERS; index++) {
			test_ask(index);
			test_commit(index);
		}
		test_pass(16U);
	}
	for (index = 0U; index < TEST_FOLLOWERS; index++) {
		test_check(test_answers[index] >= 4U && test_answers[index] <= 6U, "about five answers in five seconds", test_names[index]);
		test_check(test_gap_ms[index] >= 1000U, "a second apart", test_names[index]);
	}
	test_check(test_server.dirty == 0, "the screen is not drawn again", "all");

	/* A callback left waiting asks for a pass a second after the last answer. */
	test_ask(TEST_WINDOW);
	test_answer_wakes = 0U;
	test_pass(0U);
	test_check(test_surface[TEST_WINDOW].committed_callbacks != NULL, "not answered before its time", test_names[TEST_WINDOW]);
	test_check(test_answer_wakes == 1U && test_answer_wake_ms == test_answered_ms[TEST_WINDOW] + 1000U, "woken a second after the last answer", test_names[TEST_WINDOW]);
}

/* A window seen keeps its callbacks, and its commit asks for the screen. */
static void
test_seen_window(
	void)
{
	test_ask(TEST_SEEN);
	test_pass(2000U);
	test_check(test_surface[TEST_SEEN].committed_callbacks != NULL, "a seen window's callback is left", test_names[TEST_SEEN]);
	test_check(test_surface[TEST_SEEN].suspended == 0U, "a seen window does not rest", test_names[TEST_SEEN]);

	test_server.dirty = 0;
	test_commit(TEST_SEEN);
	test_check(test_server.dirty != 0, "a seen window's commit is drawn", test_names[TEST_SEEN]);

	/* A surface with no window is not one out of sight. */
	test_ask(TEST_CURSOR);
	test_pass(2000U);
	test_check(test_surface[TEST_CURSOR].committed_callbacks != NULL, "the cursor's callback is left", test_names[TEST_CURSOR]);
}

/* A first image and an image taken away are drawn, also out of sight. */
static void
test_images(
	void)
{
	test_server.dirty = 0;
	test_surface[TEST_WINDOW].current = &test_buffer_new;
	kwl_damage_commit(&test_server, &test_surface[TEST_WINDOW], NULL);
	test_check(test_server.dirty != 0, "a first image is drawn", test_names[TEST_WINDOW]);

	test_server.dirty = 0;
	test_surface[TEST_WINDOW].current = NULL;
	kwl_damage_commit(&test_server, &test_surface[TEST_WINDOW], &test_buffer_old);
	test_check(test_server.dirty != 0, "an image taken away is drawn", test_names[TEST_WINDOW]);
	test_surface[TEST_WINDOW].current = &test_buffer_new;
}

/* With no callback waiting no timer is armed. */
static void
test_idle(
	void)
{
	test_pass(2000U);
	test_answer_wakes = 0U;
	test_pass(16U);
	test_check(test_answer_wakes == 0U, "no timer with nothing waiting", "all");
}

/* Seen again: told, answered at once, then the screen is drawn. */
static void
test_resume(
	void)
{
	unsigned index;

	for (index = 0U; index < TEST_FOLLOWERS; index++)
		test_ask(index);
	test_ask(TEST_SEEN);
	memset(test_answers, 0, sizeof(test_answers));
	test_pass(0U);

	/* The first pass answered them (a second had passed); ask again at once. */
	for (index = 0U; index < TEST_FOLLOWERS; index++)
		test_ask(index);
	memset(test_answers, 0, sizeof(test_answers));
	test_server.dirty = 0;
	test_configure_at = 0U;
	test_surface[TEST_WINDOW].minimized = 0U;
	test_pass(16U);

	test_check(test_surface[TEST_WINDOW].suspended == 0U && test_configure_at != 0U, "told it is seen", test_names[TEST_WINDOW]);
	for (index = 0U; index < TEST_FOLLOWERS; index++) {
		test_check(test_answers[index] == 1U, "answered at once", test_names[index]);
		test_check(test_answered_at[index] > test_configure_at, "after the configure", test_names[index]);
		test_check(test_dirty_then[index] == 0, "before the screen is asked for", test_names[index]);
	}
	test_check(test_answers[TEST_SEEN] == 0U, "a seen window's callback is not touched", test_names[TEST_SEEN]);
	test_check(test_server.dirty != 0, "the screen is drawn again", "all");
}

int
main(
	void)
{
	test_build();
	test_rest();
	test_seconds();
	test_seen_window();
	test_images();
	test_idle();
	test_resume();

	if (test_failures != 0U) {
		printf("FAIL: %u of %u checks\n", test_failures, test_checks);
		return 1;
	}

	printf("PASS %u checks\n", test_checks);
	return 0;
}
