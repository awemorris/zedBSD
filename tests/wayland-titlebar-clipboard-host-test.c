/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the clipboard in the title bar's text field: copy, cut
 * and paste with the field's keys, the paste that waits for a source
 * without stopping the compositor, the limit of the field's text, and what
 * the lock screen, a new selection or the field's end do to them.  The real
 * titlebar-shell.c, clipboard.c, data.c, field-text.c, edit.c and
 * primary.c, with the rest of the compositor faked.  Also the long field of
 * a client of version 8 and the short one of an older client, what an input
 * method is told of a long field, and the drawing of one; and where the
 * caret, the selection and a click fall in Hebrew and Arabic text.  Built
 * and run by tests/wayland-titlebar-clipboard-host-test.sh.
 *
 * The argument names the file the compositor's log lines go to; they are
 * searched at the end for texts and lengths.
 */

/* The field's call that makes a text one line goes through the test, which sees the buffer it fills. */
#define kwl_field_text_line test_field_text_line
#include "userland/desktop/wayland/titlebar-shell.c"
#undef kwl_field_text_line

#include "userland/desktop/wayland/line-order.h"

int kwl_field_text_line(char *line, size_t room, const char *text, size_t length, size_t *made);

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* The request opcodes the test sends (data.c). */
#define TEST_SET_SELECTION	1U
#define TEST_OFFER_RECEIVE	1U
#define TEST_SOURCE_SEND	1U
#define TEST_SOURCE_CANCELLED	2U

/* The serial the clients' selections carry, and the server's latest. */
#define TEST_SERIAL		500U
#define TEST_SERVER_SERIAL	1000U

/* The most objects of one kind the test makes, the most events and descriptors it keeps. */
#define TEST_SOURCES		128U
#define TEST_OFFERS		512U
#define TEST_EVENTS		1024U
#define TEST_SENDS		64U

/* The most bytes a source writes in one of the test's texts. */
#define TEST_BIG		(70U * 1024U)

/* One event the compositor sent. */
struct test_event {
	uint32_t client;
	uint32_t id;
	uint32_t opcode;
};

/* The server, the two clients (the window with the field, and an app with the selection) and their objects. */
static struct kwl_server test_server;
static struct kwl_client test_window_client;
static struct kwl_client test_app_client;
static struct kwl_object test_window;
static struct kwl_object test_window_device;
static struct kwl_object test_titlebar;
static struct kwl_object test_app_surface;
static struct kwl_object test_app_device;
static struct kwl_object test_window_primary;
static struct kwl_object test_other_surface;
static struct kwl_titlebar_model test_model;
static struct kwl_titlebar_control test_control;
static unsigned test_control_gone;
static char test_control_text[KWL_TITLEBAR_TEXT_MAX + 1U];

/* The sources and the offers made. */
static struct kwl_object test_sources[TEST_SOURCES];
static unsigned test_source_count;
static struct kwl_object test_offers[TEST_OFFERS];
static unsigned test_offer_count;

/* The events, the descriptors sent to sources, the descriptor a receive takes. */
static struct test_event test_events[TEST_EVENTS];
static unsigned test_event_count;
static int test_sends[TEST_SENDS];
static unsigned test_send_count;
static int test_take;

/* The most bytes one read of clipboard.c gives (0 for as many as asked): a source that writes a byte at a time. */
static size_t test_read_most;

/*
 * The buffers a pasted or copied text passed through, looked at while each
 * still lives (clipboard.c's read chunk at the read's end, its memory as it
 * is freed, the field's line as the client hears it): how many were looked
 * at, and how many still held the marked text.
 */
static const char *test_chunk;
static size_t test_chunk_size;
static const char *test_line_bytes;
static size_t test_line_made;
static unsigned test_chunks_seen;
static unsigned test_blocks_seen;
static unsigned test_lines_seen;
static unsigned test_secrets_left;

/* The keys sent to the window (an editing operation a window without the protocol gets). */
static unsigned test_keys;

/* The clock, the clipboard's timer, how often a descriptor was watched. */
static uint64_t test_now;
static struct kwl_timer *test_timer;
static uint64_t test_timer_due;
static unsigned test_watches;

/* What the client heard of the field. */
static unsigned test_text_count;
static unsigned test_text_done_count;
static uint32_t test_text_how;
static char test_text_last[KWL_TITLEBAR_TEXT_MAX + 1U];

/* The text the field drew since the last clearing, the composed text's characters included. */
static char test_drawn_text[KWL_TITLEBAR_TEXT_MAX + FIELD_PREEDIT_MAX + 1U];
static size_t test_drawn_length;

/* The rectangles 16 high (the cursor's height) since the last clearing: the last one's place and width, and how many. */
static int test_cursor_x;
static int test_cursor_width;
static unsigned test_cursors;

/* The rectangles 18 high (a selection's grounds) since the last clearing: their places and widths, and how many. */
static int test_ground_x[KWL_LINE_SPANS];
static int test_ground_width[KWL_LINE_SPANS];
static unsigned test_grounds;

/* The last text drawn: its place and its first colour part. */
static int test_text_x;
static int test_text_white;

/* The checks and the failures. */
static unsigned test_checks;
static unsigned test_failed;

static void test_setup(void);
static void test_reset(void);
static struct kwl_object *test_select(const char *first, const char *second);
static int test_select_text(const char *text);
static void test_feed(int descriptor, const char *text, size_t length);
static void test_answer(int descriptor, const char *text);
static void test_pass(void);
static void test_advance(uint64_t milliseconds);
static void test_field(const char *text);
static void test_cursor(size_t anchor, size_t cursor);
static void test_press(uint32_t key, uint32_t modifiers);
static void test_release(uint32_t key, uint32_t modifiers);
static void test_key(uint32_t key, uint32_t modifiers);
static void test_check(int condition, const char *name);
static void test_expect(const char *name, const char *text, size_t anchor, size_t cursor);
static int test_closed(int descriptor);
static int test_emitted(const struct kwl_client *client, uint32_t id, uint32_t opcode);
static struct kwl_object *test_last_offer(const struct kwl_client *client);
static size_t test_receive(struct kwl_object *offer, char *into, size_t room);
static void test_fill(char *text, size_t length, char byte);
static void test_at_once(void);
static void test_replace(void);
static void test_stale(void);
static void test_secret(void);
static void test_limit(void);
static void test_older(void);
static void test_full(void);
static void test_told(void);
static void test_told_one(const char *name, const char *text, size_t cursor, size_t anchor);
static void test_drawn(void);
static void test_kana_caret(void);
static void test_mixed(void);
static size_t test_byte(const char *text, unsigned number);
static void test_lock(void);
static void test_locked_selections(void);
static void test_slow(void);
static void test_trickle(void);
static void test_suggested(void);
static void test_followed(void);
static void test_wiped(void);
static void test_tools(void);
static int test_marked(const char *bytes, size_t length);
static void test_silent(void);
static void test_replaced(void);
static void test_ends(void);
static void test_typed(void);
static void test_enter(void);
static void test_once(void);
static void test_copy(void);
static void test_cut(void);
static void test_self(void);
static void test_undo(void);
static void test_composed(void);
static void test_lines(void);
static void test_log(const char *path);
static void test_pipe_guard(void);
static int test_child_pipe_status(void);
static void test_teardown(void);

/* clipboard.c's read, close and free, under these names (the script builds it so), and ASan's size of a block. */
ssize_t test_clipboard_read(int descriptor, void *into, size_t size);
int test_clipboard_close(int descriptor);
void test_clipboard_free(void *memory);
size_t __sanitizer_get_allocated_size(const volatile void *memory);

/* The fake rest of the compositor. */

/* The Remote Desktop channel is not part of this test. */
void
kwl_rdp_clip_changed(
	struct kwl_server *server,
	const char *text,
	size_t length)
{
	(void)server;
	(void)text;
	(void)length;
}

void
kwl_seat_key(
	struct kwl_server *server,
	uint32_t time,
	uint32_t key,
	uint32_t state)
{
	(void)server;
	(void)time;
	(void)key;
	(void)state;
	test_keys++;
}

void
kwl_seat_modifiers(
	struct kwl_server *server)
{
	(void)server;
}

int
kwl_input_secret(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

ssize_t
test_clipboard_read(
	int descriptor,
	void *into,
	size_t size)
{
	ssize_t got;
	size_t asked;

	asked = size;
	if (test_read_most != 0U && size > test_read_most)
		size = test_read_most;
	got = read(descriptor, into, size);

	/* At a text's end the chunk holds what was read before; it is looked at when the pipe is closed. */
	if (got == 0) {
		test_chunk = into;
		test_chunk_size = asked;
	}
	return got;
}

int
test_clipboard_close(
	int descriptor)
{
	if (test_chunk != NULL) {
		test_chunks_seen++;
		if (test_marked(test_chunk, test_chunk_size))
			test_secrets_left++;
		test_chunk = NULL;
	}
	return close(descriptor);
}

void
test_clipboard_free(
	void *memory)
{
	if (memory != NULL) {
		test_blocks_seen++;
		if (test_marked(memory, __sanitizer_get_allocated_size(memory)))
			test_secrets_left++;
	}
	free(memory);
}

int
test_field_text_line(
	char *line,
	size_t room,
	const char *text,
	size_t length,
	size_t *made)
{
	int error;

	error = kwl_field_text_line(line, room, text, length, made);

	/* A line made is put in the field, and the client hears it while the line still lives. */
	if (error == 0 && *made != 0U) {
		test_line_bytes = line;
		test_line_made = *made;
	}
	return error;
}

/* titlebar.c's rule: a client of version 8 or later takes the long text. */
size_t
kwl_titlebar_text_max(
	const struct kwl_object *titlebar)
{
	if (titlebar == NULL || titlebar->version < 8U)
		return KWL_TITLEBAR_TEXT_OLD_MAX;
	return KWL_TITLEBAR_TEXT_MAX;
}

/* The drawing's calls: a character is 7 pixels wide, and the texts drawn are kept one after another. */
int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	int32_t width;

	(void)server;
	(void)size;
	width = 0;
	for (; *text != '\0'; text++) {
		if (((unsigned char)*text & 0xc0U) != 0x80U)
			width += 7;
	}
	return width;
}

/* Reads a line with right-to-left text, each of its characters 7 pixels wide; 0 for any other. */
static unsigned
test_line_read(
	const char *text,
	struct kwl_line_point *points,
	int *base)
{
	unsigned count;
	unsigned index;

	count = kwl_line_read(text, strlen(text), points, base);
	for (index = 0; index < count; index++)
		points[index].advance = 7;
	return count;
}

int32_t
glass_text_caret(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	size_t offset)
{
	struct kwl_line_point points[KWL_LINE_POINTS];
	unsigned count;
	int base;

	(void)server;
	(void)size;
	count = test_line_read(text, points, &base);
	if (count == 0U)
		return -1;
	return kwl_line_caret(points, count, base, offset);
}

unsigned
glass_text_spans(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	size_t from,
	size_t to,
	struct kwl_line_span *spans)
{
	struct kwl_line_point points[KWL_LINE_POINTS];
	unsigned count;
	int base;

