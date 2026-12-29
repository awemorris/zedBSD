/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the input mode the applications are told
 * (kl_input_mode_v1): the real input mode objects (input-mode.c), input
 * method (input-method.c), text inputs (text-input.c) and objects
 * (objects.c), with the input method program and the rest of the compositor
 * faked.  Applications make text inputs and mode objects; the input method
 * answers with languages; each pass of the loop is kwl_ime_tick followed by
 * kwl_input_mode_tick.  What each mode object is sent is compared with what
 * it is to be: once when made, then only on a change, by the language, the
 * focus, a secret field, the title bar's field, the input method passed by or
 * gone, and a language asked for but not answered yet.
 *
 * input-method.c is taken in here so that the timer of a key left
 * unanswered and the compositor's own field can be reached.
 *
 *   sh tests/wayland-input-mode-host-test.sh
 */

#include "userland/desktop/wayland/input-method.c"
#include "userland/desktop/wayland/compose.h"
#include "userland/desktop/wayland/input-mode.h"
#include "userland/desktop/wayland/backend/keiland-backend-gpu.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/* The requests sent to the objects. */
#define REQUEST_GET_TEXT_INPUT		1U
#define REQUEST_INPUT_DESTROY		0U
#define REQUEST_ENABLE			1U
#define REQUEST_DISABLE			2U
#define REQUEST_SET_CONTENT_TYPE	5U
#define REQUEST_COMMIT			7U
#define REQUEST_GET_MODE		1U
#define REQUEST_MODE_DESTROY		0U

/* The events heard: a mode object's mode, and the status's select. */
#define EVENT_MODE			0U
#define EVENT_SELECT			1U

/* A text input's preedit_string. */
#define EVENT_PREEDIT			2U

/* The requests of the input method's status. */
#define STATUS_REQUEST_LANGUAGE		1U
#define STATUS_REQUEST_COMPOSING	2U

/* A password field's content type: hidden and sensitive, a password. */
#define SECRET_HINT			0xc0U
#define SECRET_PURPOSE			8U

/* The most events remembered. */
#define EVENT_LIMIT			512U

/* One application: its connection, window, text input and mode objects. */
struct test_app {
	struct kwl_client client;
	struct kwl_object *surface;
	struct kwl_object *text_manager;
	struct kwl_object *mode_manager;
	struct kwl_object *input;
	struct kwl_object *mode;
	uint32_t next_id;
};

/* The server, the input method's record, connection and objects, and two applications. */
static struct kwl_server test_server;
static struct kwl_ime test_ime;
static struct kwl_client test_method_client;
static struct kwl_object *test_method_object;
static struct kwl_object *test_status_object;
static uint32_t test_method_next;
static struct test_app app_a;
static struct test_app app_b;

/* The window whose title bar's field has the keyboard, when one does. */
static struct kwl_object *test_field_surface;

