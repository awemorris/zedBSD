/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the suspended state's configures: the real suspended.c,
 * protocol.c, toplevel.c, shell.c and display.c, with the connection, the
 * clock, App Home, the sheets, the recording and the images faked, and the
 * rest of the compositor answering 0.  The events a window is sent are kept
 * and read back.
 *
 * Built and run by wayland-suspended-configure-host-test.sh.
 */

#include "kwl.h"
#include "compose.h"
#include "record.h"
#include "record-window.h"
#include "toplevel.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The windows of one test, and the events kept. */
#define TEST_WINDOWS	4U
#define TEST_EVENTS	128U

/* One event sent to the client. */
struct test_event {
	uint32_t object;
	uint32_t opcode;
	uint32_t words[8];
	size_t size;
};

/* One window: its surface, xdg_surface, toplevel and buffer. */
struct test_window {
	struct kwl_object surface;
	struct kwl_object role;
	struct kwl_object toplevel;
	struct kwl_object buffer;
};

/* The server under test, its client and its windows. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct test_window test_windows[TEST_WINDOWS];

/* The events sent since the last look. */
static struct test_event test_events[TEST_EVENTS];
static unsigned test_event_count;

/* The clock, App Home's progress, the recording and the last timer asked. */
static uint64_t test_now;
static float test_home;
static int test_recording;
static struct kwl_object *test_recorded;
static uint64_t test_wake_ms;

/* The images asked of the renderer. */
static struct kwl_import test_image;
static unsigned test_image_asks;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static void test_check(int passed, const char *what);
static void test_reset(void);
static struct test_window *test_window_add(unsigned index, uint32_t version, uint32_t width, uint32_t height);
static void test_home_open(void);
static void test_home_close(void);
static void test_pass(unsigned ms);
static unsigned test_configures(const struct test_window *window);
static const struct test_event *test_last(const struct test_window *window, uint32_t opcode);
static int test_states(const struct test_window *window, const uint32_t *states, unsigned count);
static void test_home_scene(void);
static void test_kinds(void);
static void test_recording_scene(void);
static void test_capabilities(void);
static void test_resize(void);
static void test_scanout(void);
static void test_gpu_lost(void);

int
kwl_emit(struct kwl_client *client, uint32_t object, uint32_t opcode, const void *payload, size_t size)
{
	struct test_event *event;

	(void)client;
	if (test_event_count == TEST_EVENTS || size > sizeof(event->words))
		return ENOMEM;
	event = &test_events[test_event_count++];
	memset(event, 0, sizeof(*event));
	event->object = object;
	event->opcode = opcode;
	event->size = size;
	if (size != 0U)
		memcpy(event->words, payload, size);
	return 0;
}

uint64_t kwl_milliseconds(void) { return test_now; }
float kwl_home_progress(struct kwl_server *server) { (void)server; return test_home; }
int kwl_record_wants_frames(void) { return test_recording; }

void
kwl_timer_wake_at(struct kwl_server *server, struct kwl_timer *timer, const char *name, uint64_t at_ms)
{
	(void)server;
	(void)timer;
	(void)name;
	test_wake_ms = at_ms;
}

struct kwl_object *
kwl_sheet_parent(const struct kwl_object *surface)
{
	return surface->parent_window;
}

int
kwl_record_window_owns(struct kwl_object *surface)
{
	if (test_recorded == NULL)
		return 0;
	return surface == test_recorded || surface->parent_window == test_recorded;
}

void
kwl_surface_size(const struct kwl_object *surface, uint32_t *width, uint32_t *height)
{
	*width = 0U;
	*height = 0U;
	if (surface->current == NULL)
		return;
	*width = surface->current->gpu_width;
	*height = surface->current->gpu_height;
}

const struct kwl_import *
kwl_compose_surface_image(const struct kwl_object *surface)
{
	(void)surface;
	test_image_asks++;
	return &test_image;
}

