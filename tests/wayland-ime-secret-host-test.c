/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the path from an application's secret field to the input
 * method: the real text inputs (text-input.c) and input method
 * (input-method.c) with the predicates (input-secret.c, secret-log.c), and
 * the rest of the compositor faked.  A text input goes from an ordinary
 * field to a secret one and back, each move one enable and commit.  While
 * the field is secret the input method hears nothing of it (no activate, no
 * surrounding text, no content type), takes no key, and the input is secret
 * from the commit on, without a moment in between.  And what an application
 * shows composed when the compositor's own field or another window takes
 * over is committed to it once, not at all when it turned its input off.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -Iapps/keiland/include -no-pie \
 *    -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-ime-secret-host-test.c \
 *    userland/desktop/wayland/text-input.c \
 *    userland/desktop/wayland/input-method.c \
 *    userland/desktop/wayland/input-secret.c \
 *    userland/desktop/wayland/secret-log.c \
 *    userland/desktop/wayland/client-units.c -o <out> && <out>
 */

#include "userland/desktop/wayland/ime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The requests of zwp_text_input_manager_v3 and zwp_text_input_v3 sent. */
#define REQUEST_GET_TEXT_INPUT		1U
#define REQUEST_ENABLE			1U
#define REQUEST_SET_SURROUNDING		3U
#define REQUEST_SET_CONTENT_TYPE	5U
#define REQUEST_SET_CURSOR_RECTANGLE	6U
#define REQUEST_COMMIT			7U

/* The events of zwp_text_input_v3 heard, and its disable request. */
#define REQUEST_DISABLE			2U
#define EVENT_COMMIT_STRING		3U

/* The events of zwp_input_method_v2 heard. */
#define EVENT_ACTIVATE			0U
#define EVENT_DEACTIVATE		1U
#define EVENT_SURROUNDING		2U
#define EVENT_CONTENT_TYPE		4U

/* The content type of a password field: hidden and sensitive, a password. */
#define SECRET_HINT			0xc0U
#define SECRET_PURPOSE			8U

/* The most events remembered. */
#define EVENT_LIMIT			64U

/* The server, the application, its window, the input method and the records of the objects. */
static struct kwl_server test_server;
static struct kwl_client test_client;
static struct kwl_client test_method_client;
static struct kwl_object test_window;
static struct kwl_object test_manager;
static struct kwl_object test_input_object;
static struct kwl_object test_method_object;
static struct kwl_object test_grab_object;
static struct kwl_ime test_ime;

/* The window that owns the compositor's own field while one is edited, and another window. */
static struct kwl_object *test_field_surface;
static struct kwl_object test_other_window;
static struct kwl_client test_other_client;

/* The texts committed to the application since the count was cleared. */
static unsigned test_commits;

/* The events the input method heard, and whether the input was secret at each. */
static unsigned test_opcodes[EVENT_LIMIT];
static int test_event_secret[EVENT_LIMIT];
static unsigned test_events;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the compositor's other parts that the path reaches. */
int kwl_system_dialog_showing(void) { return 0; }
int kwl_network_secret(void) { return 0; }
int kwl_key_view_draining(struct kwl_server *server) { (void)server; return 0; }
int kwl_home_field_state(struct kwl_server *server, char *text, size_t size, int32_t *cursor, int32_t *anchor, int32_t *rectangle) { (void)server; (void)text; (void)size; (void)cursor; (void)anchor; (void)rectangle; return 0; }
struct kwl_object *kwl_titlebar_field_surface(struct kwl_server *server) { return server->focus == test_field_surface ? test_field_surface : NULL; }
int kwl_titlebar_field_state(struct kwl_server *server, char *text, size_t size, int32_t *cursor, int32_t *anchor, int32_t *rectangle) { (void)server; (void)size; text[0] = '\0'; *cursor = 0; *anchor = 0; memset(rectangle, 0, 4U * sizeof(*rectangle)); return 1; }
void kwl_keyboard_focus_leaving(struct kwl_server *server) { (void)server; }
int kwl_desktop_is(const struct kwl_object *surface) { (void)surface; return 0; }
uint32_t kwl_next_serial(struct kwl_server *server) { (void)server; return 1U; }
uint64_t kwl_milliseconds(void) { return 1000U; }
void kwl_timer_set(struct kwl_server *server, struct kwl_timer *timer, uint64_t when) { (void)server; (void)timer; (void)when; }

