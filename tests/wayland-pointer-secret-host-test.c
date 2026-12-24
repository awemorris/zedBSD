/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the mouse's, the pen's and the cursor thread's lines
 * while a secret is typed: the real input.c, tablet.c, cursor-thread.c and
 * the predicates (input-secret.c, secret-log.c), with the rest of the
 * compositor faked.  Under a secret they add not one byte or name no place,
 * and the events taken then are not counted; a place on the on-screen
 * keyboard stays unsaid too while no text input says what it types into.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-pointer-secret-host-test.c \
 *    userland/desktop/wayland/input-secret.c \
 *    userland/desktop/wayland/secret-log.c -o <out> -pthread -lm && <out>
 */

#include "userland/desktop/wayland/input.c"
/* Both have a static function of this name. */
#define apply_report tablet_apply_report
#include "userland/desktop/wayland/tablet.c"
#undef apply_report
#include "userland/desktop/wayland/cursor-thread.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Where the faked on-screen keyboard begins: the lower part of the screen. */
#define TEST_KEYS_TOP	500

/* The server under test. */
static struct kwl_server test_server;

/* Whether the focused surface has an enabled text input. */
static int test_enabled = 1;

/* The log taken instead of the standard output. */
static FILE *test_log;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the compositor's other parts. */
int kwl_system_dialog_showing(void) { return 0; }
int kwl_text_input_secret(struct kwl_server *server) { (void)server; return 0; }
int kwl_text_input_enabled(struct kwl_server *server) { (void)server; return test_enabled; }
int kwl_network_secret(void) { return 0; }
int kwl_key_view_draining(struct kwl_server *server) { (void)server; return 0; }
int kwl_keyboard_at(int32_t x, int32_t y) { (void)x; return y >= TEST_KEYS_TOP; }
int kwl_keyboard_showing(void) { return 1; }
void kwl_seat_motion(struct kwl_server *server, uint32_t time) { (void)server; (void)time; }
void kwl_damage_pointer(struct kwl_server *server, int32_t x, int32_t y) { (void)server; (void)x; (void)y; }
int kwl_seat_button_shell(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state) { (void)server; (void)time; (void)button; (void)state; return 1; }
void kwl_seat_pointer_update(struct kwl_server *server) { (void)server; }
uint64_t kwl_milliseconds(void) { return 1000U; }
uint64_t kwl_microseconds(void) { return 1000000U; }
uint64_t kwl_cycles(void) { return 1U; }

VkResult
vkAcquireNextImageKHR(
	VkDevice device,
	VkSwapchainKHR swapchain,
	uint64_t timeout,
	VkSemaphore semaphore,
	VkFence fence,
	uint32_t *index)
{
	(void)device;
	(void)swapchain;
	(void)timeout;
	(void)semaphore;
	(void)fence;
	*index = 0U;
	return VK_SUCCESS;
}