/* Counts one check and says a failed one. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	fprintf(stderr, "FAIL: %s\n", what);
}

/* A fresh server in the glass look with one client and no window. */
static void
test_reset(
	void)
{
	memset(&test_server, 0, sizeof(test_server));
	memset(&test_client, 0, sizeof(test_client));
	memset(test_windows, 0, sizeof(test_windows));
	memset(&test_image, 0, sizeof(test_image));
	test_server.width = 1920U;
	test_server.height = 1080U;
	test_server.glass = 1U;
	test_server.windowed = 1U;
	test_server.window_opacity = 1.0f;
	test_server.gpu_state = KWL_GPU_RUNNING;
	test_server.clients = &test_client;
	test_client.server = &test_server;
	test_client.number = 1U;
	test_image.draw = KWL_DRAW_OPAQUE;
	test_event_count = 0U;
	test_now = 1000U;
	test_home = 0.0f;
	test_recording = 0;
	test_recorded = NULL;
	test_wake_ms = 0U;
	test_image_asks = 0U;
}

/* A mapped window of a version with an image of a size, above those made before. */
static struct test_window *
test_window_add(
	unsigned index,
	uint32_t version,
	uint32_t width,
	uint32_t height)
{
	struct test_window *window;

	window = &test_windows[index];
	window->surface.kind = KWL_SURFACE;
	window->surface.id = 100U + index;
	window->surface.client = &test_client;
	window->surface.role = &window->role;
	window->surface.mapped = 1U;
	window->surface.configured = 1U;
	window->surface.current = &window->buffer;
	window->surface.map_order = index + 1U;
	window->surface.window_width = width;
	window->surface.window_height = height;
	window->role.kind = KWL_XDG_SURFACE;
	window->role.id = 200U + index;
	window->role.client = &test_client;
	window->role.top = &window->toplevel;
	window->role.surface = &window->surface;
	window->toplevel.kind = KWL_TOPLEVEL;
	window->toplevel.id = 300U + index;
	window->toplevel.version = version;
	window->toplevel.client = &test_client;
	window->toplevel.surface = &window->surface;
	window->buffer.kind = KWL_BUFFER;
	window->buffer.client = &test_client;
	window->buffer.gpu_width = width;
	window->buffer.gpu_height = height;

	/* The client's list, in the order made. */
	window->surface.next = NULL;
	if (index == 0U)
		test_client.objects = &window->surface;
	else
		test_windows[index - 1U].surface.next = &window->surface;
	return window;
}

/* App Home wholly open and still. */
static void
test_home_open(
	void)
{
	test_home = 1.0f;
	test_server.home = 1.0f;
	test_server.home_to = 1.0f;
	test_server.home_moving = 0U;
}

/* App Home on its way closed. */
static void
test_home_close(
	void)
{
	test_home = 0.9f;
	test_server.home = 1.0f;
	test_server.home_to = 0.0f;
	test_server.home_moving = 1U;
}

/* A pass some time later. */
static void
test_pass(
	unsigned ms)
{
	test_now += ms;
	kwl_suspended_sync(&test_server);
}

/* How many toplevel configures a window was sent since the events were cleared. */
static unsigned
test_configures(
	const struct test_window *window)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0U; index < test_event_count; index++) {
		if (test_events[index].object == window->toplevel.id && test_events[index].opcode == 0U)
			count++;
	}
	return count;
}

/* The last event of an opcode a window's toplevel was sent, or NULL. */
static const struct test_event *
test_last(
	const struct test_window *window,
	uint32_t opcode)
{
	const struct test_event *found;
	unsigned index;

	found = NULL;
	for (index = 0U; index < test_event_count; index++) {
		if (test_events[index].object == window->toplevel.id && test_events[index].opcode == opcode)
			found = &test_events[index];
	}
	return found;
}