/* What was sent: the client, the object's ID, the opcode, the first word and the string of a select. */
static struct {
	struct kwl_client *client;
	uint32_t object;
	uint32_t opcode;
	uint32_t word;
	int32_t pair[2];
	char text[32];
} test_events[EVENT_LIMIT];
static unsigned test_event_count;
static unsigned test_mark;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The parts of the compositor the path reaches. */
void kwl_keyboard_focus_leaving(struct kwl_server *server) { (void)server; }
void kwl_keyboard_text_input_gone(struct kwl_server *server, struct kwl_text_input *input) { (void)server; (void)input; }
void kwl_keyboard_predictions(struct kwl_server *server, uint32_t serial, const char *list) { (void)server; (void)serial; (void)list; }
int kwl_desktop_is(const struct kwl_object *surface) { (void)surface; return 0; }
int kwl_home_field_state(struct kwl_server *server, char *text, size_t size, int32_t *cursor, int32_t *anchor, int32_t *rectangle) { (void)server; (void)text; (void)size; (void)cursor; (void)anchor; (void)rectangle; return 0; }
struct kwl_object *kwl_titlebar_field_surface(struct kwl_server *server) { return server->focus == test_field_surface ? test_field_surface : NULL; }
int kwl_titlebar_field_state(struct kwl_server *server, char *text, size_t size, int32_t *cursor, int32_t *anchor, int32_t *rectangle) { (void)server; (void)size; text[0] = '\0'; *cursor = 0; *anchor = 0; memset(rectangle, 0, 4U * sizeof(*rectangle)); return 1; }
void kwl_titlebar_field_input(struct kwl_server *server, const char *preedit, int32_t begin, int32_t end, const char *commit, uint32_t before, uint32_t after) { (void)server; (void)preedit; (void)begin; (void)end; (void)commit; (void)before; (void)after; }
uint32_t kwl_next_serial(struct kwl_server *server) { (void)server; return 1U; }
uint64_t kwl_milliseconds(void) { return 1000U; }
uint64_t kwl_microseconds(void) { return 1000000U; }
uint64_t kwl_cycles(void) { return 0U; }
void kwl_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t when) { (void)server; (void)timer; (void)when; }
void kwl_client_fail(struct kwl_client *client) { client->fatal = 1; }
void kwl_delete_id(struct kwl_client *client, uint32_t id) { (void)client; (void)id; }
void kwl_overlay_init_buffer(struct kwl_object *object) { (void)object; }
void kwl_import_destroy_with(struct kwl_compose *compose, struct kwl_object *buffer) { (void)compose; (void)buffer; }
void kwl_perf_vk_outside(struct kwl_server *server, uint64_t cycles) { (void)server; (void)cycles; }
const struct kl_backend_protocol_host *kwl_gpu_host(void) { return NULL; }
struct kl_backend_resource *kwl_gpu_resource(struct kwl_object *object) { (void)object; return NULL; }
void kl_backend_gpu_resource_free(const struct kl_backend_protocol_host *host, struct kl_backend_resource *resource) { (void)host; (void)resource; }

/* Remembers what is sent: a mode, or the language a select asks for. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	uint32_t length;

	assert(test_event_count < EVENT_LIMIT);
	test_events[test_event_count].client = client;
	test_events[test_event_count].object = object;
	test_events[test_event_count].opcode = opcode;
	test_events[test_event_count].word = 0U;
	test_events[test_event_count].text[0] = '\0';
	if (size >= 4U)
		memcpy(&test_events[test_event_count].word, payload, 4U);

	/* The last two words, a preedit's begin and end. */
	if (size >= 8U)
		memcpy(test_events[test_event_count].pair, (const char *)payload + size - 8U, 8U);

	/* A select's argument is a string: its length and its bytes. */
	if (client == &test_method_client && test_status_object != NULL && object == test_status_object->id && opcode == EVENT_SELECT) {
		memcpy(&length, payload, 4U);
		assert(length > 0U && length <= sizeof(test_events[0].text));
		memcpy(test_events[test_event_count].text, (const char *)payload + 4, length);
	}

	test_event_count++;
	return 0;
}