	(void)server;
	(void)size;
	count = test_line_read(text, points, &base);
	if (count == 0U)
		return 0U;
	return kwl_line_spans(points, count, from, to, spans);
}

void
glass_draw_text(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	size_t length;

	(void)server;
	(void)command;
	(void)size;
	(void)baseline;
	(void)limit;
	test_text_x = x;
	test_text_white = color[0] == 1.0f;
	length = strlen(text);
	if (test_drawn_length + length >= sizeof(test_drawn_text))
		test_drawn_length = 0U;
	memcpy(test_drawn_text + test_drawn_length, text, length + 1U);
	test_drawn_length += length;
}

void
glass_draw_solid(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	(void)server;
	(void)command;
	(void)y;
	(void)radius;
	(void)color;
	if (height == 18.0f && test_grounds < KWL_LINE_SPANS) {
		test_ground_x[test_grounds] = (int)x;
		test_ground_width[test_grounds] = (int)width;
		test_grounds++;
	}
	if (height != 16.0f)
		return;
	test_cursor_x = (int)x;
	test_cursor_width = width < 2.0f ? 1 : (int)width;
	test_cursors++;
}

void
kwl_accent_colour(
	const struct kwl_server *server,
	int dark_ground,
	unsigned part,
	float alpha,
	float *out)
{
	(void)server;
	(void)dark_ground;
	(void)part;
	(void)alpha;
	memset(out, 0, 4U * sizeof(*out));
}

unsigned
kwl_accent_as_is(
	struct kwl_server *server)
{
	(void)server;
	return 0U;
}

void
kwl_accent_done(
	struct kwl_server *server,
	unsigned previous)
{
	(void)server;
	(void)previous;
}

struct kwl_titlebar_model *
kwl_titlebar_of_surface(
	struct kwl_object *surface,
	struct kwl_object **titlebar)
{
	/* Only the test's window has a title bar. */
	if (surface != &test_window) {
		*titlebar = NULL;
		return NULL;
	}

	*titlebar = &test_titlebar;
	return &test_model;
}

const struct kwl_titlebar_control *
kwl_titlebar_control(
	const struct kwl_titlebar_state *state,
	uint32_t id)
{
	(void)state;
	if (id != test_control.id || test_control_gone != 0U)
		return NULL;
	return &test_control;
}

void
kwl_titlebar_send_text(
	struct kwl_object *titlebar,
	uint32_t id,
	const char *text,
	int done,
	uint32_t how)
{
	(void)titlebar;
	(void)id;
	if (test_line_bytes != NULL && !done) {
		test_lines_seen++;
		if (test_marked(test_line_bytes, test_line_made))
			test_secrets_left++;
		test_line_bytes = NULL;
	}
	(void)snprintf(test_text_last, sizeof(test_text_last), "%s", text);
	if (done) {
		test_text_done_count++;
		test_text_how = how;
		return;
	}
	test_text_count++;
}

void
kwl_ime_field_changed(
	struct kwl_server *server)
{
	(void)server;
}

void
kwl_key_ask_pressed(
	struct kwl_object *surface)
{
	(void)surface;
}

int
kwl_menu_keysym(
	uint32_t key,
	uint32_t seat_modifiers,
	uint32_t *keysym)
{
	(void)seat_modifiers;
	switch (key) {
	case FIELD_KEY_A:
		*keysym = 'a';
		return 1;
	case FIELD_KEY_C:
		*keysym = 'c';
		return 1;
	case FIELD_KEY_V:
		*keysym = 'v';
		return 1;
	case FIELD_KEY_X:
		*keysym = 'x';
		return 1;
	case FIELD_KEY_Z:
		*keysym = 'z';
		return 1;
	default:
		return 0;
	}
}

uint64_t
kwl_milliseconds(void)
{
	return test_now;
}

void
kwl_watch(
	struct kwl_server *server,
	int descriptor,
	short events)
{
	(void)server;
	(void)descriptor;
	(void)events;
	test_watches++;
}

void
kwl_timer_init(
	struct kwl_timer *timer,
	const char *name,
	kwl_timer_fire_fn *fire)
{
	memset(timer, 0, sizeof(*timer));
	timer->name = name;
	timer->fire = fire;
}

void
kwl_timer_set(
	struct kwl_server *server,
	struct kwl_timer *timer,
	uint64_t at_ms)
{
	(void)server;
	if (at_ms == UINT64_MAX) {
		if (test_timer == timer)
			test_timer = NULL;
		return;
	}
	test_timer = timer;
	test_timer_due = at_ms;
}

int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	(void)payload;
	(void)size;
	if (test_event_count < TEST_EVENTS) {
		test_events[test_event_count].client = (uint32_t)client->number;
		test_events[test_event_count].id = object;
		test_events[test_event_count].opcode = opcode;
		test_event_count++;
	}
	return 0;
}

/* A source's send keeps the writing end for the test to write as the source. */
int
kwl_emit_fd(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size,
	int descriptor)
{
	(void)kwl_emit(client, object, opcode, payload, size);
	if (test_send_count < TEST_SENDS) {
		test_sends[test_send_count] = descriptor;
		test_send_count++;
	}
	return 0;
}

struct kwl_object *
kwl_find(
	struct kwl_client *client,
	uint32_t id)
{
	struct kwl_object *object;

	for (object = client->objects; object != NULL; object = object->next) {
		if (object->id == id && !object->dead)
			return object;
	}
	return NULL;
}

struct kwl_object *
kwl_create_server(
	struct kwl_client *client,
	enum kwl_kind kind,
	uint32_t version)
{
	struct kwl_object *object;

	if (test_offer_count >= TEST_OFFERS)
		return NULL;
	object = &test_offers[test_offer_count];
	test_offer_count++;
	memset(object, 0, sizeof(*object));
	object->client = client;
	object->id = 0xff000000U + test_offer_count;
	object->kind = kind;
	object->version = version;
	return object;
}

int
kwl_take_fd(
	struct kwl_client *client)
{
	int descriptor;

	(void)client;
	descriptor = test_take;
	test_take = -1;
	return descriptor;
}