/* Whether the last configure of a window listed exactly these states. */
static int
test_states(
	const struct test_window *window,
	const uint32_t *states,
	unsigned count)
{
	const struct test_event *event;

	event = test_last(window, 0U);
	if (event == NULL)
		return 0;
	if (event->words[2] != count * sizeof(uint32_t))
		return 0;
	if (event->size != (3U + count) * sizeof(uint32_t))
		return 0;
	return memcmp(&event->words[3], states, count * sizeof(uint32_t)) == 0;
}

/* The states the checks compare with. */
static const uint32_t states_resting[] = { 4U, 9U };
static const uint32_t states_seen[] = { 4U };
static const uint32_t states_fullscreen_resting[] = { 2U, 4U, 9U };
static const uint32_t states_docked_resting[] = { 1U, 4U, 9U };

/* App Home over a floating window, then the lock, then App Home closing. */
static void
test_home_scene(
	void)
{
	struct test_window *window;
	unsigned index;

	test_reset();
	window = test_window_add(0U, 6U, 900U, 600U);
	window->surface.capabilities_told = 1U;

	/* Opening says nothing; open and still starts the wait. */
	test_home = 0.5f;
	test_server.home_to = 1.0f;
	test_server.home_moving = 1U;
	test_pass(0U);
	test_check(test_configures(window) == 0U && window->surface.suspended_since_ms == 0U, "an opening App Home hides nothing");
	test_home_open();
	test_pass(0U);
	test_check(test_wake_ms == test_now + 500U, "a pass is asked for the wait's end");
	test_pass(499U);
	test_check(test_configures(window) == 0U, "nothing before 500 ms");
	test_pass(1U);
	test_check(test_configures(window) == 1U, "one configure at 500 ms");
	test_check(test_states(window, states_resting, 2U), "activated and suspended");
	test_check(window->surface.suspended == 1U, "marked");

	/* The same state and another reason send nothing. */
	for (index = 0U; index < 10U; index++)
		test_pass(100U);
	test_server.locked = 1U;
	test_pass(100U);
	test_server.locked = 0U;
	test_pass(100U);
	test_check(test_configures(window) == 1U, "no second configure");

	/* Closing is seen at once. */
	test_server.dirty = 0;
	test_home_close();
	test_pass(0U);
	test_check(test_configures(window) == 2U && test_states(window, states_seen, 1U), "closing says seen");
	test_check(test_server.dirty != 0, "the screen is drawn again");

	/* Seen again within 500 ms: nothing is said. */
	test_event_count = 0U;
	test_home_open();
	test_pass(0U);
	test_pass(300U);
	test_home_close();
	test_pass(0U);
	test_pass(600U);
	test_check(test_configures(window) == 0U, "a short App Home says nothing");

	/* An unmapped window loses its mark and wait. */
	test_home_open();
	test_pass(0U);
	test_pass(500U);
	window->surface.mapped = 0U;
	test_pass(0U);
	test_check(window->surface.suspended == 0U && window->surface.suspended_since_ms == 0U, "unmapped starts over");
}

/* A fullscreen and a docked window, and clients below version 6. */
static void
test_kinds(
	void)
{
	struct test_window *full;
	struct test_window *docked;
	struct test_window *old4;
	struct test_window *old5;
	const struct test_event *event;

	test_reset();
	old4 = test_window_add(0U, 4U, 800U, 600U);
	old5 = test_window_add(1U, 5U, 800U, 600U);
	docked = test_window_add(2U, 6U, 1000U, 700U);
	full = test_window_add(3U, 6U, 1920U, 1080U);
	old5->surface.capabilities_told = 1U;
	docked->surface.capabilities_told = 1U;
	docked->surface.maximized = 1U;
	full->surface.capabilities_told = 1U;
	full->surface.fullscreen = 1U;

	test_home_open();
	test_pass(0U);
	test_pass(500U);
	test_check(test_configures(old4) == 0U && test_configures(old5) == 0U, "versions 4 and 5 are told nothing");
	test_check(old4->surface.suspended == 1U && old5->surface.suspended == 1U, "though they are judged");
	test_check(test_states(full, states_fullscreen_resting, 3U), "fullscreen and suspended");
	test_check(test_states(docked, states_docked_resting, 3U), "maximized and suspended");
	event = test_last(docked, 0U);
	test_check(event != NULL && event->words[0] == 1000U && event->words[1] == 700U, "the docked size as before");

	/* A later configure of another cause says the state too, but not to version 5. */
	test_event_count = 0U;
	(void)kwl_window_send_configure(&docked->surface);
	(void)kwl_window_send_configure(&old5->surface);
	test_check(test_states(docked, states_docked_resting, 3U), "every configure of a resting window says so");
	event = test_last(old5, 0U);
	test_check(event != NULL && event->words[2] == sizeof(uint32_t), "version 5 never gets the state");
}