VkResult
vkQueuePresentKHR(
	VkQueue queue,
	const VkPresentInfoKHR *info)
{
	(void)queue;
	(void)info;
	return VK_SUCCESS;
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

/* The bytes written to the log so far. */
static long
log_size(void)
{
	struct stat status;

	fflush(stdout);
	fstat(fileno(test_log), &status);
	return (long)status.st_size;
}

/* The log since an offset, as a string. */
static const char *
log_since(
	long since)
{
	static char buffer[65536];
	ssize_t got;

	fflush(stdout);
	got = pread(fileno(test_log), buffer, sizeof(buffer) - 1U, (off_t)since);
	if (got < 0)
		got = 0;
	buffer[got] = '\0';
	return buffer;
}

/* A mouse's motion to a place on an output, as the input thread hands it over. */
static void
move(
	uint32_t output,
	int32_t x,
	int32_t y)
{
	struct kwl_cursor_motion motion;

	memset(&motion, 0, sizeof(motion));
	motion.write_us = 1U;
	motion.output = output;
	motion.x = x;
	motion.y = y;
	motion.warp = test_server.cursor_box.warp;
	(void)apply_motion(&test_server, &motion, 0U, 1U);
}

/* The mouse: no line under a secret, and the place stays unsaid until it moves after it. */
static void
case_mouse(void)
{
	long before;
	int hidden;

	test_server.locked = 1U;
	before = log_size();
	move(1U, 100, 100);
	move(0U, 110, 100);
	check(log_size() == before, "a mouse moving under a secret adds no byte");

	test_server.locked = 0U;
	hidden = kwl_pointer_hidden(&test_server);
	check(hidden == 1, "the place set under a secret stays unsaid");

	before = log_size();
	move(1U, 120, 100);
	hidden = kwl_pointer_hidden(&test_server);
	check(hidden == 0, "the place after a move is said");
	check(strstr(log_since(before), "KWL POINTER output=1") != NULL, "an ordinary crossing is said");

	/* On a key of the keyboard with no text input to say what it types into. */
	move(0U, 200, TEST_KEYS_TOP + 10);
	test_enabled = 0;
	hidden = kwl_pointer_hidden(&test_server);
	check(hidden == 1, "a place on a key is unsaid while nothing tells the field");
	test_enabled = 1;
	hidden = kwl_pointer_hidden(&test_server);
	check(hidden == 1, "a place on a key is unsaid while the typed texts are not asked for");
	(void)setenv("KL_LOG_TEXT", "1", 1);
	hidden = kwl_pointer_hidden(&test_server);
	check(hidden == 0, "a place on a key is said in an ordinary field when they are");
	(void)unsetenv("KL_LOG_TEXT");
}

/* The events the input thread counted under a secret are left out. */
static void
case_events(void)
{
	struct kwl_input_event event;
	unsigned index;

	memset(&event, 0, sizeof(event));
	event.kind = (unsigned)-1;
	event.counted = 3U;
	test_server.inputs[0].live = 1U;
	test_server.input_events = 5U;

	test_server.locked = 1U;
	for (index = 0U; index < 6U; index++)
		apply_event(&test_server, &event);
	check(test_server.input_events == 5U, "events of a secret are not counted");

	test_server.locked = 0U;
	apply_event(&test_server, &event);
	check(test_server.input_events == 8U, "ordinary events are counted");
}

/* The pen touches at a place; gives what was logged. */
static const char *
pen_down(
	int32_t y)
{
	struct kwl_input_device input;
	struct tablet_device device;
	unsigned sent;
	unsigned activity;
	long before;

	memset(&input, 0, sizeof(input));
	memset(&device, 0, sizeof(device));
	snprintf(input.path, sizeof(input.path), "/dev/input/event5");
	device.input = &input;
	device.place_x = 200 * 256;
	device.place_y = y * 256;
	sent = 0U;
	activity = 0U;
	before = log_size();
	touch_press(&test_server, &device, 1U, &sent, &activity);
	return log_since(before);
}

/* The pen: nothing under a secret, nothing on a key while nothing tells the field. */
static void
case_pen(void)
{
	const char *log;
	unsigned frames;

	for (frames = 0U; frames < 2U; frames++) {
		test_server.log_frames = frames;

		test_server.locked = 1U;
		log = pen_down(100);
		check(log[0] == '\0', "a pen under a secret adds no byte");
		test_server.locked = 0U;

		test_enabled = 0;
		log = pen_down(TEST_KEYS_TOP + 10);
		check(log[0] == '\0', "a pen on a key adds no byte while nothing tells the field");
		log = pen_down(100);
		check(strstr(log, "KWL TABLET down") != NULL && strstr(log, "x=200 y=100") != NULL, "off the keys the pen is placed");
		test_enabled = 1;
	}

	test_server.log_frames = 0U;
	log = pen_down(TEST_KEYS_TOP + 10);
	check(strstr(log, "KWL TABLET down") != NULL && strstr(log, "x=") == NULL, "in an ordinary field a key's place only with --log-frames");

	test_server.log_frames = 1U;
	log = pen_down(TEST_KEYS_TOP + 10);
	check(strstr(log, "KWL TABLET down") != NULL && strstr(log, "x=") == NULL, "a key's place is unsaid with --log-frames alone");
	(void)setenv("KL_LOG_TEXT", "1", 1);
	log = pen_down(TEST_KEYS_TOP + 10);
	check(strstr(log, "x=200 y=") != NULL, "a key's place is said when the typed texts are asked for too");
	(void)unsetenv("KL_LOG_TEXT");
	test_server.log_frames = 0U;
}

/* The cursor thread's present, its snapshot taken as the main thread marked it. */
static void
present(
	unsigned quiet,
	unsigned hidden)
{
	static struct kwl_cursor_box box;
	static struct kwl_cursor_thread cursor;
	struct cursor_snapshot snapshot;
	static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;

	memset(&cursor, 0, sizeof(cursor));
	memset(&snapshot, 0, sizeof(snapshot));
	(void)pthread_mutex_init(&box.lock, NULL);
	cursor.box = &box;
	cursor.log = 1U;
	cursor.queue_lock = &queue_lock;
	cursor.output.image_count = 1U;
	cursor.held_valid[0] = 1U;
	snapshot.pin = -1;
	snapshot.log_quiet = quiet;
	snapshot.place_hidden = hidden;
	(void)cursor_present(&cursor, &snapshot, NULL, 300, 200);
}

/* The cursor thread: no line under a secret, and no place that stays unsaid. */
static void
case_cursor_thread(void)
{
	long before;
	const char *log;

	before = log_size();
	present(1U, 1U);
	check(log_size() == before, "a present under a secret adds no byte");

	before = log_size();
	present(0U, 1U);
	log = log_since(before);
	check(strstr(log, "KWL CURSOR_PLANE present") != NULL && strstr(log, "x=") == NULL, "a place that stays unsaid is not in the present's line");

	before = log_size();
	present(0U, 0U);
	check(strstr(log_since(before), "x=300 y=200") != NULL, "an ordinary present is placed");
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
	test_server.width = 1280U;
	test_server.height = 800U;

	/* The cases set the variable themselves. */
	(void)unsetenv("KL_LOG_TEXT");

	/* The cases. */
	case_mouse();
	case_events();
	case_pen();
	case_cursor_thread();

	fprintf(stderr, "pointer-secret host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