/* Runs the checks; exits 0 when all hold. */
int
main(
	int argc,
	char **argv)
{
	int saved;
	int log;

	if (argc != 2) {
		fprintf(stderr, "usage: %s LOG\n", argv[0]);
		return 2;
	}

	/* The log lines go to the file, without the texts (the default). */
	(void)unsetenv("KL_LOG_TEXT");
	(void)signal(SIGPIPE, SIG_IGN);
	fflush(stdout);
	saved = dup(1);
	log = open(argv[1], O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (log < 0 || saved < 0) {
		perror(argv[1]);
		return 2;
	}
	(void)dup2(log, 1);

	/* The scenarios. */
	test_setup();
	test_at_once();
	test_replace();
	test_stale();
	test_secret();
	test_limit();
	test_older();
	test_full();
	test_told();
	test_drawn();
	test_kana_caret();
	test_mixed();
	test_lock();
	test_locked_selections();
	test_slow();
	test_trickle();
	test_silent();
	test_replaced();
	test_ends();
	test_typed();
	test_enter();
	test_once();
	test_copy();
	test_cut();
	test_self();
	test_undo();
	test_lines();
	test_suggested();
	test_followed();
	test_wiped();
	test_tools();
	test_composed();
	test_pipe_guard();
	test_teardown();
	test_check(test_chunks_seen > 0U && test_blocks_seen > 0U && test_lines_seen > 0U, "wiped: the buffers were looked at");
	test_check(test_secrets_left == 0U, "wiped: no buffer keeps a text once it is used");

	/* The log of the whole run. */
	fflush(stdout);
	(void)dup2(saved, 1);
	(void)close(log);
	test_log(argv[1]);

	/* Succeeded when none failed. */
	printf("wayland-titlebar-clipboard: %u checks, %u failures\n", test_checks, test_failed);
	if (test_failed != 0U) {
		printf("wayland-titlebar-clipboard: FAIL\n");
		return 1;
	}
	printf("wayland-titlebar-clipboard: PASS\n");
	return 0;
}

/* Builds the server, the two clients, the window and its title bar. */
static void
test_setup(void)
{
	test_server.serial = TEST_SERVER_SERIAL;
	test_window_client.server = &test_server;
	test_window_client.number = 1U;
	test_app_client.server = &test_server;
	test_app_client.number = 2U;
	test_window_client.next = &test_app_client;
	test_server.clients = &test_window_client;

	test_window.client = &test_window_client;
	test_window.id = 10U;
	test_window.kind = KWL_SURFACE;
	test_window_device.client = &test_window_client;
	test_window_device.id = 11U;
	test_window_device.kind = KWL_DATA_DEVICE;
	test_window_device.version = 3U;
	test_window_device.next = &test_window_primary;
	test_window_primary.client = &test_window_client;
	test_window_primary.id = 12U;
	test_window_primary.kind = KWL_PRIMARY_DEVICE;
	test_window_primary.version = 1U;
	test_window_primary.next = &test_window;
	test_window_client.objects = &test_window_device;

	test_app_surface.client = &test_app_client;
	test_app_surface.id = 20U;
	test_app_surface.kind = KWL_SURFACE;
	test_app_device.client = &test_app_client;
	test_app_device.id = 21U;
	test_app_device.kind = KWL_DATA_DEVICE;
	test_app_device.version = 3U;
	test_app_device.next = &test_app_surface;
	test_app_client.objects = &test_app_device;

	test_other_surface.client = &test_app_client;
	test_other_surface.id = 22U;
	test_other_surface.kind = KWL_SURFACE;

	test_titlebar.client = &test_window_client;
	test_titlebar.version = 8U;
	test_model.shown.mode = KWL_TITLEBAR_CONTROLS;
	test_control.id = 5;
	test_control.role = KWL_CONTROL_SEARCH;
	test_control.enabled = 1;
	test_control.text = test_control_text;
	test_take = -1;
	test_server.focus = &test_window;
}

/* Ends the field and empties the clipboard, the selection and what was recorded. */
static void
test_reset(void)
{
	unsigned index;

	kwl_titlebar_forget(&test_server, &test_window);
	kwl_clipboard_history_clear(&test_server, "test");
	kwl_clipboard_offer_clear(&test_server);
	test_server.selection = NULL;
	test_server.selection_offered = 0U;
	test_server.locked = 0U;
	test_server.focus = &test_window;
	for (index = 0U; index < test_send_count; index++) {
		if (test_sends[index] >= 0)
			(void)close(test_sends[index]);
	}
	test_send_count = 0U;
	test_event_count = 0U;
	test_offer_count = 0U;
	test_control_gone = 0U;
	shell_titlebar.clip_key = 0U;
	test_text_count = 0U;
	test_text_done_count = 0U;
}

/*
 * The compositor's answer to a reader that closes its pipe: the guard puts a handler on SIGPIPE, the write fails
 * with EPIPE and only that paste ends; a signal ignored before stays ignored; a started program keeps its own setting.
 */
static void
test_pipe_guard(void)
{
	struct sigaction before;
	struct sigaction action;
	struct kwl_object *offer;
	unsigned char payload[64];
	const char *type;
	uint32_t length;
	char received[64];
	ssize_t wrote;
	size_t got;
	int status;
	int error;
	int pipes[2];
	unsigned spins;

	(void)sigaction(SIGPIPE, NULL, &before);

	/* The default setting becomes a handler that does nothing, with the calls restarted. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_DFL;
	(void)sigemptyset(&action.sa_mask);
	(void)sigaction(SIGPIPE, &action, NULL);
	error = kwl_clipboard_pipe_guard();
	test_check(error == 0, "pipe guard: carried out");
	(void)sigaction(SIGPIPE, NULL, &action);
	test_check(action.sa_handler != SIG_DFL && action.sa_handler != SIG_IGN, "pipe guard: a handler");
	test_check((action.sa_flags & SA_RESTART) != 0, "pipe guard: calls restart");

	/* A write into a pipe with no reader fails, and the process goes on. */
	if (action.sa_handler != SIG_DFL && pipe(pipes) == 0) {
		(void)close(pipes[0]);
		wrote = write(pipes[1], "x", 1U);
		test_check(wrote == -1 && errno == EPIPE, "pipe guard: EPIPE");
		(void)close(pipes[1]);
	}

	/* A started program gets the signal's default back. */
	status = test_child_pipe_status();
	test_check(WIFSIGNALED(status) && WTERMSIG(status) == SIGPIPE, "pipe guard: a child ends by SIGPIPE");

	/* A reader that closed its end: only that paste ends, and the next one arrives. */
	test_reset();
	(void)test_select("text/plain", NULL);
	test_field("https://MARK.example/");
	test_cursor(8, 12);
	test_key(FIELD_KEY_C, SEAT_CTRL);
	offer = test_last_offer(&test_window_client);
	test_check(offer != NULL, "pipe guard: the window is offered the selection");
	if (offer != NULL && action.sa_handler != SIG_DFL && pipe(pipes) == 0) {
		type = "text/plain;charset=utf-8";
		length = (uint32_t)strlen(type) + 1U;
		memset(payload, 0, sizeof(payload));
		memcpy(payload, &length, sizeof(length));
		memcpy(payload + 4, type, length);
		(void)close(pipes[0]);
		test_take = pipes[1];
		error = kwl_data_request(offer, TEST_OFFER_RECEIVE, payload, 4U + ((length + 3U) & ~3U));
		test_check(error == 0, "pipe guard: receive into a closed pipe carried out");
		for (spins = 0U; spins < 10U; spins++)
			test_pass();
		test_check(fcntl(pipes[1], F_GETFD) == -1 && errno == EBADF, "pipe guard: the write end is closed");
		got = test_receive(offer, received, sizeof(received));
		test_check(got == 4U && memcmp(received, "MARK", 4) == 0, "pipe guard: the next paste arrives");
	}

	/* An ignored signal stays ignored, and a started program inherits it. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_IGN;
	(void)sigemptyset(&action.sa_mask);
	(void)sigaction(SIGPIPE, &action, NULL);
	error = kwl_clipboard_pipe_guard();
	test_check(error == 0, "pipe guard: ignored, carried out");
	(void)sigaction(SIGPIPE, NULL, &action);
	test_check(action.sa_handler == SIG_IGN, "pipe guard: stays ignored");
	status = test_child_pipe_status();
	test_check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "pipe guard: a child goes on");

	(void)sigaction(SIGPIPE, &before, NULL);
}

/* The wait status of a shell that sends itself SIGPIPE and then exits 0. */
static int
test_child_pipe_status(void)
{
	pid_t child;
	pid_t waited;
	int status;

	child = fork();
	if (child == 0) {
		(void)execl("/bin/sh", "sh", "-c", "kill -PIPE $$; exit 0", (char *)NULL);
		_exit(127);
	}
	test_check(child > 0, "pipe guard: child started");
	status = 0;
	if (child > 0) {
		waited = waitpid(child, &status, 0);
		test_check(waited == child, "pipe guard: child reaped");
	}
	return status;
}

/* Frees what the run holds, so that the leak check sees what the compositor kept. */
static void
test_teardown(void)
{
	unsigned index;

	test_reset();
	for (index = 0U; index < test_source_count; index++)
		kwl_data_object_gone(&test_sources[index]);
}

/* The app sets a selection with one or two types (the history's read starts when it has a text type). */
static struct kwl_object *
test_select(
	const char *first,
	const char *second)
{
	struct kwl_object *source;
	uint32_t payload[2];
	unsigned count;
	int error;

	if (test_source_count >= TEST_SOURCES)
		exit(2);
	source = &test_sources[test_source_count];
	test_source_count++;
	memset(source, 0, sizeof(*source));
	source->client = &test_app_client;
	source->id = 100U + test_source_count;
	source->kind = KWL_DATA_SOURCE;
	source->version = 3U;

	/* Its types, as data.c keeps them. */
	count = 0U;
	source->mime_types = calloc(2, sizeof(char *));
	source->mime_types[count++] = strdup(first);
	if (second != NULL)
		source->mime_types[count++] = strdup(second);
	source->mime_count = count;
	source->next = test_app_client.objects;
	test_app_client.objects = source;

	/* The app has the keyboard while it copies, then the window has it again. */
	payload[0] = source->id;
	payload[1] = TEST_SERIAL;
	test_server.focus = &test_app_surface;
	error = kwl_data_request(&test_app_device, TEST_SET_SELECTION, (const unsigned char *)payload, sizeof(payload));
	test_server.focus = &test_window;
	test_check(error == 0 && test_server.selection == source, "selection set");
	return source;
}

/* The app copies a text and writes it to the history's read; returns the descriptor count after. */
static int
test_select_text(
	const char *text)
{
	(void)test_select("text/plain;charset=utf-8", NULL);
	test_answer(test_sends[test_send_count - 1U], text);
	return (int)test_send_count;
}

/* The source writes some bytes (nonblocking; a full pipe is passed on). */
static void
test_feed(
	int descriptor,
	const char *text,
	size_t length)
{
	size_t done;
	ssize_t written;
	unsigned spins;

	(void)fcntl(descriptor, F_SETFL, O_NONBLOCK);
	done = 0U;
	spins = 0U;
	while (done < length && spins < 1000U) {
		written = write(descriptor, text + done, length - done);
		if (written > 0) {
			done += (size_t)written;
			continue;
		}
		if (errno != EAGAIN)
			return;
		test_pass();
		spins++;
	}
}

/* The source writes a whole text and ends, and the compositor takes a pass. */
static void
test_answer(
	int descriptor,
	const char *text)
{
	unsigned index;

	test_feed(descriptor, text, strlen(text));
	(void)close(descriptor);
	for (index = 0U; index < test_send_count; index++) {
		if (test_sends[index] == descriptor)
			test_sends[index] = -1;
	}
	test_pass();
}

/* One pass of the event loop: the timer when due, then the clipboard's pipes. */
static void
test_pass(void)
{
	struct kwl_timer *timer;

	if (test_timer != NULL && test_timer_due <= test_now) {
		timer = test_timer;
		test_timer = NULL;
		timer->fire(&test_server, timer);
	}
	kwl_clipboard_poll(&test_server);
}

/* The clock moves on, and the compositor takes a pass. */
static void
test_advance(
	uint64_t milliseconds)
{
	test_now += milliseconds;
	test_pass();
}

/* Gives the field the keyboard with a text, the cursor at its end and nothing selected. */
static void
test_field(
	const char *text)
{
	(void)snprintf(test_control_text, sizeof(test_control_text), "%s", text);
	test_control_gone = 0U;
	test_server.focus = &test_window;
	shell_focus(&test_server, &test_window, &test_control, 0U, 0U);
	test_cursor(strlen(text), strlen(text));
	test_text_count = 0U;
	test_text_done_count = 0U;
}

/* Puts the selection's two ends. */
static void
test_cursor(
	size_t anchor,
	size_t cursor)
{
	shell_titlebar.field.anchor = anchor;
	shell_titlebar.field.cursor = cursor;
}

/* A key's press with modifiers, as seat.c gives it. */
static void
test_press(
	uint32_t key,
	uint32_t modifiers)
{
	test_server.modifiers = modifiers;
	(void)kwl_titlebar_key(&test_server, key, 1U);
}

/* A key's release: seat.c tells kwl_titlebar_key_released first. */
static void
test_release(
	uint32_t key,
	uint32_t modifiers)
{
	test_server.modifiers = modifiers;
	kwl_titlebar_key_released(key);
	(void)kwl_titlebar_key(&test_server, key, 0U);
}

/* A key pressed and released. */
static void
test_key(
	uint32_t key,
	uint32_t modifiers)
{
	test_press(key, modifiers);
	test_release(key, modifiers);
}

/* Counts a check, and says which one failed. */
static void
test_check(
	int condition,
	const char *name)
{
	test_checks++;
	if (condition)
		return;
	test_failed++;
	fprintf(stderr, "FAIL %s\n", name);
}

/* Compares the field's text and selection with what they should be. */
static void
test_expect(
	const char *name,
	const char *text,
	size_t anchor,
	size_t cursor)
{
	const struct shell_field *field;
	int same;

	field = &shell_titlebar.field;
	same = strcmp(field->text, text) == 0 && field->length == strlen(text) && field->anchor == anchor && field->cursor == cursor;
	test_check(same, name);
	if (!same)
		fprintf(stderr, "  got [%s] length=%zu anchor=%zu cursor=%zu\n", field->text, field->length, field->anchor, field->cursor);
}

/* Tells whether the reading end of a pipe is closed (a write then fails). */
static int
test_closed(
	int descriptor)
{
	ssize_t written;

	if (descriptor < 0)
		return 0;
	written = write(descriptor, "z", 1U);
	return written < 0 && errno == EPIPE;
}

/* Tells whether an event went to a client's object. */
static int
test_emitted(
	const struct kwl_client *client,
	uint32_t id,
	uint32_t opcode)
{
	unsigned index;

	for (index = 0U; index < test_event_count; index++) {
		if (test_events[index].client == client->number && test_events[index].id == id && test_events[index].opcode == opcode)
			return 1;
	}
	return 0;
}

/* The newest offer made to a client. */
static struct kwl_object *
test_last_offer(
	const struct kwl_client *client)
{
	unsigned index;

	for (index = test_offer_count; index > 0U; index--) {
		if (test_offers[index - 1U].client == client)
			return &test_offers[index - 1U];
	}
	return NULL;
}

/* A client reads an offer's text through a pipe; returns the bytes read. */
static size_t
test_receive(
	struct kwl_object *offer,
	char *into,
	size_t room)
{
	unsigned char payload[64];
	const char *type;
	uint32_t length;
	size_t done;
	ssize_t got;
	int pipes[2];
	int error;
	unsigned spins;

	if (offer == NULL || pipe(pipes) != 0)
		return 0U;
	type = "text/plain;charset=utf-8";
	length = (uint32_t)strlen(type) + 1U;
	memset(payload, 0, sizeof(payload));
	memcpy(payload, &length, sizeof(length));
	memcpy(payload + 4, type, length);
	test_take = pipes[1];
	error = kwl_data_request(offer, TEST_OFFER_RECEIVE, payload, 4U + ((length + 3U) & ~3U));
	test_check(error == 0, "receive carried out");

	(void)fcntl(pipes[0], F_SETFL, O_NONBLOCK);
	done = 0U;
	for (spins = 0U; spins < 100U; spins++) {
		test_pass();
		got = read(pipes[0], into + done, room - done);
		if (got == 0)
			break;
		if (got > 0)
			done += (size_t)got;
	}
	(void)close(pipes[0]);
	return done;
}

/* Fills a text with one byte and a NUL. */
static void
test_fill(
	char *text,
	size_t length,
	char byte)
{
	memset(text, byte, length);
	text[length] = '\0';
}

/* A selection the history has read is pasted at once. */
static void
test_at_once(void)
{
	int sends;

	test_reset();
	sends = test_select_text("https://a.example/MARK");
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("at once", "https://a.example/MARK", 22, 22);
	test_check((int)test_send_count == sends, "at once: no second read from the source");
	test_check(test_text_count == 1U, "at once: the client hears the text once");
	test_check(strcmp(test_text_last, "https://a.example/MARK") == 0, "at once: the client's text");
}

/* The pasted text replaces the selection, or goes in at the cursor. */
static void
test_replace(void)
{
	test_reset();
	(void)test_select_text("XY");

	test_field("abcdef");
	test_cursor(0, 6);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("replace all", "XY", 2, 2);

	test_field("abcdef");
	test_cursor(2, 4);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("replace middle", "abXYef", 4, 4);

	test_field("abcdef");
	test_cursor(4, 2);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("replace backwards", "abXYef", 4, 4);

	test_field("abcdef");
	test_cursor(3, 3);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("insert", "abcXYdef", 5, 5);
}

/* The history's first item is not the selection's text when the new selection has none. */
static void
test_stale(void)
{
	unsigned sends;

	test_reset();
	(void)test_select_text("old");
	(void)test_select("image/png", NULL);
	sends = test_send_count;
	test_field("abc");
	test_cursor(0, 3);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("stale history", "abc", 0, 3);
	test_check(test_send_count == sends, "stale history: nothing read");
	test_check(test_text_count == 0U, "stale history: nothing told");

	/* A selection whose history read has not ended is read through the field's own pipe. */
	test_reset();
	(void)test_select_text("old");
	(void)test_select("text/plain", NULL);
	sends = test_send_count;
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_check(test_send_count == sends + 1U, "unread selection: a read of its own");
	test_expect("unread selection: waits", "", 0, 0);
	test_answer(test_sends[sends], "new");
	test_expect("unread selection: the new text", "new", 3, 3);
}

/* A secret selection stays out of the history and is pasted through the field's own pipe. */
static void
test_secret(void)
{
	unsigned sends;
	unsigned count;

	test_reset();
	count = kwl_clipboard_history_count(&test_server);
	(void)test_select("text/plain;charset=utf-8", "x-kde-passwordManagerHint");
	sends = test_send_count;
	test_check(sends == 0U, "secret: not read by the history");
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_check(test_send_count == 1U, "secret: the field reads it");
	test_answer(test_sends[0], "hunterMARK");
	test_expect("secret pasted", "hunterMARK", 10, 10);
	test_check(kwl_clipboard_history_count(&test_server) == count, "secret: history unchanged");
}

/* A paste that would make the field longer than it holds changes nothing. */
static void
test_limit(void)
{
	static char big[TEST_BIG + 1U];
	static char expected[KWL_TITLEBAR_TEXT_MAX + 2U];
	unsigned sends;
	int descriptor;

	/* 8191 bytes fit an empty field, 8192 do not. */
	test_reset();
	test_fill(big, KWL_TITLEBAR_TEXT_MAX, 'a');
	(void)test_select_text(big);
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("8191 fits", big, 8191, 8191);
	test_check(strcmp(test_text_last, big) == 0, "8191: the client hears it whole");

	test_reset();
	test_fill(big, KWL_TITLEBAR_TEXT_MAX + 1U, 'a');
	(void)test_select_text(big);
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("8192 does not", "", 0, 0);
	test_check(test_text_count == 0U, "8192: nothing told");

	/* The length after the selection is replaced counts: 8168 - 10 + 33 is 8191, + 34 is 8192. */
	test_reset();
	test_fill(big, 33U, 'b');
	(void)test_select_text(big);
	test_fill(expected, KWL_TITLEBAR_TEXT_MAX - 23U, 'a');
	test_field(expected);
	test_cursor(100, 110);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_check(shell_titlebar.field.length == KWL_TITLEBAR_TEXT_MAX, "replaced selection: exactly 8191");

	test_reset();
	test_fill(big, 34U, 'b');
	(void)test_select_text(big);
	test_field(expected);
	test_cursor(100, 110);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("replaced selection: 8192 changes nothing", expected, 100, 110);
	test_check(test_text_count == 0U, "replaced selection: nothing told");

	/* A three-byte character that does not fit is not cut. */
	test_reset();
	(void)test_select_text("\xe3\x81\x82");
	test_fill(expected, KWL_TITLEBAR_TEXT_MAX - 2U, 'a');
	test_field(expected);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("three bytes over", expected, 8189, 8189);
	test_fill(expected, KWL_TITLEBAR_TEXT_MAX - 3U, 'a');
	test_field(expected);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_check(shell_titlebar.field.length == KWL_TITLEBAR_TEXT_MAX, "three bytes fit");

	/* A line break at the end is left out, so 8191 bytes and it fit. */
	test_reset();
	test_fill(big, KWL_TITLEBAR_TEXT_MAX, 'a');
	big[KWL_TITLEBAR_TEXT_MAX] = '\n';
	big[KWL_TITLEBAR_TEXT_MAX + 1U] = '\0';
	(void)test_select_text(big);
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_check(shell_titlebar.field.length == KWL_TITLEBAR_TEXT_MAX, "8191 and a newline fit");

	/* A selection too large for the clipboard is not put in, and its pipe is closed. */
	test_reset();
	test_fill(big, TEST_BIG, 'a');
	(void)test_select("text/plain", NULL);
	(void)close(test_sends[0]);
	test_sends[0] = -1;
	test_pass();
	test_field("keep");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	sends = test_send_count;
	test_check(sends == 2U, "70 KiB: the field's read");
	descriptor = test_sends[1];
	test_feed(descriptor, big, TEST_BIG);
	test_pass();
	test_check(test_closed(descriptor), "70 KiB: the pipe is closed");
	test_expect("70 KiB: nothing put in", "keep", 4, 4);
	test_check(shell_titlebar.paste.waiting == 0U, "70 KiB: no longer waiting");

	/* Typing while waiting can push the text over the limit: the typed stays, nothing is pasted, Enter submits nothing. */
	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_fill(expected, KWL_TITLEBAR_TEXT_MAX - 3U, 'a');
	test_field(expected);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_X, 0U);
	test_key(FIELD_KEY_ENTER, 0U);
	test_answer(test_sends[0], "bbb");
	expected[KWL_TITLEBAR_TEXT_MAX - 3U] = 'x';
	expected[KWL_TITLEBAR_TEXT_MAX - 2U] = '\0';
	test_expect("over after typing", expected, 8189, 8189);
	test_check(test_text_done_count == 0U, "over after typing: not submitted");
}

/* The field of a client older than version 8 holds 1023 bytes: a longer paste changes nothing, and a longer text is cut. */
static void
test_older(void)
{
	static char big[KWL_TITLEBAR_TEXT_MAX + 1U];

	test_titlebar.version = 7U;
	test_reset();
	test_fill(big, KWL_TITLEBAR_TEXT_OLD_MAX, 'a');
	(void)test_select_text(big);
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("version 7: 1023 fits", big, 1023, 1023);
	test_key(FIELD_KEY_X, 0U);
	test_check(shell_titlebar.field.length == 1023U, "version 7: a typed character does not fit");

	test_reset();
	test_fill(big, KWL_TITLEBAR_TEXT_OLD_MAX + 1U, 'a');
	(void)test_select_text(big);
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("version 7: 1024 does not", "", 0, 0);

	test_reset();
	test_fill(big, 2000U, 'a');
	test_field(big);
	test_check(shell_titlebar.field.length == 1023U, "version 7: the client's text is cut at 1023");
	test_titlebar.version = 8U;
}

/* A full field takes neither a long commit of the input method over a selection nor a typed character. */
static void
test_full(void)
{
	static char full[KWL_TITLEBAR_TEXT_MAX + 1U];

	test_reset();
	test_fill(full, KWL_TITLEBAR_TEXT_MAX, 'a');
	test_field(full);
	test_cursor(10, 20);
	kwl_titlebar_field_input(&test_server, NULL, 0, 0, "bbbbbbbbbbb", 0U, 0U);
	test_expect("full: a longer commit changes nothing", full, 10, 20);

	/* A commit of the selection's length fits. */
	kwl_titlebar_field_input(&test_server, NULL, 0, 0, "bbbbbbbbbb", 0U, 0U);
	test_check(shell_titlebar.field.length == KWL_TITLEBAR_TEXT_MAX && shell_titlebar.field.cursor == 20U, "full: a commit that fits goes in");

	test_field(full);
	test_key(FIELD_KEY_X, 0U);
	test_expect("full: a typed character changes nothing", full, 8191, 8191);
}

/* The input method is told a window of at most 4000 bytes around the cursor, cut between characters. */
static void
test_told(void)
{
	static char text[KWL_TITLEBAR_TEXT_MAX + 1U];
	size_t which;

	/* Letters. */
	for (which = 0U; which < KWL_TITLEBAR_TEXT_MAX; which++)
		text[which] = (char)('a' + which % 26U);
	text[KWL_TITLEBAR_TEXT_MAX] = '\0';
	test_told_one("told: the head", text, 0U, 0U);
	test_told_one("told: the middle", text, 4096U, 4100U);
	test_told_one("told: the end", text, KWL_TITLEBAR_TEXT_MAX, 10U);

	/* Characters of three bytes. */
	for (which = 0U; which + 3U <= KWL_TITLEBAR_TEXT_MAX - 1U; which += 3U)
		memcpy(text + which, "\xe3\x81\x82", 3U);
	text[which] = '\0';
	test_told_one("told: three bytes, the head", text, 0U, which);
	test_told_one("told: three bytes, the middle", text, 4095U, 4092U);
	test_told_one("told: three bytes, the end", text, which, 0U);
}

/* One field's text with a cursor and an anchor, and what the input method is told of it. */
static void
test_told_one(
	const char *name,
	const char *text,
	size_t cursor,
	size_t anchor)
{
	char told[4001];
	int32_t rectangle[4];
	int32_t told_cursor;
	int32_t told_anchor;
	size_t length;
	size_t start;
	int state;
	int good;

	test_reset();
	test_field(text);
	test_cursor(anchor, cursor);
	state = kwl_titlebar_field_state(&test_server, told, sizeof(told), &told_cursor, &told_anchor, rectangle);
	test_check(state == 1, name);
	if (state != 1)
		return;

	/* The window is where the cursor says, whole characters, and holds the cursor's text and the anchor. */
	length = strlen(told);
	start = shell_titlebar.field.cursor - (size_t)told_cursor;
	good = length <= 4000U && (size_t)told_cursor <= length && told_anchor >= 0 && (size_t)told_anchor <= length;
	good = good && strncmp(told, shell_titlebar.field.text + start, length) == 0;
	good = good && ((unsigned char)shell_titlebar.field.text[start] & 0xc0U) != 0x80U;
	good = good && ((unsigned char)shell_titlebar.field.text[start + length] & 0xc0U) != 0x80U;
	good = good && length >= 3990U;
	test_check(good, name);
}

/* A full field with a full preedit is drawn whole in a wide box, and in a narrow one around the cursor. */
static void
test_drawn(void)
{
	static char full[KWL_TITLEBAR_TEXT_MAX + 1U];
	static const float ink[4] = { 0.0f, 0.0f, 0.0f, 1.0f };

	test_reset();
	test_fill(full, KWL_TITLEBAR_TEXT_MAX, 'a');
	test_field(full);
	test_cursor(100, 4000);
	test_fill(shell_titlebar.field.preedit, FIELD_PREEDIT_MAX, 'p');
	ka_compose_range_of(shell_titlebar.field.preedit, strlen(shell_titlebar.field.preedit), 500, 500, &shell_titlebar.field.preedit_range);

	test_drawn_length = 0U;
	shell_draw_field_text(&test_server, NULL, 0, 20, 1 << 20, ink, 1.0f);
	test_check(test_drawn_length == KWL_TITLEBAR_TEXT_MAX + FIELD_PREEDIT_MAX, "drawn: the whole text and the preedit");
	test_check(test_drawn_text[4000] == 'p' && test_drawn_text[4000U + FIELD_PREEDIT_MAX] == 'a', "drawn: the preedit at the cursor");

	/* A preedit wider than the box: the text before it scrolls away, and of it only the 100 characters that fit 700 pixels are shown. */
	test_drawn_length = 0U;
	shell_draw_field_text(&test_server, NULL, 0, 20, 700, ink, 1.0f);
	test_check(test_drawn_length == 100U && test_drawn_text[0] == 'p' && test_drawn_text[99] == 'p' && shell_titlebar.field.scroll == 4000U, "drawn: a narrow box with a long preedit");

	/* A short one: a part of the text around the cursor. */
	test_fill(shell_titlebar.field.preedit, 20U, 'p');
	ka_compose_range_of(shell_titlebar.field.preedit, strlen(shell_titlebar.field.preedit), 10, 10, &shell_titlebar.field.preedit_range);
	test_drawn_length = 0U;
	shell_draw_field_text(&test_server, NULL, 0, 20, 700, ink, 1.0f);
	test_check(test_drawn_length < 1200U && shell_titlebar.field.scroll <= 4000U, "drawn: a narrow box shows a part");
}

/* In kana input the field's cursor is a block over the next character, or one em at the end; else a bar. */
static void
test_kana_caret(void)
{
	static struct kwl_ime ime;
	static const float ink[4] = { 0.1f, 0.1f, 0.1f, 1.0f };

	test_reset();
	test_field("abc");
	test_cursor(1U, 1U);
	ime.field_mode = KWL_IME_MODE_KANA;
	test_server.ime = &ime;

	/* Before "b": a 7 pixel block at 100 + 7, "b" again inside it in white. */
	test_cursors = 0U;
	shell_draw_field_text(&test_server, NULL, 100, 20, 700, ink, 1.0f);
	test_check(test_cursors == 1U && test_cursor_x == 107 && test_cursor_width == 7, "kana: the block over the next character");
	test_check(test_text_x == 107 && test_text_white, "kana: the character in the ink's opposite");

	/* At the end: one em (14 pixels), nothing redrawn. */
	test_cursor(3U, 3U);
	shell_draw_field_text(&test_server, NULL, 100, 20, 700, ink, 1.0f);
	test_check(test_cursor_x == 121 && test_cursor_width == 14 && test_text_x == 100, "kana: one em at the end");

	/* A field narrower than the block: the text scrolls so that the block stays within it. */
	shell_draw_field_text(&test_server, NULL, 100, 20, 10, ink, 1.0f);
	test_check(test_cursor_x + test_cursor_width <= 110 && test_cursor_width > 1, "kana: within a narrow field");

	/* A selection and direct input keep the bar. */
	test_cursor(1U, 3U);
	test_cursors = 0U;
	shell_draw_field_text(&test_server, NULL, 100, 20, 700, ink, 1.0f);
	test_check(test_cursors == 1U && test_cursor_width == 1, "kana: a selection keeps the bar");
	test_cursor(1U, 1U);
	memcpy(shell_titlebar.field.preedit, "p", 2U);
	ka_compose_range_of(shell_titlebar.field.preedit, 1U, 1, 1, &shell_titlebar.field.preedit_range);
	test_cursor_width = 0;
	shell_draw_field_text(&test_server, NULL, 100, 20, 700, ink, 1.0f);
	test_check(test_cursor_x == 114 && test_cursor_width == 7, "kana: composing, the block after the composed text");
	test_check(test_text_x == 114 && test_text_white, "kana: composing, the next character again in it");

	/* The cursor inside the composed text: the block over its character (the one after the cursor). */
	memcpy(shell_titlebar.field.preedit, "pq", 3U);
	ka_compose_range_of(shell_titlebar.field.preedit, 2U, 1, 1, &shell_titlebar.field.preedit_range);
	test_cursor_width = 0;
	test_cursors = 0U;
	shell_draw_field_text(&test_server, NULL, 100, 20, 700, ink, 1.0f);
	test_check(test_cursors == 1U && test_cursor_x == 114 && test_cursor_width == 7, "kana: inside, the block over the composed character");
	shell_titlebar.field.preedit[0] = '\0';
	ime.field_mode = KWL_IME_MODE_DIRECT;
	shell_draw_field_text(&test_server, NULL, 100, 20, 700, ink, 1.0f);
	test_check(test_cursor_x == 107 && test_cursor_width == 1, "kana: direct input keeps the bar");
	test_server.ime = NULL;
}

/* The byte offset of a text's character by number (the end for the count of its characters). */
static size_t
test_byte(
	const char *text,
	unsigned number)
{
	size_t offset;

	offset = 0U;
	for (; number != 0U && text[offset] != '\0'; number--) {
		offset++;
		while (((unsigned char)text[offset] & 0xc0U) == 0x80U)
			offset++;
	}
	return offset;
}

/* In Hebrew and Arabic text the caret, the selection's grounds and a click follow the order the characters are drawn in. */
static void
test_mixed(void)
{
	static const char both[] = "abc אבג def كتاب ghi";
	static const int places[] = {
		0, 7, 14, 21, 28, 42, 35, 49, 56, 63, 70, 77, 84, 105, 98, 91, 112, 119, 126, 133, 140
	};
	static const float ink[4] = { 0.1f, 0.1f, 0.1f, 1.0f };
	char name[64];
	unsigned number;
	size_t byte;

	/* The caret before each character and after the last, and a click on it. */
	test_reset();
	test_field(both);
	for (number = 0; number < 21U; number++) {
		byte = test_byte(both, number);
		test_cursor(byte, byte);
		test_cursors = 0U;
		shell_draw_field_text(&test_server, NULL, 0, 20, 700, ink, 1.0f);
		(void)snprintf(name, sizeof(name), "mixed: the caret before character %u (%d)", number, test_cursor_x);
		test_check(test_cursors == 1U && test_cursor_x == places[number], name);
		(void)snprintf(name, sizeof(name), "mixed: a click at %d", places[number]);
		test_check(shell_field_at(&test_server, 0, places[number]) == byte, name);
	}

	/* "c", the space and the first Hebrew letter selected: two grounds, none on the other letters. */
	test_cursor(test_byte(both, 2U), test_byte(both, 5U));
	test_grounds = 0U;
	shell_draw_field_text(&test_server, NULL, 0, 20, 700, ink, 1.0f);
	test_check(test_grounds == 2U && test_ground_x[0] == 14 && test_ground_width[0] == 14 &&
	    test_ground_x[1] == 42 && test_ground_width[1] == 7, "mixed: the selection's two grounds");

	/* All Hebrew: the line's start is the right end, and a click past an end takes the place seen there. */
	test_field("אבג");
	for (number = 0; number < 4U; number++) {
		byte = test_byte("אבג", number);
		test_cursor(byte, byte);
		test_cursors = 0U;
		shell_draw_field_text(&test_server, NULL, 0, 20, 700, ink, 1.0f);
		(void)snprintf(name, sizeof(name), "mixed: Hebrew, the caret before character %u (%d)", number, test_cursor_x);
		test_check(test_cursors == 1U && test_cursor_x == 21 - (int)number * 7, name);
	}
	test_check(shell_field_at(&test_server, 0, -5) == test_byte("אבג", 3U), "mixed: Hebrew, a click left of the text");
	test_check(shell_field_at(&test_server, 0, 50) == 0U, "mixed: Hebrew, a click right of the text");

	/* Without right-to-left text, as before. */
	test_field("abc");
	for (number = 0; number < 4U; number++) {
		test_cursor(number, number);
		test_cursors = 0U;
		shell_draw_field_text(&test_server, NULL, 0, 20, 700, ink, 1.0f);
		test_check(test_cursors == 1U && test_cursor_x == (int)number * 7, "mixed: Latin, the caret");
	}
	test_check(shell_field_at(&test_server, 0, -5) == 0U, "mixed: Latin, a click left of the text");
}

/* The lock screen empties the history but keeps the compositor's selection; Log Out wipes it. */
static void
test_lock(void)
{
	struct kwl_object *offer;
	char received[64];
	size_t length;
	unsigned sends;

	/* An app's selection is read again from the app after a lock. */
	test_reset();
	sends = (unsigned)test_select_text("keptMARK");
	kwl_clipboard_history_clear(&test_server, "lock");
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_check(test_send_count == sends + 1U, "lock: read from the source again");
	test_answer(test_sends[sends], "keptMARK");
	test_expect("lock: pasted", "keptMARK", 8, 8);

	/* The field's own copy stays over a lock. */
	test_reset();
	test_field("copiedMARK");
	test_cursor(0, 10);
	test_key(FIELD_KEY_C, SEAT_CTRL);
	offer = test_last_offer(&test_window_client);
	kwl_clipboard_history_clear(&test_server, "lock");
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("lock: the copy is still pasted", "copiedMARK", 10, 10);
	test_check(test_send_count == 0U, "lock: without a source");

	/* A lock screen takes no paste. */
	test_field("");
	test_server.locked = 1U;
	shell_field_edit(&test_server, KWL_EDIT_PASTE);
	test_expect("locked: nothing", "", 0, 0);
	test_server.locked = 0U;

	/* Log Out wipes it: the field gets nothing, and an old offer reads nothing. */
	kwl_clipboard_offer_clear(&test_server);
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("log out: nothing", "", 0, 0);
	length = test_receive(offer, received, sizeof(received));
	test_check(length == 0U, "log out: an old offer reads nothing");

	/* While locked, a client that gets the keyboard reads nothing; after the unlock the same offer reads it. */
	test_reset();
	test_field("MARKlocked");
	test_cursor(0, 10);
	test_key(FIELD_KEY_C, SEAT_CTRL);
	kwl_clipboard_history_clear(&test_server, "lock");
	test_server.locked = 1U;
	test_server.focus = &test_app_surface;
	test_server.selection_client = 0U;
	kwl_data_focus(&test_server, &test_app_surface);
	offer = test_last_offer(&test_app_client);
	length = test_receive(offer, received, sizeof(received));
	test_check(offer != NULL && length == 0U, "locked: a new focus reads nothing of the copy");
	test_server.locked = 0U;
	length = test_receive(offer, received, sizeof(received));
	test_check(length == 10U && memcmp(received, "MARKlocked", 10) == 0, "unlocked: the same offer reads the copy");

	/* A stale compositor text (another selection since) goes with the lock. */
	test_reset();
	test_field("staleMARK");
	test_cursor(0, 9);
	test_key(FIELD_KEY_C, SEAT_CTRL);
	offer = test_last_offer(&test_window_client);
	(void)test_select_text("app");
	kwl_clipboard_history_clear(&test_server, "lock");
	length = test_receive(offer, received, sizeof(received));
	test_check(length == 0U, "lock: a text no longer offered is wiped");
}

/*
 * While the screen is locked, a client that gets the keyboard reads neither
 * an application's selection nor its primary selection; a drag's data still
 * goes to where it was dropped.
 */
static void
test_locked_selections(void)
{
	struct kwl_object *source;
	struct kwl_object *offer;
	unsigned char payload[64];
	char received[64];
	uint32_t length;
	unsigned sends;
	size_t got;
	const char *type;
	int pipes[2];
	int error;

	test_reset();
	source = test_select("text/plain;charset=utf-8", "x-kde-passwordManagerHint");
	test_server.locked = 1U;
	test_server.selection_client = 0U;
	kwl_data_focus(&test_server, &test_window);
	offer = test_last_offer(&test_window_client);
	sends = test_send_count;
	got = test_receive(offer, received, sizeof(received));
	test_check(offer != NULL && got == 0U && test_send_count == sends, "locked: the application's selection is not read");
	test_server.locked = 0U;
	(void)test_receive(offer, received, sizeof(received));
	test_check(test_send_count == sends + 1U, "unlocked: the same offer asks the source");

	/* The primary selection, the same way (its offer's receive is the request 0). */
	test_reset();
	source = test_select("text/plain;charset=utf-8", NULL);
	test_server.primary = source;
	test_server.primary_client = 0U;
	test_server.locked = 1U;
	kwl_primary_focus(&test_server, &test_window);
	offer = test_last_offer(&test_window_client);
	type = "text/plain;charset=utf-8";
	length = (uint32_t)strlen(type) + 1U;
	memset(payload, 0, sizeof(payload));
	memcpy(payload, &length, sizeof(length));
	memcpy(payload + 4, type, length);
	sends = test_send_count;
	error = pipe(pipes);
	test_check(error == 0 && offer != NULL && offer->kind == KWL_PRIMARY_OFFER, "primary: offered");
	(void)fcntl(pipes[0], F_SETFL, O_NONBLOCK);
	test_take = pipes[1];
	error = kwl_primary_request(offer, 0U, payload, 4U + ((length + 3U) & ~3U));
	test_check(error == 0 && test_send_count == sends, "locked: the primary selection is not read");
	got = (size_t)read(pipes[0], received, sizeof(received));
	test_check(got == 0U, "locked: the primary reader sees the end");
	(void)close(pipes[0]);
	test_server.locked = 0U;
	error = pipe(pipes);
	test_take = pipes[1];
	error = kwl_primary_request(offer, 0U, payload, 4U + ((length + 3U) & ~3U));
	test_check(error == 0 && test_send_count == sends + 1U, "unlocked: the primary source is asked");
	(void)close(pipes[0]);
	test_server.primary = NULL;

	/* A drag's offer, dropped on, is not the clipboard's. */
	test_reset();
	source = test_select("text/plain;charset=utf-8", NULL);
	offer = kwl_create_server(&test_window_client, KWL_DATA_OFFER, 3U);
	offer->data_source = source;
	offer->dnd_offer = 1;
	offer->dnd_dropped = 1;
	test_server.locked = 1U;
	sends = test_send_count;
	(void)test_receive(offer, received, sizeof(received));
	test_check(test_send_count == sends + 1U, "locked: a drop's data still goes");
	test_server.locked = 0U;
}

/* A source that writes in parts: the field takes it once, at the end. */
static void
test_slow(void)
{
	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("abc");
	test_watches = 0U;
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_check(shell_titlebar.paste.waiting == 1U, "slow: waits");
	test_feed(test_sends[0], "half", 4U);
	test_pass();
	test_expect("slow: nothing yet", "abc", 3, 3);
	test_check(test_watches >= 1U, "slow: the pipe is watched");
	test_check(test_text_count == 0U, "slow: nothing told yet");
	test_answer(test_sends[0], "rest");
	test_expect("slow: all of it", "abchalfrest", 11, 11);
	test_check(test_text_count == 1U, "slow: told once");
}

/* A text that takes more reads than one pass makes: the next pass goes on, and the paste and its Enter come through. */
static void
test_trickle(void)
{
	static char text[101];

	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_ENTER, 0U);
	test_fill(text, 100U, 'c');
	test_read_most = 1U;
	test_watches = 0U;
	test_answer(test_sends[0], text);
	test_check(shell_titlebar.paste.waiting == 1U, "trickle: one pass does not read it all");
	test_check(test_watches >= 1U, "trickle: the pipe is watched for the next pass");
	test_check(test_text_done_count == 0U, "trickle: not submitted yet");
	test_pass();
	test_read_most = 0U;
	test_check(shell_titlebar.paste.waiting == 0U, "trickle: read by the next pass");
	test_check(test_text_done_count == 1U && strcmp(test_text_last, text) == 0, "trickle: submitted with all of it");
}