/* A recorded window and its sheet stay seen. */
static void
test_recording_scene(
	void)
{
	struct test_window *window;
	struct test_window *sheet;
	struct test_window *other;

	test_reset();
	window = test_window_add(0U, 6U, 800U, 600U);
	sheet = test_window_add(1U, 6U, 400U, 300U);
	other = test_window_add(2U, 6U, 800U, 600U);
	sheet->surface.parent_window = &window->surface;
	test_recording = 1;
	test_recorded = &window->surface;

	test_home_open();
	test_pass(0U);
	test_pass(500U);
	test_check(test_configures(window) == 0U && test_configures(sheet) == 0U, "the recorded window and its sheet are seen");
	test_check(test_configures(other) == 1U, "another window rests");

	/* A window only chosen is not recorded. */
	test_event_count = 0U;
	test_recording = 0;
	test_pass(0U);
	test_pass(500U);
	test_check(test_configures(window) == 1U && test_configures(sheet) == 1U, "without a recording they rest");
}

/* wm_capabilities once, before the first configure, from version 5. */
static void
test_capabilities(
	void)
{
	struct test_window *window;
	struct test_window *old;
	const struct test_event *event;

	test_reset();
	window = test_window_add(0U, 6U, 800U, 600U);
	old = test_window_add(1U, 4U, 800U, 600U);
	(void)kwl_window_send_configure(&window->surface);
	(void)kwl_window_send_configure(&window->surface);
	(void)kwl_window_send_configure(&old->surface);
	event = test_last(window, 3U);
	test_check(event == &test_events[0], "the capabilities come first");
	test_check(event != NULL && event->size == 16U && event->words[0] == 12U && event->words[1] == 2U && event->words[2] == 3U && event->words[3] == 4U,
	    "maximize, fullscreen and minimize");
	test_check(window->surface.capabilities_told == 1U && test_configures(window) == 2U, "told once");
	test_check(test_last(old, 3U) == NULL, "version 4 is told none");

	/* The plain look offers fullscreen alone. */
	test_reset();
	test_server.glass = 0U;
	window = test_window_add(0U, 5U, 800U, 600U);
	(void)kwl_window_send_configure(&window->surface);
	event = test_last(window, 3U);
	test_check(event != NULL && event->size == 8U && event->words[0] == 4U && event->words[1] == 3U, "the plain look's capabilities");
}