/* The object a request makes: the application's text input. */
struct kwl_object *
kwl_create(
	struct kwl_client *client,
	uint32_t id,
	enum kwl_kind kind,
	uint32_t version)
{
	test_input_object.client = client;
	test_input_object.id = id;
	test_input_object.kind = kind;
	test_input_object.version = version;
	return &test_input_object;
}

/* Remembers what the input method is sent. */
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
	if (client == &test_client && object == test_input_object.id && opcode == EVENT_COMMIT_STRING)
		test_commits++;
	if (client != &test_method_client || object != test_method_object.id || test_events >= EVENT_LIMIT)
		return 0;

	test_opcodes[test_events] = opcode;
	test_event_secret[test_events] = kwl_input_secret(&test_server);
	test_events++;
	return 0;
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

/* How many of the events since a mark have an opcode. */
static unsigned
heard(
	unsigned since,
	unsigned opcode)
{
	unsigned count;
	unsigned index;

	count = 0U;
	for (index = since; index < test_events; index++) {
		if (test_opcodes[index] == opcode)
			count++;
	}

	return count;
}

/* Sends one request of the text input. */
static void
request(
	uint32_t opcode,
	const void *bytes,
	size_t size)
{
	int error;

	error = kwl_text_input_request(&test_input_object, opcode, bytes, size);
	check(error == 0, "the request is taken");
}

/* Sends the surrounding text "abc" with the cursor at its end. */
static void
send_surrounding(void)
{
	unsigned char bytes[16];
	uint32_t word;

	/* A string: its length with the NUL, the bytes padded to four, then cursor and anchor. */
	memset(bytes, 0, sizeof(bytes));
	word = 4U;
	memcpy(bytes, &word, 4U);
	memcpy(bytes + 4, "abc", 4U);
	word = 3U;
	memcpy(bytes + 8, &word, 4U);
	memcpy(bytes + 12, &word, 4U);
	request(REQUEST_SET_SURROUNDING, bytes, sizeof(bytes));
}

/* Sends the content type. */
static void
send_content_type(
	uint32_t hint,
	uint32_t purpose)
{
	uint32_t words[2];

	words[0] = hint;
	words[1] = purpose;
	request(REQUEST_SET_CONTENT_TYPE, words, sizeof(words));
}

/* Moves to an ordinary field: enable, its text and content type, one commit. */
static void
move_to_ordinary(void)
{
	request(REQUEST_ENABLE, NULL, 0U);
	send_content_type(0U, 0U);
	send_surrounding();
	request(REQUEST_COMMIT, NULL, 0U);
}

/* Moves to a secret field: enable, the content type and the caret, one commit. */
static void
move_to_secret(void)
{
	int32_t rectangle[4] = { 1, 2, 3, 4 };

	request(REQUEST_ENABLE, NULL, 0U);
	send_content_type(SECRET_HINT, SECRET_PURPOSE);
	request(REQUEST_SET_CURSOR_RECTANGLE, rectangle, sizeof(rectangle));
	request(REQUEST_COMMIT, NULL, 0U);
}