/* A suggestion chosen while a paste waits gives the paste up. */
static void
test_suggested(void)
{
	static const char *const strings[] = { "label", "chosen" };

	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("abc");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	kwl_titlebar_suggestions(&test_server, &test_titlebar, test_control.id, strings, 1U);
	test_key(FIELD_KEY_DOWN, 0U);
	test_key(FIELD_KEY_ENTER, 0U);
	test_expect("suggestion chosen", "chosen", 6, 6);
	test_check(shell_titlebar.paste.waiting == 0U, "suggestion: no longer waiting");
	test_check(test_closed(test_sends[0]), "suggestion: the pipe is closed");
	test_answer(test_sends[0], "late");
	test_expect("suggestion: nothing pasted", "chosen", 6, 6);
}

/* What the input method composes in the field is kept when the field ends, as a commit would keep it. */
static void
test_composed(void)
{
	static const char *const strings[] = { "label", "chosen" };
	static char kana[1201];
	unsigned index;

	/* A composed text longer than 1023 bytes. */
	for (index = 0U; index < 400U; index++)
		memcpy(kana + 3U * index, "\xe3\x81\x82", 3U);
	kana[1200] = '\0';

	/* Left: all of it goes in at the cursor, and the client hears it. */
	test_reset();
	test_field("ab");
	kwl_titlebar_field_input(&test_server, kana, 1200, 1200, NULL, 0U, 0U);
	test_check(strlen(shell_titlebar.field.preedit) == 1200U, "composed: a long preedit is kept whole");
	shell_field_done(&test_server, KWL_TEXT_LEFT);
	test_check(strlen(test_text_last) == 1202U && strncmp(test_text_last, "ab", 2) == 0 && test_text_done_count == 1U && test_text_how == KWL_TEXT_LEFT, "composed: left keeps all of it");

	/* Submitted: in the text, in place of the selection. */
	test_reset();
	test_field("ab");
	test_cursor(0U, 2U);
	kwl_titlebar_field_input(&test_server, "kana", 4, 4, NULL, 0U, 0U);
	shell_field_done(&test_server, KWL_TEXT_SUBMITTED);
	test_check(strcmp(test_text_last, "kana") == 0 && test_text_how == KWL_TEXT_SUBMITTED, "composed: submitted takes it");

	/* Cancelled: it goes nowhere. */
	test_reset();
	test_field("ab");
	kwl_titlebar_field_input(&test_server, "kana", 4, 4, NULL, 0U, 0U);
	shell_field_done(&test_server, KWL_TEXT_CANCELLED);
	test_check(strcmp(test_text_last, "ab") == 0 && test_text_how == KWL_TEXT_CANCELLED, "composed: cancelled drops it");

	/* One that does not fit the field leaves the text as it is. */
	test_reset();
	test_field("ab");
	shell_titlebar.field.most = 4U;
	kwl_titlebar_field_input(&test_server, "kana", 4, 4, NULL, 0U, 0U);
	shell_field_done(&test_server, KWL_TEXT_LEFT);
	test_check(strcmp(test_text_last, "ab") == 0, "composed: one too long leaves the text");

	/* A suggestion pressed: its text alone. */
	test_reset();
	test_field("ab");
	kwl_titlebar_field_input(&test_server, "kana", 4, 4, NULL, 0U, 0U);
	kwl_titlebar_suggestions(&test_server, &test_titlebar, test_control.id, strings, 1U);
	shell_titlebar.suggestions.drawn = 1U;
	shell_titlebar.suggestions.x = 0;
	shell_titlebar.suggestions.y = 0;
	shell_titlebar.suggestions.width = 100;
	test_server.pointer_x = 10;
	test_server.pointer_y = SUGGEST_PADDING + 1;
	(void)kwl_titlebar_button(&test_server, KWL_BUTTON_LEFT, 1U);
	test_check(strcmp(test_text_last, "chosen") == 0 && test_text_how == KWL_TEXT_SUBMITTED, "composed: a suggestion pressed takes its text alone");

	/* The keyboard went to another window first: the commit still comes into the field. */
	test_reset();
	test_field("ab");
	kwl_titlebar_field_input(&test_server, "kana", 4, 4, NULL, 0U, 0U);
	test_server.focus = &test_other_surface;
	kwl_titlebar_field_input(&test_server, NULL, 0, 0, "kana", 0U, 0U);
	test_check(strcmp(shell_titlebar.field.text, "abkana") == 0 && shell_titlebar.field.preedit[0] == '\0', "composed: committed after the focus moved");
}