/* A resize that ends while the window rests, and the size a resting window is told. */
static void
test_resize(
	void)
{
	struct test_window *window;
	const struct test_event *event;
	int error;

	/* The client draws 640x480 after being told 800x600; it acknowledges the resting configure first. */
	test_reset();
	window = test_window_add(0U, 6U, 640U, 480U);
	window->surface.capabilities_told = 1U;
	error = kwl_toplevel_resize_start(&test_server, &window->surface, KWL_EDGE_RIGHT);
	test_check(error == 0, "the resize starts");
	window->surface.window_width = 800U;
	window->surface.window_height = 600U;
	(void)kwl_toplevel_button(&test_server, 0U);
	window->surface.acked_serial = window->surface.resize_final_serial;
	test_home_open();
	test_pass(0U);
	test_pass(500U);
	event = test_last(window, 0U);
	test_check(event != NULL && event->words[0] == 800U && event->words[1] == 600U, "a resize not settled keeps its size");
	window->surface.acked_serial = window->surface.configure_serial;
	test_now += 3000U;
	kwl_toplevel_committed(&test_server, &window->surface);
	test_check(window->surface.resize_edges == 0U, "the resize settles though a later configure was acknowledged");

	/* Seen again, then resting: the size the client draws. */
	test_home_close();
	test_pass(0U);
	window->surface.acked_serial = window->surface.configure_serial;
	test_event_count = 0U;
	test_home_open();
	test_pass(0U);
	test_pass(500U);
	event = test_last(window, 0U);
	test_check(event != NULL && event->words[0] == 640U && event->words[1] == 480U, "the resting configure tells the size drawn");
}

/* A window under a fullscreen one, composed and then in the game mode. */
static void
test_scanout(
	void)
{
	struct test_window *under;
	struct test_window *game;
	unsigned index;
	unsigned asks;

	test_reset();
	under = test_window_add(0U, 6U, 800U, 600U);
	game = test_window_add(1U, 6U, 1920U, 1080U);
	under->surface.capabilities_told = 1U;
	game->surface.capabilities_told = 1U;
	game->surface.fullscreen = 1U;

	/* Composed: the fullscreen window alone is drawn. */
	test_pass(0U);
	test_check(test_image_asks == 1U, "one look at the image in a pass");
	test_pass(500U);
	test_check(under->surface.suspended == 1U && test_states(under, states_resting, 2U), "the window under it rests");
	test_check(game->surface.suspended == 0U, "the fullscreen window is seen");

	/* The output closes for the game mode. */
	test_event_count = 0U;
	test_server.scanout_entering = &game->surface;
	test_server.windowed = 0U;
	test_pass(100U);
	test_check(under->surface.suspended == 1U, "it rests while the game mode is entered");

	/* Shown straight: nothing is composed. */
	asks = test_image_asks;
	test_server.scanout_entering = NULL;
	test_server.scanout = (struct kwl_game_chain *)&test_server;
	test_server.scanout_surface = &game->surface;
	for (index = 0U; index < 10U; index++)
		test_pass(300U);
	test_check(under->surface.suspended == 1U && test_configures(under) == 0U, "it rests all through the game mode");
	test_check(game->surface.suspended == 0U, "the game is seen");
	test_check(test_image_asks == asks, "no image is marked as read in the game mode");
}

/* Every window counts as seen while the GPU is lost, by the scheduler's own pass. */
static void
test_gpu_lost(
	void)
{
	struct test_window *window;

	test_reset();
	window = test_window_add(0U, 6U, 800U, 600U);
	window->surface.capabilities_told = 1U;
	test_home_open();
	test_pass(0U);
	test_pass(500U);
	test_check(window->surface.suspended == 1U, "resting before the loss");

	test_event_count = 0U;
	test_server.gpu_state = KWL_GPU_RELEASED;
	test_now += 16U;
	kwl_schedule(&test_server);
	test_check(window->surface.suspended == 0U, "seen while the GPU is away");
	test_check(test_configures(window) == 1U && test_states(window, states_seen, 1U), "and told so");
	test_now += 1000U;
	kwl_schedule(&test_server);
	test_check(test_configures(window) == 1U, "told once");
}

int
main(
	void)
{
	test_home_scene();
	test_kinds();
	test_recording_scene();
	test_capabilities();
	test_resize();
	test_scanout();
	test_gpu_lost();

	/* The result. */
	if (test_failures != 0U) {
		printf("FAIL: %u of %u checks\n", test_failures, test_checks);
		return 1;
	}
	printf("PASS %u checks\n", test_checks);
	return 0;
}