/* The keymap the grab is told (not reached: the input method takes no grab here). */
int
kwl_emit_fd(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size,
	int descriptor)
{
	(void)descriptor;
	return kwl_emit(client, object, opcode, payload, size);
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

/* Starts a new step: what is checked is what is sent from now. */
static void
mark(void)
{
	test_mark = test_event_count;
}

/* Checks that a mode object was sent exactly these values (a string of digits) since the mark. */
static void
expect_modes(
	struct test_app *app,
	struct kwl_object *object,
	const char *values,
	const char *what)
{
	char got[64];
	unsigned index;
	size_t length;

	length = 0U;
	for (index = test_mark; index < test_event_count; index++) {
		if (test_events[index].client != &app->client || test_events[index].object != object->id)
			continue;
		if (test_events[index].opcode != EVENT_MODE)
			continue;

		assert(length + 1U < sizeof(got));
		got[length++] = (char)('0' + test_events[index].word);
	}

	got[length] = '\0';
	if (strcmp(got, values) != 0)
		fprintf(stderr, "  %s: got \"%s\", want \"%s\"\n", what, got, values);
	check(strcmp(got, values) == 0, what);
}

/* Checks the languages the input method was asked for since the mark, each followed by a space. */
static void
expect_selects(
	const char *wanted,
	const char *what)
{
	char got[128];
	unsigned index;

	got[0] = '\0';
	for (index = test_mark; index < test_event_count; index++) {
		if (test_events[index].client != &test_method_client || test_events[index].text[0] == '\0')
			continue;
		strcat(got, test_events[index].text);
		strcat(got, " ");
	}

	if (strcmp(got, wanted) != 0)
		fprintf(stderr, "  %s: got \"%s\", want \"%s\"\n", what, got, wanted);
	check(strcmp(got, wanted) == 0, what);
}

/* Gives the language remembered for an application, or "" when none. */
static const char *
remembered(
	const char *key)
{
	struct kwl_ime_app *app;

	app = ime_app_find(&test_ime, key);
	if (app == NULL)
		return "";
	return app->language;
}

/* Checks what the keys type in an application's text input now. */
static void
expect_value(
	struct test_app *app,
	uint32_t value,
	const char *what)
{
	uint32_t got;

	got = kwl_ime_mode(&test_server, kwl_text_input_of(app->input));
	if (got != value)
		fprintf(stderr, "  %s: got %u, want %u\n", what, got, value);
	check(got == value, what);
}

/* One pass of the main loop. */
static void
tick(void)
{
	kwl_ime_tick(&test_server, 1000U);
	kwl_input_mode_tick(&test_server);
}

/* Makes an object of a connection. */
static struct kwl_object *
make(
	struct kwl_client *client,
	uint32_t id,
	enum kwl_kind kind)
{
	struct kwl_object *object;

	object = kwl_create(client, id, kind, 1U);
	assert(object != NULL);
	return object;
}

/* Sends a text input a request. */
static void
input_request(
	struct test_app *app,
	uint32_t opcode,
	const void *bytes,
	size_t size)
{
	int error;

	error = kwl_text_input_request(app->input, opcode, bytes, size);
	check(error == 0, "the text input's request is taken");
}

/* The application enables its input, or disables it, and commits. */
static void
set_enabled(
	struct test_app *app,
	int on)
{
	input_request(app, on ? REQUEST_ENABLE : REQUEST_DISABLE, NULL, 0U);
	input_request(app, REQUEST_COMMIT, NULL, 0U);
}

/* The application says what its field is, and commits. */
static void
set_content(
	struct test_app *app,
	uint32_t hint,
	uint32_t purpose)
{
	uint32_t words[2];

	words[0] = hint;
	words[1] = purpose;
	input_request(app, REQUEST_SET_CONTENT_TYPE, words, sizeof(words));
	input_request(app, REQUEST_COMMIT, NULL, 0U);
}

/* Asks for a mode object of a text input ID; gives the request's answer. */
static int
get_mode(
	struct test_app *app,
	uint32_t id,
	uint32_t input_id)
{
	uint32_t words[2];

	words[0] = id;
	words[1] = input_id;
	return kwl_input_mode_request(app->mode_manager, REQUEST_GET_MODE, (const unsigned char *)words, sizeof(words));
}

/* Makes the application's mode object. */
static struct kwl_object *
make_mode(
	struct test_app *app)
{
	uint32_t id;
	int error;

	id = app->next_id++;
	error = get_mode(app, id, app->input->id);
	check(error == 0, "a mode object is made");
	return kwl_find(&app->client, id);
}

/* The keyboard goes to a window (NULL: the desktop). */
static void
focus(
	struct kwl_object *surface)
{
	struct kwl_object *previous;

	previous = test_server.focus;
	test_server.focus = surface;
	kwl_ime_focus(&test_server, previous);
}

/* The keyboard goes to an application's window, whose field enables. */
static void
focus_app(
	struct test_app *app)
{
	focus(app->surface);
	set_enabled(app, 1);
}

/* The input method tells a language (its answer to a select, or on its own). */
static void
ime_tells(
	const char *id)
{
	unsigned char payload[64];
	size_t size;
	int error;

	size = ime_put_string(payload, 0, id);
	size = ime_put_string(payload, size, "x");
	error = kwl_ime_request(test_status_object, STATUS_REQUEST_LANGUAGE, payload, size);
	check(error == 0, "the status is taken");
}

/* The input method comes: its method object and status. */
static void
ime_comes(void)
{
	test_method_object = make(&test_method_client, test_method_next++, KWL_INPUT_METHOD);
	test_status_object = make(&test_method_client, test_method_next++, KWL_IME_STATUS);
	test_ime.client = &test_method_client;
	test_ime.method = test_method_object;
	test_ime.status = test_status_object;
}

/* The input method's process goes. */
static void
ime_goes(void)
{
	kwl_ime_client_gone(&test_method_client);
}

/* Starts an application: its window and its text input. */
static void
app_start(
	struct test_app *app,
	const char *app_id,
	uint32_t number,
	uint32_t base)
{
	uint32_t words[2];
	int error;

	app->client.server = &test_server;
	app->client.number = number;
	app->client.next = test_server.clients;
	test_server.clients = &app->client;

	app->next_id = base + 10U;
	app->surface = make(&app->client, base, KWL_SURFACE);
	snprintf(app->surface->app_id, sizeof(app->surface->app_id), "%s", app_id);
	app->text_manager = make(&app->client, base + 1U, KWL_TEXT_INPUT_MANAGER);
	app->mode_manager = make(&app->client, base + 2U, KWL_INPUT_MODE_MANAGER);

	words[0] = base + 3U;
	words[1] = base + 4U;
	error = kwl_text_input_request(app->text_manager, REQUEST_GET_TEXT_INPUT, (const unsigned char *)words, sizeof(words));
	check(error == 0, "a text input is made");
	app->input = kwl_find(&app->client, base + 3U);
}

/* The mode follows the language, the field and the focus. */
static void
case_values(void)
{
	/* A is focused with a field, in direct input. */
	focus_app(&app_a);
	tick();
	mark();
	app_a.mode = make_mode(&app_a);
	expect_modes(&app_a, app_a.mode, "0", "a new object hears direct input");
	mark();
	tick();
	expect_modes(&app_a, app_a.mode, "", "and nothing more without a change");

	mark();
	ime_tells("ja");
	tick();
	expect_modes(&app_a, app_a.mode, "1", "Japanese is kana");
	mark();
	ime_tells("ja");
	tick();
	expect_modes(&app_a, app_a.mode, "", "the same language sends nothing");

	/* A password field, an ordinary one, disable and enable. */
	mark();
	set_content(&app_a, SECRET_HINT, SECRET_PURPOSE);
	tick();
	expect_modes(&app_a, app_a.mode, "0", "a password field is direct input");
	mark();
	set_content(&app_a, 0U, 0U);
	tick();
	expect_modes(&app_a, app_a.mode, "1", "an ordinary field again");
	mark();
	set_enabled(&app_a, 0);
	tick();
	expect_modes(&app_a, app_a.mode, "0", "a disabled input is direct");
	mark();
	set_enabled(&app_a, 1);
	tick();
	expect_modes(&app_a, app_a.mode, "1", "enabled again");

	/* The keyboard goes to B, new, which starts with the desktop's direct input. */
	mark();
	focus_app(&app_b);
	expect_selects("direct ", "B starts with the desktop's language");
	tick();
	expect_modes(&app_a, app_a.mode, "0", "another window: the old one is direct");
	mark();
	app_b.mode = make_mode(&app_b);
	expect_modes(&app_b, app_b.mode, "0", "B hears direct input before the answer");
	mark();
	ime_tells("direct");
	tick();
	expect_modes(&app_b, app_b.mode, "", "and nothing at the answer");

	/* Back to A, whose language is chosen again. */
	mark();
	focus_app(&app_a);
	expect_selects("ja ", "A's language is asked for again");
	ime_tells("ja");
	tick();
	expect_modes(&app_a, app_a.mode, "1", "A in Japanese");

	/* The title bar's field takes the keyboard. */
	mark();
	test_field_surface = app_a.surface;
	test_server.dirty = 0U;
	kwl_ime_field_changed(&test_server);
	tick();
	expect_modes(&app_a, app_a.mode, "0", "the title bar's field: the application's input is direct");
	check(test_ime.field_mode == KWL_IME_MODE_KANA, "the title bar's field is kana");
	check(test_server.dirty != 0U, "and it is redrawn");
	mark();
	test_field_surface = NULL;
	kwl_ime_field_changed(&test_server);
	tick();
	expect_modes(&app_a, app_a.mode, "1", "the field ends: the application again");
	check(test_ime.field_mode == KWL_IME_MODE_DIRECT, "the field is direct again");

	/* The other languages, each value; only a change is sent. */
	mark();
	ime_tells("skk-katakana");
	tick();
	expect_value(&app_a, KWL_IME_MODE_KANA, "skk-katakana is kana");
	ime_tells("skk-wide");
	tick();
	expect_value(&app_a, KWL_IME_MODE_DIRECT, "skk-wide is direct");
	ime_tells("skk-latin");
	tick();
	expect_value(&app_a, KWL_IME_MODE_DIRECT, "skk-latin is direct");
	ime_tells("zh");
	tick();
	expect_value(&app_a, KWL_IME_MODE_COMPOSE, "zh composes");
	ime_tells("skk");
	tick();
	expect_value(&app_a, KWL_IME_MODE_KANA, "skk is kana");
	ime_tells("direct");
	tick();
	expect_value(&app_a, KWL_IME_MODE_DIRECT, "direct is direct");
	ime_tells("ko");
	tick();
	expect_value(&app_a, KWL_IME_MODE_COMPOSE, "another language composes");
	ime_tells("ja");
	tick();
	expect_value(&app_a, KWL_IME_MODE_KANA, "ja is kana");
	expect_modes(&app_a, app_a.mode, "021021", "only the changes are sent");

	/* The input method's process goes, and comes again. */
	mark();
	ime_goes();
	tick();
	expect_modes(&app_a, app_a.mode, "0", "no input method: direct");
	mark();
	ime_comes();
	tick();
	ime_tells("ja");
	tick();
	expect_modes(&app_a, app_a.mode, "1", "the input method again");
}

/* A language asked for counts as chosen before its answer comes. */
static void
case_asked(void)
{
	/* A in Japanese, B remembers direct input: no kana to B on the way. */
	mark();
	focus_app(&app_b);
	expect_selects("direct ", "B's direct input is asked for");
	tick();
	expect_modes(&app_a, app_a.mode, "0", "A lost the keyboard");
	expect_modes(&app_b, app_b.mode, "", "B hears no kana before the answer");
	mark();
	ime_tells("direct");
	tick();
	expect_modes(&app_b, app_b.mode, "", "the answer changes nothing");
	check(strcmp(remembered("app:b"), "direct") == 0, "B is remembered in direct input");

	/* Back to A: kana at once, before the answer. */
	mark();
	focus_app(&app_a);
	expect_selects("ja ", "A's Japanese is asked for");
	tick();
	expect_modes(&app_a, app_a.mode, "1", "A hears kana before the answer");
	mark();
	ime_tells("ja");
	tick();
	expect_modes(&app_a, app_a.mode, "", "and nothing at the answer");

	/* A, B, A faster than the answers. */
	mark();
	focus_app(&app_b);
	tick();
	focus_app(&app_a);
	expect_selects("direct ja ", "both languages are asked for");
	check(strcmp(remembered("app:b"), "direct") == 0, "B's language is kept");
	tick();
	expect_modes(&app_a, app_a.mode, "01", "A is direct while B has the keyboard, then kana");
	mark();
	ime_tells("direct");
	tick();
	check(strcmp(remembered("app:a"), "ja") == 0, "the first answer is not kept for A");
	expect_modes(&app_a, app_a.mode, "", "A stays kana between the answers");
	ime_tells("ja");
	tick();
	expect_modes(&app_a, app_a.mode, "", "and at the last answer");
	check(strcmp(remembered("app:a"), "ja") == 0, "A is remembered in Japanese");
	check(test_ime.asked_count == 0U && test_ime.asked[0] == '\0', "no answer is awaited");
}

/* A language the input method does not have: it tells the one it has, which is kept. */
static void
case_unknown(void)
{
	/* The method changes while B has the keyboard: the new one starts in direct input. */
	mark();
	focus_app(&app_b);
	ime_tells("direct");
	ime_goes();
	ime_comes();
	tick();
	ime_tells("direct");

	/* A remembers "ja", which the new one does not have: it answers with its own. */
	tick();
	mark();
	focus_app(&app_a);
	expect_selects("ja ", "the remembered language is asked for");
	ime_tells("direct");
	tick();
	expect_value(&app_a, KWL_IME_MODE_DIRECT, "A is direct");
	expect_modes(&app_a, app_a.mode, "", "and is told no kana");
	check(strcmp(remembered("app:a"), "direct") == 0, "and is remembered so");
	check(test_ime.asked_count == 0U && test_ime.asked[0] == '\0', "no answer is awaited");
}

/* The input method passed by: the field is redrawn both ways, and a select stays awaited. */
static void
case_bypass(void)
{
	mark();
	ime_tells("ja");
	test_field_surface = app_a.surface;
	kwl_ime_field_changed(&test_server);
	tick();
	check(test_ime.field_mode == KWL_IME_MODE_KANA, "the field is kana");

	/* A select is awaited when a key stays unanswered. */
	ime_select(&test_server, "ja");
	test_ime.watching = 1U;
	test_server.dirty = 0U;
	ime_answer_fired(&test_server, NULL);
	check(test_ime.asked_count == 1U && strcmp(test_ime.asked, "ja") == 0, "passed by: the select is still awaited");
	tick();
	check(test_server.dirty != 0U, "passed by: the field is redrawn");
	check(test_ime.field_mode == KWL_IME_MODE_DIRECT, "and is direct");

	/* Any request of the input method is its answer. */
	test_server.dirty = 0U;
	{
		uint32_t composing = 0U;

		kwl_ime_request(test_status_object, STATUS_REQUEST_COMPOSING, (const unsigned char *)&composing, 4U);
	}
	tick();
	check(test_server.dirty != 0U, "heard again: the field is redrawn");
	check(test_ime.field_mode == KWL_IME_MODE_KANA, "and is kana");
	ime_tells("ja");
	check(test_ime.asked_count == 0U && test_ime.asked[0] == '\0', "no answer is awaited");
	test_field_surface = NULL;
	kwl_ime_field_changed(&test_server);
}

/* Answers every select awaited with the language asked for. */
static void
answer_selects(void)
{
	while (test_ime.asked_count != 0U)
		ime_tells(test_ime.asked);
}

/* Puts A in one language and B in another, B with the keyboard and no answer awaited. */
static void
settle(
	const char *first,
	const char *second)
{
	focus_app(&app_a);
	answer_selects();
	ime_tells(first);
	focus_app(&app_b);
	answer_selects();
	ime_tells(second);
	tick();
}

/* The keyboard moves while the input method is passed by, or goes, with a select awaited. */
static void
case_late(void)
{
	/* B in Japanese; to A in direct input, and passed by before the answer; back to B. */
	settle("direct", "ja");
	mark();
	focus_app(&app_a);
	test_ime.watching = 1U;
	ime_answer_fired(&test_server, NULL);
	focus_app(&app_b);
	tick();
	expect_selects("direct ja ", "B's Japanese is asked for again");

	/* Heard again: it answers both, in order. */
	ime_tells("direct");
	tick();
	ime_tells("ja");
	tick();
	expect_modes(&app_b, app_b.mode, "01", "B is direct while passed by, then kana");
	check(strcmp(remembered("app:a"), "direct") == 0, "A keeps direct input");
	check(strcmp(remembered("app:b"), "ja") == 0, "B keeps Japanese");
	check(test_ime.asked_count == 0U && test_ime.asked[0] == '\0', "no answer is awaited");

	/* The process goes with a select awaited: no answer is coming. */
	focus_app(&app_a);
	test_ime.watching = 1U;
	ime_answer_fired(&test_server, NULL);
	check(test_ime.asked_count == 1U, "the select is awaited");
	ime_goes();
	check(test_ime.asked_count == 0U && test_ime.asked[0] == '\0', "gone: no answer is awaited");
	ime_comes();
	ime_tells("direct");
	tick();
}

/*
 * A language told on its own (by a key or a click, not an answer) that
 * crosses a select.  It cannot be told from the answer.
 */
static void
case_stray(void)
{
	/* To A in Japanese, the other language told before the answer: A ends in Japanese. */
	settle("ja", "direct");
	focus_app(&app_a);
	tick();
	ime_tells("direct");
	tick();
	ime_tells("ja");
	tick();
	expect_value(&app_a, KWL_IME_MODE_KANA, "A is kana at the answer");
	check(strcmp(remembered("app:a"), "ja") == 0, "A is remembered in Japanese");
	check(strcmp(remembered("app:b"), "direct") == 0, "B keeps direct input");
	check(test_ime.asked_count == 0U && test_ime.asked[0] == '\0', "no answer is awaited");

	/*
	 * The keyboard moves on between the two: B is told what the input method
	 * types now.  What is remembered for each is not checked here.
	 */
	settle("ja", "direct");
	focus_app(&app_a);
	tick();
	ime_tells("direct");
	tick();
	focus_app(&app_b);
	tick();
	ime_tells("ja");
	tick();
	expect_value(&app_b, KWL_IME_MODE_KANA, "B types kana");
	check(test_ime.asked_count == 0U && test_ime.asked[0] == '\0', "no answer is awaited");

	/* Both are left in direct input. */
	settle("direct", "direct");
}

/* A connection ending with a select awaited: the desktop's language is asked for over it. */
static void
case_forget(void)
{
	/* The desktop's language is direct input. */
	focus(NULL);
	ime_tells("direct");
	check(strcmp(test_ime.desktop_language, "direct") == 0, "the desktop's language");

	/* A remembers Japanese; its connection ends before the answer. */
	ime_app_find(&test_ime, "app:a")->language[0] = '\0';
	snprintf(ime_app_find(&test_ime, "app:a")->language, 16U, "%s", "ja");
	mark();
	focus_app(&app_a);
	expect_selects("ja ", "A's language is asked for");
	mark();
	kwl_ime_client_gone(&app_a.client);
	expect_selects("direct ", "the desktop's is asked for over it");
	ime_tells("ja");
	ime_tells("direct");
	check(strcmp(test_ime.desktop_language, "direct") == 0, "the desktop keeps direct input");
	check(test_ime.asked_count == 0U && test_ime.asked[0] == '\0', "no answer is awaited");
}

/* A request the compositor refuses, and objects that go. */
static void
case_objects(void)
{
	struct kwl_object *second;
	struct kwl_object *third;
	uint32_t words[2];
	int error;

	/* Another client's text input, an object that is no text input, a short request. */
	error = get_mode(&app_b, app_b.next_id++, app_a.input->id);
	check(error == EPROTO, "another client's text input is refused");
	error = get_mode(&app_b, app_b.next_id++, app_b.surface->id);
	check(error == EPROTO, "an object that is no text input is refused");
	words[0] = app_b.next_id++;
	words[1] = app_b.input->id;
	error = kwl_input_mode_request(app_b.mode_manager, REQUEST_GET_MODE, (const unsigned char *)words, 4U);
	check(error == EPROTO, "a short request is refused");

	/* Two objects of one text input both hear. */
	focus_app(&app_b);
	ime_tells("direct");
	tick();
	second = make_mode(&app_b);
	mark();
	ime_tells("ja");
	tick();
	expect_modes(&app_b, app_b.mode, "1", "the first object hears");
	expect_modes(&app_b, second, "1", "and the second");

	/* A mode object destroyed is told nothing; the other one still hears. */
	error = kwl_input_mode_request(second, REQUEST_MODE_DESTROY, NULL, 0U);
	check(error == 0, "a mode object is destroyed");
	mark();
	ime_tells("direct");
	tick();
	expect_modes(&app_b, app_b.mode, "0", "the other still hears");

	/* The text input goes first: the object hears nothing more, and nothing falls. */
	third = make_mode(&app_b);
	input_request(&app_b, REQUEST_INPUT_DESTROY, NULL, 0U);
	mark();
	ime_tells("ja");
	tick();
	expect_modes(&app_b, app_b.mode, "", "a gone text input's object hears nothing");
	expect_modes(&app_b, third, "", "nor the other");
	error = kwl_input_mode_request(app_b.mode, REQUEST_MODE_DESTROY, NULL, 0U);
	check(error == 0, "the object is destroyed after its text input");
	error = kwl_input_mode_request(third, REQUEST_MODE_DESTROY, NULL, 0U);
	check(error == 0, "and the other");
	tick();
}

/* Checks the offsets of the preedit last sent to an application's text input since the mark. */
static void
expect_preedit(
	struct test_app *app,
	int32_t begin,
	int32_t end,
	const char *what)
{
	unsigned index;
	int good;

	good = 0;
	for (index = test_mark; index < test_event_count; index++) {
		if (test_events[index].client != &app->client || test_events[index].object != app->input->id)
			continue;
		if (test_events[index].opcode != EVENT_PREEDIT)
			continue;
		good = test_events[index].pair[0] == begin && test_events[index].pair[1] == end;
	}

	check(good, what);
}

/*
 * A preedit on no ground goes as it is to a client with a mode object, and
 * as a plain cursor at begin to one without.
 */
static void
case_bare(void)
{
	static struct test_app app_c;

	app_start(&app_c, "c", 4U, 300U);

	mark();
	kwl_text_input_deliver(kwl_text_input_of(app_a.input), "k", 1, -2, NULL, 0U, 0U);
	expect_preedit(&app_a, 1, -2, "bare: a client with a mode object hears the mark");

	mark();
	kwl_text_input_deliver(kwl_text_input_of(app_c.input), "k", 1, -2, NULL, 0U, 0U);
	expect_preedit(&app_c, 1, 1, "bare: a client without one hears a cursor");
}

int
main(void)
{
	/* The server, the input method and two applications with a window and a text input. */
	test_server.ime = &test_ime;
	test_method_client.server = &test_server;
	test_method_client.number = 1U;
	test_method_client.ime = 1U;
	test_method_next = 10U;
	snprintf(test_ime.language, sizeof(test_ime.language), "%s", "direct");
	ime_comes();
	app_start(&app_a, "a", 2U, 100U);
	app_start(&app_b, "b", 3U, 200U);

	case_values();
	case_bare();
	case_asked();
	case_unknown();
	case_bypass();
	case_late();
	case_stray();
	case_forget();
	case_objects();

	fprintf(stderr, "input-mode host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