/* A breadcrumb's path that changes while a paste waits is not followed. */
static void
test_followed(void)
{
	test_reset();
	test_control.role = KWL_CONTROL_BREADCRUMB;
	test_field("/a/b");
	(void)snprintf(test_control_text, sizeof(test_control_text), "/c");
	kwl_titlebar_field_check(&test_server);
	test_check(strcmp(shell_titlebar.field.text, "/c") == 0, "breadcrumb: an untouched field follows");

	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("/a/b");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	(void)snprintf(test_control_text, sizeof(test_control_text), "/c");
	kwl_titlebar_field_check(&test_server);
	test_expect("breadcrumb: not followed while waiting", "/a/b", 4, 4);
	test_answer(test_sends[0], "PP");
	test_expect("breadcrumb: pasted into the text it had", "/a/bPP", 6, 6);
	test_control.role = KWL_CONTROL_SEARCH;
}

/* A pasted secret does not stay in the field once its editing ends. */
static void
test_wiped(void)
{
	static const uint32_t ends[] = { FIELD_KEY_ENTER, FIELD_KEY_ESC, FIELD_KEY_TAB, 0U };
	static char big[9001];
	unsigned which;

	/* A secret longer than the read's first memory, which moves to a larger one (too long for the field). */
	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	for (which = 0U; which < 9000U; which += 4U)
		memcpy(big + which, "MARK", 4U);
	test_answer(test_sends[0], big);
	test_expect("wiped: too long", "", 0, 0);

	for (which = 0U; which < 4U; which++) {
		test_reset();
		(void)test_select("text/plain", "x-kde-passwordManagerHint");
		test_field("");
		test_key(FIELD_KEY_V, SEAT_CTRL);
		test_answer(test_sends[0], "hunterMARK");
		test_expect("wiped: pasted", "hunterMARK", 10, 10);
		if (ends[which] != 0U) {
			test_key(ends[which], 0U);
		} else {
			kwl_titlebar_forget(&test_server, &test_window);
		}
		test_check(!test_marked(shell_titlebar.field.text, sizeof(shell_titlebar.field.text)), "wiped: the ended field keeps nothing");
		test_check(shell_titlebar.field.length == 0U, "wiped: the ended field is empty");
	}
}