/* Ordinary, then secret, then ordinary. */
static void
case_path(void)
{
	uint32_t words[2];
	int32_t rectangle[4] = { 5, 6, 7, 8 };
	unsigned since;
	unsigned index;
	int grabbed;

	/* The manager's get_text_input: the application's text input, entered. */
	words[0] = 40U;
	words[1] = 41U;
	check(kwl_text_input_request(&test_manager, REQUEST_GET_TEXT_INPUT, (const unsigned char *)words, sizeof(words)) == 0, "a text input is made");

	/* The ordinary field: the input method is activated for it and takes the keys. */
	since = test_events;
	move_to_ordinary();
	check(heard(since, EVENT_ACTIVATE) == 1U, "the ordinary field activates the input method");
	check(heard(since, EVENT_SURROUNDING) == 1U, "it hears the surrounding text");
	check(heard(since, EVENT_CONTENT_TYPE) == 1U, "it hears the content type");
	check(!kwl_input_secret(&test_server), "the ordinary field is no secret");
	grabbed = kwl_ime_key_grab(&test_server, 1U, 30U, 1U, 0);
	check(grabbed == 1, "the input method takes a key");

	/* The secret field, in one commit: the input method is let go and hears nothing of it. */
	since = test_events;
	move_to_secret();
	check(kwl_input_secret(&test_server), "the field is secret at its commit");
	check(heard(since, EVENT_DEACTIVATE) == 1U, "the input method is let go");
	check(heard(since, EVENT_ACTIVATE) == 0U, "a secret field does not activate it");
	check(heard(since, EVENT_SURROUNDING) == 0U, "no surrounding text of a secret field");
	check(heard(since, EVENT_CONTENT_TYPE) == 0U, "no content type of a secret field");
	for (index = since; index < test_events; index++)
		check(test_event_secret[index], "the input is secret while the input method is let go");
	grabbed = kwl_ime_key_grab(&test_server, 2U, 31U, 1U, 0);
	check(grabbed == 0, "the input method takes no key of a secret field");

	/* A commit that only moves the caret keeps the field secret. */
	since = test_events;
	request(REQUEST_SET_CURSOR_RECTANGLE, rectangle, sizeof(rectangle));
	request(REQUEST_COMMIT, NULL, 0U);
	check(kwl_input_secret(&test_server), "a caret's commit keeps the field secret");
	check(test_events == since, "and tells the input method nothing");

	/* Another secret field, with text sent though it must not be. */
	since = test_events;
	move_to_secret();
	send_surrounding();
	request(REQUEST_COMMIT, NULL, 0U);
	check(kwl_input_secret(&test_server), "secret after another secret field");
	check(heard(since, EVENT_SURROUNDING) == 0U, "no text of a secret field reaches the input method");
	check(test_events == since, "no event at all between secret fields");

	/* The ordinary field again. */
	since = test_events;
	move_to_ordinary();
	check(!kwl_input_secret(&test_server), "no secret after the ordinary field");
	check(heard(since, EVENT_ACTIVATE) == 1U, "the input method is activated again");
	check(heard(since, EVENT_SURROUNDING) == 1U, "with the text");
	grabbed = kwl_ime_key_grab(&test_server, 3U, 32U, 1U, 0);
	check(grabbed == 1, "and takes keys again");
}

/* A composed text the application shows is committed once when another takes over, not after it turned its input off. */
static void
case_composed(void)
{
	/* The compositor's own field takes over from the application. */
	move_to_ordinary();
	test_ime.preedit_shown = strdup("kana");
	test_commits = 0U;
	test_field_surface = &test_window;
	kwl_ime_field_changed(&test_server);
	check(test_commits == 1U, "the compositor's field takes over: one commit to the application");
	check(test_ime.preedit_shown == NULL, "and nothing is left composed");
	test_field_surface = NULL;
	kwl_ime_field_changed(&test_server);

	/* The application turns its input off as the compositor's field takes over: it has committed it itself. */
	move_to_ordinary();
	test_ime.preedit_shown = strdup("kana");
	test_commits = 0U;
	test_field_surface = &test_window;
	request(REQUEST_DISABLE, NULL, 0U);
	request(REQUEST_COMMIT, NULL, 0U);
	check(test_commits == 0U, "an input turned off gets no commit");
	test_field_surface = NULL;
	kwl_ime_field_changed(&test_server);

	/* The keyboard goes to another window. */
	move_to_ordinary();
	test_ime.preedit_shown = strdup("kana");
	test_commits = 0U;
	test_server.focus = &test_other_window;
	kwl_ime_focus(&test_server, &test_window);
	check(test_commits == 1U, "the keyboard moves to another window: one commit");
}

int
main(void)
{
	/* The server, the focused window and the application that owns it. */
	test_server.ime = &test_ime;
	test_server.focus = &test_window;
	test_window.client = &test_client;
	test_window.id = 20U;
	test_client.server = &test_server;
	test_client.number = 1U;
	test_manager.client = &test_client;
	test_manager.version = 1U;
	test_other_window.client = &test_other_client;
	test_other_window.id = 21U;
	test_other_client.server = &test_server;
	test_other_client.number = 3U;

	/* The input method: its method object and keyboard grab, composing Japanese. */
	test_method_client.server = &test_server;
	test_method_client.number = 2U;
	test_method_object.client = &test_method_client;
	test_method_object.id = 30U;
	test_grab_object.client = &test_method_client;
	test_grab_object.id = 31U;
	test_ime.method = &test_method_object;
	test_ime.grab = &test_grab_object;
	snprintf(test_ime.language, sizeof(test_ime.language), "%s", "ja");

	case_path();
	case_composed();

	fprintf(stderr, "ime-secret host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