/*
 * The on-screen keyboard's tools (kwl_edit_action, kwl_edit_state) and the
 * history's paste act on the field, and nothing reaches the window; without
 * a field they are the window's.
 */
static void
test_tools(void)
{
	const char *item;
	uint32_t enabled;
	uint32_t all;
	size_t length;
	int state;
	int error;

	test_reset();
	(void)test_select_text("zz");
	test_field("abc");
	test_keys = 0U;
	test_event_count = 0U;
	state = kwl_edit_state(&test_server, &enabled);
	test_check(state == 1 && enabled == ((1U << KWL_EDIT_SELECT_ALL) | (1U << KWL_EDIT_PASTE)), "tools: without a selection");
	error = kwl_edit_action(&test_server, KWL_EDIT_PASTE);
	test_check(error == 0, "tools: paste done");
	test_expect("tools: paste", "abczz", 5, 5);
	error = kwl_edit_action(&test_server, KWL_EDIT_SELECT_ALL);
	test_expect("tools: select all", "abczz", 0, 5);
	all = (1U << KWL_EDIT_SELECT_ALL) | (1U << KWL_EDIT_COPY) | (1U << KWL_EDIT_CUT) | (1U << KWL_EDIT_PASTE);
	(void)kwl_edit_state(&test_server, &enabled);
	test_check(error == 0 && enabled == all, "tools: with a selection");
	error = kwl_edit_action(&test_server, KWL_EDIT_COPY);
	item = kwl_clipboard_history_get(&test_server, 0U, &length);
	test_check(error == 0 && item != NULL && length == 5U && memcmp(item, "abczz", 5) == 0, "tools: copy");
	error = kwl_edit_action(&test_server, KWL_EDIT_CUT);
	test_check(error == 0, "tools: cut done");
	test_expect("tools: cut", "", 0, 0);
	error = kwl_edit_action(&test_server, KWL_EDIT_UNDO);
	test_check(error == ENOTSUP, "tools: undo is refused");
	test_expect("tools: undo changes nothing", "", 0, 0);
	test_check(test_keys == 0U, "tools: no key to the window");

	/* An item of the history goes into the field. */
	test_reset();
	(void)test_select_text("first");
	(void)test_select_text("second");
	test_field("");
	test_keys = 0U;
	error = kwl_clipboard_history_paste(&test_server, 1U);
	test_check(error == 0 && test_keys == 0U, "history item: not sent to the window");
	test_expect("history item: in the field", "first", 5, 5);

	/* The lock screen takes the keys: the field does nothing. */
	test_field("abc");
	test_cursor(0, 3);
	test_server.locked = 1U;
	(void)kwl_edit_action(&test_server, KWL_EDIT_CUT);
	(void)kwl_edit_action(&test_server, KWL_EDIT_PASTE);
	test_server.locked = 0U;
	test_expect("locked: the field unchanged", "abc", 0, 3);

	/* Without a field the operation is the window's. */
	test_key(FIELD_KEY_ESC, 0U);
	test_keys = 0U;
	error = kwl_edit_action(&test_server, KWL_EDIT_PASTE);
	test_check(error == 0 && test_keys == 2U, "no field: the window's keys");
	state = kwl_edit_state(&test_server, &enabled);
	test_check(state == 0 && (enabled & (1U << KWL_EDIT_UNDO)) != 0U, "no field: the window's state");
}

/* Tells whether bytes hold the marked text. */
static int
test_marked(
	const char *bytes,
	size_t length)
{
	size_t index;

	for (index = 0U; index + 4U <= length; index++) {
		if (memcmp(bytes + index, "MARK", 4U) == 0)
			return 1;
	}
	return 0;
}

/* A source that does not answer is given up after its time. */
static void
test_silent(void)
{
	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("abc");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_advance(2001U);
	test_expect("silent: unchanged", "abc", 3, 3);
	test_check(shell_titlebar.paste.waiting == 0U, "silent: given up");
	test_check(test_closed(test_sends[0]), "silent: the pipe is closed");

	/* The history's read times out too, and the field then reads on its own. */
	test_reset();
	(void)test_select("text/plain", NULL);
	test_advance(2001U);
	test_check(test_closed(test_sends[0]), "history timeout: the pipe is closed");
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_check(test_send_count == 2U, "history timeout: the field reads");
}

/* The source going, a new selection or another copy gives a waiting paste up. */
static void
test_replaced(void)
{
	struct kwl_object *source;

	test_reset();
	source = test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("abc");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	source->dead = 0;
	kwl_data_object_gone(source);
	test_check(test_closed(test_sends[0]), "source gone: the pipe is closed");
	test_expect("source gone: unchanged", "abc", 3, 3);
	test_check(shell_titlebar.paste.waiting == 0U, "source gone: given up");

	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("abc");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	(void)test_select("image/png", NULL);
	test_check(test_closed(test_sends[0]), "new selection: the pipe is closed");
	test_expect("new selection: unchanged", "abc", 3, 3);
	test_check(shell_titlebar.paste.waiting == 0U, "new selection: given up");

	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("abc");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_cursor(0, 3);
	test_key(FIELD_KEY_C, SEAT_CTRL);
	test_check(test_closed(test_sends[0]), "another copy: the pipe is closed");
	test_expect("another copy: unchanged", "abc", 0, 3);
	test_check(shell_titlebar.paste.waiting == 0U, "another copy: given up");
}

/*
 * The field's end, or the keyboard leaving it, throws a waiting paste away:
 * the answer that comes later goes nowhere, whether or not another field has
 * the keyboard by then.
 */
static void
test_ends(void)
{
	static const char *const names[] = { "esc", "control removed", "forget", "focus moved", "locked" };
	char name[96];
	unsigned which;
	unsigned reopen;

	for (which = 0U; which < 5U; which++) {
		for (reopen = 0U; reopen < 2U; reopen++) {
			test_reset();
			(void)test_select("text/plain", "x-kde-passwordManagerHint");
			test_field("abc");
			test_key(FIELD_KEY_V, SEAT_CTRL);
			if (which == 0U) {
				test_key(FIELD_KEY_ESC, 0U);
			} else if (which == 1U) {
				test_control_gone = 1U;
				kwl_titlebar_field_check(&test_server);
			} else if (which == 2U) {
				kwl_titlebar_forget(&test_server, &test_window);
			} else if (which == 3U) {
				test_server.focus = &test_other_surface;
			} else {
				test_server.locked = 1U;
			}

			/* An ended field's read is closed at once (a keyboard that left only throws the answer away). */
			if (which <= 2U)
				test_check(test_closed(test_sends[0]), "ends: the pipe is closed");

			/* Another field takes the keyboard before the answer, or after it. */
			if (reopen != 0U) {
				test_server.locked = 0U;
				test_field("xyz");
			}
			test_answer(test_sends[0], "lateMARK");
			(void)snprintf(name, sizeof(name), "%s%s: not pasted", names[which], reopen != 0U ? " (field again)" : "");
			test_check(strstr(shell_titlebar.field.text, "late") == NULL, name);
			test_check(shell_titlebar.paste.waiting == 0U, "ends: no longer waiting");

			/* The next field gets none of it either. */
			test_server.locked = 0U;
			test_field("xyz");
			test_pass();
			test_expect("the next field", "xyz", 3, 3);
		}
	}
}

/* What is typed while a paste waits comes after the pasted text. */
static void
test_typed(void)
{
	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("ab");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_X, 0U);
	test_answer(test_sends[0], "PP");
	test_expect("typed after", "abPPx", 5, 5);

	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("abcd");
	test_cursor(1, 3);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_X, 0U);
	test_answer(test_sends[0], "PP");
	test_expect("typed over the selection", "aPPxd", 4, 4);

	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("abcd");
	test_cursor(1, 3);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_BACKSPACE, 0U);
	test_answer(test_sends[0], "PP");
	test_expect("after a Backspace", "aPPd", 3, 3);

	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("abcd");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_BACKSPACE, 0U);
	test_answer(test_sends[0], "PP");
	test_expect("after a Backspace before the point", "abcPP", 5, 5);

	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("abcd");
	test_cursor(2, 2);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_A, SEAT_CTRL);
	test_key(FIELD_KEY_X, 0U);
	test_answer(test_sends[0], "PP");
	test_expect("the point erased with all the text", "PPx", 3, 3);
}

/* Enter pressed while a paste waits submits the pasted text. */
static void
test_enter(void)
{
	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("go/");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_ENTER, 0U);
	test_check(test_text_done_count == 0U, "Enter waits");
	test_answer(test_sends[0], "there");
	test_check(test_text_done_count == 1U && test_text_how == KWL_TEXT_SUBMITTED, "Enter: submitted once");
	test_check(strcmp(test_text_last, "go/there") == 0, "Enter: with the pasted text");

	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("go/");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_ENTER, 0U);
	test_advance(2001U);
	test_check(test_text_done_count == 0U, "Enter: a paste that failed is not submitted");
}

/* One paste at a time, and one for one hold of a key. */
static void
test_once(void)
{
	test_reset();
	(void)test_select("text/plain", "x-kde-passwordManagerHint");
	test_field("");
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_check(test_send_count == 1U, "two presses: one read");
	test_answer(test_sends[0], "p");
	test_expect("two presses: one paste", "p", 1, 1);

	/* A held key is pressed again without a release. */
	test_reset();
	(void)test_select_text("q");
	test_field("");
	test_press(FIELD_KEY_V, SEAT_CTRL);
	test_press(FIELD_KEY_V, SEAT_CTRL);
	test_press(FIELD_KEY_V, 0U);
	test_expect("held: once", "q", 1, 1);
	test_release(FIELD_KEY_V, SEAT_CTRL);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("released: again", "qq", 2, 2);

	/* An input method's release reaches the field only. */
	test_reset();
	(void)test_select_text("r");
	test_field("");
	test_server.modifiers = SEAT_CTRL;
	(void)kwl_titlebar_key(&test_server, FIELD_KEY_V, 1U);
	(void)kwl_titlebar_key(&test_server, FIELD_KEY_V, 0U);
	(void)kwl_titlebar_key(&test_server, FIELD_KEY_V, 1U);
	test_expect("virtual release: again", "rr", 2, 2);
}

/* A copy makes the selected text the compositor's selection, for every client. */
static void
test_copy(void)
{
	struct kwl_object *source;
	struct kwl_object *offer;
	const char *item;
	char received[64];
	size_t length;
	size_t got;

	test_reset();
	source = test_select("text/plain", NULL);
	test_event_count = 0U;
	test_field("https://MARK.example/");
	test_cursor(8, 12);
	test_key(FIELD_KEY_C, SEAT_CTRL);
	test_expect("copy: the field unchanged", "https://MARK.example/", 8, 12);
	test_check(test_emitted(&test_app_client, source->id, TEST_SOURCE_CANCELLED), "copy: the old source is cancelled");
	test_check(test_server.selection == NULL && test_server.selection_offered == 1U, "copy: the compositor's selection");
	offer = test_last_offer(&test_window_client);
	test_check(offer != NULL && offer->data_offered == 1U, "copy: the window is offered it");
	item = kwl_clipboard_history_get(&test_server, 0U, &length);
	test_check(item != NULL && length == 4U && memcmp(item, "MARK", 4) == 0, "copy: first in the history");
	got = test_receive(offer, received, sizeof(received));
	test_check(got == 4U && memcmp(received, "MARK", 4) == 0, "copy: a client reads it");

	/* After the field ends, another client gets it too. */
	test_key(FIELD_KEY_ESC, 0U);
	test_server.focus = &test_app_surface;
	test_server.selection_client = 0U;
	kwl_data_focus(&test_server, &test_app_surface);
	offer = test_last_offer(&test_app_client);
	got = test_receive(offer, received, sizeof(received));
	test_check(got == 4U && memcmp(received, "MARK", 4) == 0, "copy: after the field ends");
}

/* Cut takes the selected text away once it is on the clipboard; the old keys do the same. */
static void
test_cut(void)
{
	const char *item;
	size_t length;

	test_reset();
	test_field("abcdef");
	test_cursor(1, 4);
	test_key(FIELD_KEY_X, SEAT_CTRL);
	test_expect("cut", "aef", 1, 1);
	test_check(test_text_count == 1U, "cut: told once");
	item = kwl_clipboard_history_get(&test_server, 0U, &length);
	test_check(item != NULL && length == 3U && memcmp(item, "bcd", 3) == 0, "cut: on the clipboard");

	/* Without a selection nothing happens. */
	test_reset();
	test_field("abc");
	test_cursor(1, 1);
	test_key(FIELD_KEY_X, SEAT_CTRL);
	test_key(FIELD_KEY_C, SEAT_CTRL);
	test_key(FIELD_KEY_DELETE, SEAT_SHIFT);
	test_expect("cut and copy of nothing", "abc", 1, 1);
	test_check(test_text_count == 0U, "cut of nothing: nothing told");
	test_check(test_server.selection_offered == 0U, "cut of nothing: no selection");

	/* Ctrl+Insert copies, Shift+Insert pastes, Shift+Delete cuts. */
	test_reset();
	test_field("abcdef");
	test_cursor(0, 2);
	test_key(FIELD_KEY_INSERT, SEAT_CTRL);
	test_cursor(6, 6);
	test_key(FIELD_KEY_INSERT, SEAT_SHIFT);
	test_expect("Ctrl+Insert then Shift+Insert", "abcdefab", 8, 8);
	test_cursor(0, 3);
	test_key(FIELD_KEY_DELETE, SEAT_SHIFT);
	test_expect("Shift+Delete", "defab", 0, 0);
	test_key(FIELD_KEY_V, SEAT_CTRL | SEAT_SHIFT);
	test_expect("Ctrl+Shift+V", "abcdefab", 3, 3);
}

/* A copy pasted in the same field needs no source. */
static void
test_self(void)
{
	test_reset();
	test_field("one two");
	test_cursor(0, 3);
	test_key(FIELD_KEY_C, SEAT_CTRL);
	test_cursor(7, 7);
	test_key(FIELD_KEY_V, SEAT_CTRL);
	test_expect("copy then paste", "one twoone", 10, 10);
	test_check(test_send_count == 0U, "copy then paste: no send");
}

/* Ctrl+Z is the field's and does nothing. */
static void
test_undo(void)
{
	int taken;

	test_reset();
	(void)test_select_text("zz");
	test_field("abc");
	test_cursor(0, 2);
	test_server.modifiers = SEAT_CTRL;
	taken = kwl_titlebar_key(&test_server, FIELD_KEY_Z, 1U);
	test_check(taken == 1, "Ctrl+Z is taken");
	test_release(FIELD_KEY_Z, SEAT_CTRL);
	test_expect("Ctrl+Z: unchanged", "abc", 0, 2);
	test_check(test_server.selection != NULL, "Ctrl+Z: selection unchanged");
}

/* One line of the table: a text, the room, what is made, or EMSGSIZE. */
static void
test_line(
	const char *name,
	const char *text,
	size_t length,
	size_t room,
	int result,
	const char *made_text)
{
	char line[64];
	char full[96];
	size_t made;
	int error;

	memset(line, '#', sizeof(line));
	error = kwl_field_text_line(line, room, text, length, &made);
	(void)snprintf(full, sizeof(full), "line %s", name);
	if (result != 0) {
		test_check(error == result && made == 0U, full);
		return;
	}
	test_check(error == 0 && made == strlen(made_text) && memcmp(line, made_text, made) == 0, full);
}

/* The one line made of a text (the values come from the rules of field-text.c's comment). */
static void
test_lines(void)
{
	test_line("joined URL", "a\nb", 3U, 63U, 0, "ab");
	test_line("words", "a b\nc", 5U, 63U, 0, "a b c");
	test_line("all broken", "a\nb\nc", 5U, 63U, 0, "abc");
	test_line("break with spaces around", "a \n b", 5U, 63U, 0, "ab");
	test_line("CR LF", "a\r\nb c", 6U, 63U, 0, "a b c");
	test_line("ends trimmed", "  a \n", 5U, 63U, 0, "a");
	test_line("tab", "a\tb", 3U, 63U, 0, "a b");
	test_line("two spaces", "a  b", 4U, 63U, 0, "a  b");
	test_line("vertical tab and form feed", "a\v\fb", 4U, 63U, 0, "a  b");
	test_line("NUL does not end", "a\0b", 3U, 63U, 0, "ab");
	test_line("controls", "a\x01\x7f" "b", 4U, 63U, 0, "ab");
	test_line("C1", "a\xc2\x90" "b", 4U, 63U, 0, "ab");
	test_line("BOM", "\xef\xbb\xbf" "a", 4U, 63U, 0, "a");
	test_line("NEL breaks", "a\xc2\x85" "b", 4U, 63U, 0, "ab");
	test_line("LS breaks", "a\xe2\x80\xa8" "b", 5U, 63U, 0, "ab");
	test_line("PS breaks a worded line", "a b\xe2\x80\xa9" "c", 7U, 63U, 0, "a b c");
	test_line("ideographic space is a character", "a\xe3\x80\x80" "b", 5U, 63U, 0, "a\xe3\x80\x80" "b");
	test_line("NBSP is a character", "a\xc2\xa0" "b", 4U, 63U, 0, "a\xc2\xa0" "b");
	test_line("stray continuation", "a\x80" "b", 3U, 63U, 0, "ab");
	test_line("cut short", "a\xe3\x81", 3U, 63U, 0, "a");
	test_line("lead without its byte", "a\xc3" "b", 3U, 63U, 0, "ab");
	test_line("overlong", "a\xc0\xaf" "b", 4U, 63U, 0, "ab");
	test_line("overlong three", "a\xe0\x80\xaf" "b", 5U, 63U, 0, "ab");
	test_line("surrogate", "a\xed\xa0\x80" "b", 5U, 63U, 0, "ab");
	test_line("past the last", "a\xf4\x90\x80\x80" "b", 6U, 63U, 0, "ab");
	test_line("the last", "\xf4\x8f\xbf\xbf", 4U, 63U, 0, "\xf4\x8f\xbf\xbf");
	test_line("four bytes", "\xf0\x9f\x98\x80", 4U, 63U, 0, "\xf0\x9f\x98\x80");
	test_line("only white", " \n\t ", 4U, 63U, 0, "");
	test_line("empty", "", 0U, 0U, 0, "");
	test_line("no room", "a", 1U, 0U, EMSGSIZE, "");
	test_line("room one", "a", 1U, 1U, 0, "a");
	test_line("room two", "abc", 3U, 2U, EMSGSIZE, "");
	test_line("room three", "abc", 3U, 3U, 0, "abc");
	test_line("room four for words", "a bc", 4U, 4U, 0, "a bc");
	test_line("room three for words", "a bc", 4U, 3U, EMSGSIZE, "");
	test_line("a newline past the room", "abc\n", 4U, 3U, 0, "abc");
	test_line("a character past the room", "ab\xc3\xa9", 4U, 3U, EMSGSIZE, "");
}

/* The log of the run has no text and no length, and the lines the field writes. */
static void
test_log(
	const char *path)
{
	static char content[1U << 20];
	FILE *file;
	size_t length;

	file = fopen(path, "r");
	test_check(file != NULL, "log opened");
	if (file == NULL)
		return;
	length = fread(content, 1U, sizeof(content) - 1U, file);
	content[length] = '\0';
	(void)fclose(file);

	test_check(strstr(content, "MARK") == NULL, "log: no text");
	test_check(strstr(content, "bytes=") == NULL, "log: no length");
	test_check(strstr(content, "length=") == NULL, "log: no length of an item");
	test_check(strstr(content, "sum=") == NULL, "log: no checksum");
	test_check(strstr(content, "KWL CLIP add count=") != NULL, "log: an item added");
	test_check(strstr(content, "KWL TITLEBAR paste over limit") != NULL, "log: over limit");
	test_check(strstr(content, "KWL TITLEBAR paste wait") != NULL, "log: wait");
	test_check(strstr(content, "KWL TITLEBAR copy\n") != NULL, "log: copy");
	test_check(strstr(content, "KWL TITLEBAR cut\n") != NULL, "log: cut");
	test_check(strstr(content, "KWL TITLEBAR paste\n") != NULL, "log: paste");
	test_check(strstr(content, "KWL TITLEBAR paste error=") != NULL, "log: error");
}
