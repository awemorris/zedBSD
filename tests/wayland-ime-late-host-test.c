/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the compositor's handling of an input method's commit serial:
 * the real text inputs (text-input.c) and input method (input-method.c), with
 * the rest of the compositor faked.  A commit whose serial names a done from
 * before the current text input's activation is dropped (its pending state is
 * still cleared), while a commit from the same activation is delivered even
 * after many state updates, across serial wraparound, and after the input
 * method reconnects with its count starting from zero.
 *
 *   sh tests/wayland-ime-late-host-test.sh
 */

#include "userland/desktop/wayland/ime.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The requests of zwp_text_input_manager_v3 and zwp_text_input_v3 sent. */
#define INPUT_MANAGER_GET_TEXT_INPUT	1U
#define INPUT_DESTROY			0U
#define INPUT_ENABLE			1U
#define INPUT_DISABLE			2U
#define INPUT_SET_SURROUNDING		3U
#define INPUT_SET_CONTENT_TYPE		5U
#define INPUT_SET_CURSOR_RECTANGLE	6U
#define INPUT_COMMIT			7U

/* The events of zwp_text_input_v3 observed. */
#define INPUT_EVENT_PREEDIT_STRING	2U
#define INPUT_EVENT_COMMIT_STRING	3U
#define INPUT_EVENT_DELETE_SURROUNDING	4U
#define INPUT_EVENT_DONE		5U

/* The requests and events of zwp_input_method_manager_v2 and zwp_input_method_v2. */
#define IME_MANAGER_GET_INPUT_METHOD	0U
#define IME_METHOD_COMMIT_STRING	0U
#define IME_METHOD_SET_PREEDIT_STRING	1U
#define IME_METHOD_DELETE_SURROUNDING	2U
#define IME_METHOD_COMMIT		3U
#define IME_EVENT_ACTIVATE		0U
#define IME_EVENT_DEACTIVATE		1U
#define IME_EVENT_DONE			5U

/* The content type of a password field. */
#define SECRET_HINT			0xc0U
#define SECRET_PURPOSE			8U

/* Buffer sizes and test iteration counts. */
#define SAID_MAX			2048U
#define POOL_LIMIT			16U
#define STATE_UPDATES			40U
#define FAST_TYPED			40U

/* The server, two application clients and their windows, and two input method clients. */
static struct kwl_server test_server;
static struct kwl_client test_client1;
static struct kwl_client test_client2;
static struct kwl_client test_ime_client1;
static struct kwl_client test_ime_client2;
static struct kwl_object test_window1;
static struct kwl_object test_window2;
static struct kwl_object test_text_manager1;
static struct kwl_object test_text_manager2;
static struct kwl_object test_ime_manager;
static struct kwl_ime test_ime;

/* Pool of objects created by kwl_create during one test case. */
static struct kwl_object test_pool[POOL_LIMIT];
static unsigned test_pool_used;

/* Live application text input objects created in the current test case. */
static struct kwl_object *test_input1;
static struct kwl_object *test_input2;

/* State of the faked compositor fields (App Home search and titlebar field). */
static int test_home_active;
static struct kwl_object *test_field_surface;

/* Events delivered to each application text input and to the compositor's own fields. */
static char test_said1[SAID_MAX];
static char test_said2[SAID_MAX];
static char test_said_titlebar[SAID_MAX];
static char test_said_home[SAID_MAX];

/* Counts of events sent to the active input method object. */
static uint32_t test_ime_dones;
static unsigned test_ime_activates;
static unsigned test_ime_deactivates;

/* Total checks executed and failures recorded. */
static unsigned test_checks;
static unsigned test_failures;

static void check(int passed, const char *what);
static void check_text(char *buffer, const char *expected, const char *what);
static void append_text(char *buffer, size_t size, const char *text);
static void append_event_string(char *buffer, size_t size, const char *prefix, const unsigned char *payload, size_t payload_size);
static void cleanup_case(void);
static void start_case(uint32_t initial_done_count);
static void bind_input_method(struct kwl_client *client, uint32_t id);
static struct kwl_object *create_text_input(struct kwl_object *manager, uint32_t id);
static void input_req(struct kwl_object *input, uint32_t opcode, const void *bytes, size_t size);
static void input_set_surrounding(struct kwl_object *input, const char *text);
static void input_set_content_type(struct kwl_object *input, uint32_t hint, uint32_t purpose);
static void input_set_cursor(struct kwl_object *input, int32_t x, int32_t y);
static void input_enable(struct kwl_object *input);
static void input_disable(struct kwl_object *input);
static void input_secret(struct kwl_object *input);
static void ime_commit_string(const char *text);
static void ime_set_preedit(const char *text, int32_t begin, int32_t end);
static void ime_delete_surrounding(uint32_t before, uint32_t after);
static void ime_commit(uint32_t serial);
static void case_disable_enable(void);
static void case_same_activation_stale(void);
static void case_fast_typing(void);
static void case_focus_move(void);
static void case_compositor_fields(void);
static void case_secret_roundtrip(void);
static void case_ime_restart(void);
static void case_dropped_pending_cleared(void);
static void case_lost_pending(void);
static void case_wraparound(void);

/* Fakes of compositor helpers reached by text-input.c and input-method.c. */
int
kwl_home_field_state(
	struct kwl_server *server,
	char *text,
	size_t size,
	int32_t *cursor,
	int32_t *anchor,
	int32_t *rectangle)
{
	(void)server;
	if (!test_home_active)
		return 0;

	/* Reports an empty search field while App Home is active. */
	if (size > 0U)
		text[0] = '\0';

	/* Clears cursor, anchor and rectangle for the empty field. */
	*cursor = 0;
	*anchor = 0;
	memset(rectangle, 0, 4U * sizeof(*rectangle));

	/* Succeeded: Home search field state reported. */
	return 1;
}

void
kwl_home_field_input(
	struct kwl_server *server,
	const char *preedit,
	int32_t begin,
	int32_t end,
	const char *commit,
	uint32_t before)
{
	char piece[256];

	(void)server;
	(void)begin;
	(void)end;

	/* Records preedit delivered to Home's search field. */
	if (preedit != NULL && preedit[0] != '\0') {
		snprintf(piece, sizeof(piece), "preedit(%s)", preedit);
		append_text(test_said_home, sizeof(test_said_home), piece);
	}

	/* Records commit delivered to Home's search field. */
	if (commit != NULL && commit[0] != '\0') {
		snprintf(piece, sizeof(piece), "commit(%s)", commit);
		append_text(test_said_home, sizeof(test_said_home), piece);
	}

	/* Records deletion delivered to Home's search field. */
	if (before != 0U) {
		snprintf(piece, sizeof(piece), "delete(%u)", (unsigned)before);
		append_text(test_said_home, sizeof(test_said_home), piece);
	}
}

struct kwl_object *
kwl_titlebar_field_surface(
	struct kwl_server *server)
{
	/* Titlebar field is active only on the focused window and while Home is closed. */
	if (test_home_active)
		return NULL;
	if (test_field_surface != NULL && server->focus == test_field_surface)
		return test_field_surface;

	return NULL;
}

int
kwl_titlebar_field_state(
	struct kwl_server *server,
	char *text,
	size_t size,
	int32_t *cursor,
	int32_t *anchor,
	int32_t *rectangle)
{
	(void)server;

	/* Reports an empty titlebar field. */
	if (size > 0U)
		text[0] = '\0';

	/* Clears cursor, anchor and rectangle for the empty field. */
	*cursor = 0;
	*anchor = 0;
	memset(rectangle, 0, 4U * sizeof(*rectangle));

	/* Succeeded: titlebar field state reported. */
	return 1;
}

void
kwl_titlebar_field_input(
	struct kwl_server *server,
	const char *preedit,
	int32_t begin,
	int32_t end,
	const char *commit,
	uint32_t before,
	uint32_t after)
{
	char piece[256];

	(void)server;
	(void)begin;
	(void)end;

	/* Records preedit delivered to the titlebar field. */
	if (preedit != NULL && preedit[0] != '\0') {
		snprintf(piece, sizeof(piece), "preedit(%s)", preedit);
		append_text(test_said_titlebar, sizeof(test_said_titlebar), piece);
	}

	/* Records commit delivered to the titlebar field. */
	if (commit != NULL && commit[0] != '\0') {
		snprintf(piece, sizeof(piece), "commit(%s)", commit);
		append_text(test_said_titlebar, sizeof(test_said_titlebar), piece);
	}

	/* Records deletion delivered to the titlebar field. */
	if (before != 0U || after != 0U) {
		snprintf(piece, sizeof(piece), "delete(%u,%u)", (unsigned)before, (unsigned)after);
		append_text(test_said_titlebar, sizeof(test_said_titlebar), piece);
	}
}

void
kwl_keyboard_focus_leaving(
	struct kwl_server *server)
{
	(void)server;
}

void
kwl_keyboard_text_input_gone(
	struct kwl_server *server,
	struct kwl_text_input *input)
{
	(void)server;
	(void)input;
}

int
kwl_desktop_is(
	const struct kwl_object *surface)
{
	(void)surface;
	return 0;
}

int
kwl_log_frames(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

uint64_t
kwl_milliseconds(void)
{
	return 1000U;
}

void
kwl_timer_set(
	struct kwl_server *server,
	struct kwl_timer *timer,
	uint64_t when)
{
	(void)server;
	(void)timer;
	(void)when;
}

void
kwl_client_fail(
	struct kwl_client *client)
{
	client->fatal = 1;
}

void
kwl_seat_key_deliver(
	struct kwl_server *server,
	uint32_t time,
	uint32_t key,
	uint32_t state)
{
	(void)server;
	(void)time;
	(void)key;
	(void)state;
}

/* Allocates one object from the test pool. */
struct kwl_object *
kwl_create(
	struct kwl_client *client,
	uint32_t id,
	enum kwl_kind kind,
	uint32_t version)
{
	struct kwl_object *object;

	/* Pool exhaustion fails the object creation. */
	if (test_pool_used >= POOL_LIMIT)
		return NULL;

	/* Initializes the pooled object. */
	object = &test_pool[test_pool_used];
	test_pool_used++;
	memset(object, 0, sizeof(*object));
	object->client = client;
	object->id = id;
	object->kind = kind;
	object->version = version;

	/* Succeeded: returns the created object. */
	return object;
}

/* Marks an object dead and notifies the IME subsystem. */
void
kwl_object_destroy(
	struct kwl_object *object)
{
	/* Notifies text-input and input-method cleanup just as objects.c does. */
	object->dead = 1;
	kwl_ime_object_gone(object);
}

/* Records events emitted to the applications and to the input method. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	const unsigned char *bytes;
	char *target;
	char piece[64];
	uint32_t word0;
	uint32_t word1;

	bytes = payload;

	/* Tracks events sent to the active input method object. */
	if (test_ime.method != NULL &&
	    client == test_ime.method->client &&
	    object == test_ime.method->id) {
		if (opcode == IME_EVENT_ACTIVATE)
			test_ime_activates++;
		else if (opcode == IME_EVENT_DEACTIVATE)
			test_ime_deactivates++;
		else if (opcode == IME_EVENT_DONE)
			test_ime_dones++;
		return 0;
	}

	/* Selects the log buffer of the target application text input. */
	target = NULL;
	if (test_input1 != NULL &&
	    client == test_input1->client &&
	    object == test_input1->id) {
		target = test_said1;
	} else if (test_input2 != NULL &&
		   client == test_input2->client &&
		   object == test_input2->id) {
		target = test_said2;
	}

	/* Ignores events addressed to other objects. */
	if (target == NULL)
		return 0;

	/* Decodes the text input events sent to the application. */
	switch (opcode) {
	case INPUT_EVENT_PREEDIT_STRING:
		append_event_string(target, SAID_MAX, "preedit", bytes, size);
		break;
	case INPUT_EVENT_COMMIT_STRING:
		append_event_string(target, SAID_MAX, "commit", bytes, size);
		break;
	case INPUT_EVENT_DELETE_SURROUNDING:
		if (size >= 8U) {
			memcpy(&word0, bytes, 4U);
			memcpy(&word1, bytes + 4U, 4U);
			snprintf(piece, sizeof(piece), "delete(%u,%u)", (unsigned)word0, (unsigned)word1);
			append_text(target, SAID_MAX, piece);
		}
		break;
	case INPUT_EVENT_DONE:
		if (size >= 4U) {
			memcpy(&word0, bytes, 4U);
			snprintf(piece, sizeof(piece), "done(%u)", (unsigned)word0);
			append_text(target, SAID_MAX, piece);
		}
		break;
	default:
		break;
	}

	/* Succeeded: event recorded. */
	return 0;
}

/* Runs every test case and reports totals. */
int
main(void)
{
	/* Executes all cases in sequence, each with a clean state. */
	case_disable_enable();
	case_same_activation_stale();
	case_fast_typing();
	case_focus_move();
	case_compositor_fields();
	case_secret_roundtrip();
	case_ime_restart();
	case_dropped_pending_cleared();
	case_lost_pending();
	case_wraparound();
	cleanup_case();

	/* Reports total checks and failures. */
	printf("wayland-ime-late-host-test: %u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: all checks passed. */
	return 0;
}

/* Records one Boolean check. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL: %s\n", what);
	}
}

/* Compares a recorded event buffer with expected output and clears it. */
static void
check_text(
	char *buffer,
	const char *expected,
	const char *what)
{
	int order;

	/* Checks equality and reports mismatches. */
	test_checks++;
	order = strcmp(buffer, expected);
	if (order != 0) {
		test_failures++;
		printf("FAIL: %s\n  given    \"%s\"\n  expected \"%s\"\n", what, buffer, expected);
	}

	/* Resets the buffer for the next check. */
	buffer[0] = '\0';
}

/* Appends a string to a fixed-size log buffer. */
static void
append_text(
	char *buffer,
	size_t size,
	const char *text)
{
	size_t used;

	used = strlen(buffer);
	if (used + 1U >= size)
		return;

	snprintf(buffer + used, size - used, "%s", text);
}

/* Decodes a Wayland string payload and appends prefix(text) to a log buffer. */
static void
append_event_string(
	char *buffer,
	size_t size,
	const char *prefix,
	const unsigned char *payload,
	size_t payload_size)
{
	uint32_t length;
	char piece[256];

	/* A length of zero denotes a null string. */
	if (payload_size < 4U)
		return;

	memcpy(&length, payload, 4U);
	if (length == 0U || 4U + (size_t)length > payload_size) {
		snprintf(piece, sizeof(piece), "%s()", prefix);
		append_text(buffer, size, piece);
		return;
	}

	/* Formats the NUL-terminated string. */
	snprintf(piece, sizeof(piece), "%s(%s)", prefix, (const char *)(payload + 4U));
	append_text(buffer, size, piece);
}

/* Destroys live text inputs and frees strings held in test_ime. */
static void
cleanup_case(void)
{
	/* Removes live text input records from text-input.c's global list. */
	if (test_input1 != NULL && !test_input1->dead)
		kwl_text_input_request(test_input1, INPUT_DESTROY, NULL, 0U);

	if (test_input2 != NULL && !test_input2->dead)
		kwl_text_input_request(test_input2, INPUT_DESTROY, NULL, 0U);

	/* Drops the local pointers to destroyed text inputs. */
	test_input1 = NULL;
	test_input2 = NULL;

	/* Frees any text buffers still owned by the test IME state. */
	free(test_ime.pending_commit);
	free(test_ime.pending_preedit);
	free(test_ime.preedit_shown);
	test_ime.pending_commit = NULL;
	test_ime.pending_preedit = NULL;
	test_ime.preedit_shown = NULL;
}

/* Resets all state for a fresh test case and binds the initial input method. */
static void
start_case(
	uint32_t initial_done_count)
{
	/* Cleans up any records left by the previous case. */
	cleanup_case();

	/* Clears the server, clients, objects and log buffers. */
	memset(&test_server, 0, sizeof(test_server));
	memset(&test_client1, 0, sizeof(test_client1));
	memset(&test_client2, 0, sizeof(test_client2));
	memset(&test_ime_client1, 0, sizeof(test_ime_client1));
	memset(&test_ime_client2, 0, sizeof(test_ime_client2));
	memset(&test_window1, 0, sizeof(test_window1));
	memset(&test_window2, 0, sizeof(test_window2));
	memset(&test_text_manager1, 0, sizeof(test_text_manager1));
	memset(&test_text_manager2, 0, sizeof(test_text_manager2));
	memset(&test_ime_manager, 0, sizeof(test_ime_manager));
	memset(&test_ime, 0, sizeof(test_ime));
	test_pool_used = 0U;
	test_home_active = 0;
	test_field_surface = NULL;
	test_said1[0] = '\0';
	test_said2[0] = '\0';
	test_said_titlebar[0] = '\0';
	test_said_home[0] = '\0';
	test_ime_dones = 0U;
	test_ime_activates = 0U;
	test_ime_deactivates = 0U;

	/* Wires up the server and two application clients with their windows. */
	test_server.ime = &test_ime;
	test_server.focus = &test_window1;

	test_client1.server = &test_server;
	test_client1.number = 1U;
	test_window1.client = &test_client1;
	test_window1.id = 20U;
	test_window1.kind = KWL_SURFACE;
	test_text_manager1.client = &test_client1;
	test_text_manager1.kind = KWL_TEXT_INPUT_MANAGER;
	test_text_manager1.version = 1U;

	test_client2.server = &test_server;
	test_client2.number = 2U;
	test_window2.client = &test_client2;
	test_window2.id = 21U;
	test_window2.kind = KWL_SURFACE;
	test_text_manager2.client = &test_client2;
	test_text_manager2.kind = KWL_TEXT_INPUT_MANAGER;
	test_text_manager2.version = 1U;

	/* Wires up the input method clients and binds the first input method object. */
	test_ime_client1.server = &test_server;
	test_ime_client1.number = 10U;
	test_ime_client1.ime = 1;
	test_ime_client2.server = &test_server;
	test_ime_client2.number = 11U;
	test_ime_client2.ime = 1;
	snprintf(test_ime.language, sizeof(test_ime.language), "%s", "ja");
	bind_input_method(&test_ime_client1, 30U);

	/* Places done_count at the requested starting point for wraparound cases. */
	test_ime.done_count = initial_done_count;
	test_ime_dones = initial_done_count;
}

/* Creates a zwp_input_method_v2 for an input method client through kwl_ime_request. */
static void
bind_input_method(
	struct kwl_client *client,
	uint32_t id)
{
	uint32_t words[2];
	int error;

	/* Prepares the manager object for this client and requests get_input_method. */
	test_ime.client = client;
	test_ime_manager.client = client;
	test_ime_manager.id = 100U;
	test_ime_manager.kind = KWL_INPUT_METHOD_MANAGER;
	test_ime_manager.version = 1U;
	test_ime_dones = 0U;
	test_ime_activates = 0U;
	test_ime_deactivates = 0U;

	words[0] = 1U;
	words[1] = id;
	error = kwl_ime_request(&test_ime_manager,
				IME_MANAGER_GET_INPUT_METHOD,
				(const unsigned char *)words,
				sizeof(words));
	check(error == 0, "get_input_method succeeds");
	check(test_ime.method != NULL, "input method object is registered");
}

/* Creates a zwp_text_input_v3 for an application client. */
static struct kwl_object *
create_text_input(
	struct kwl_object *manager,
	uint32_t id)
{
	uint32_t words[2];
	unsigned before;
	int error;

	/* Sends get_text_input and captures the created object from the pool. */
	before = test_pool_used;
	words[0] = id;
	words[1] = 1U;
	error = kwl_text_input_request(manager,
				       INPUT_MANAGER_GET_TEXT_INPUT,
				       (const unsigned char *)words,
				       sizeof(words));
	check(error == 0, "get_text_input succeeds");
	check(test_pool_used == before + 1U, "one text input object was created");
	if (test_pool_used <= before)
		return NULL;

	/* Succeeded: returns the created text input object. */
	return &test_pool[before];
}

/* Sends one request on a zwp_text_input_v3 object. */
static void
input_req(
	struct kwl_object *input,
	uint32_t opcode,
	const void *bytes,
	size_t size)
{
	int error;

	error = kwl_text_input_request(input, opcode, bytes, size);
	check(error == 0, "text input request succeeds");
}

/* Sends set_surrounding_text on a zwp_text_input_v3 object. */
static void
input_set_surrounding(
	struct kwl_object *input,
	const char *text)
{
	unsigned char bytes[128];
	uint32_t length;
	uint32_t cursor;
	size_t padded;

	/* Encodes length, padded NUL-terminated string, cursor and anchor. */
	length = (uint32_t)strlen(text) + 1U;
	padded = ((size_t)length + 3U) & ~(size_t)3U;
	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes, &length, 4U);
	memcpy(bytes + 4U, text, length);
	cursor = length - 1U;
	memcpy(bytes + 4U + padded, &cursor, 4U);
	memcpy(bytes + 4U + padded + 4U, &cursor, 4U);
	input_req(input, INPUT_SET_SURROUNDING, bytes, 4U + padded + 8U);
}

/* Sends set_content_type on a zwp_text_input_v3 object. */
static void
input_set_content_type(
	struct kwl_object *input,
	uint32_t hint,
	uint32_t purpose)
{
	uint32_t words[2];

	words[0] = hint;
	words[1] = purpose;
	input_req(input, INPUT_SET_CONTENT_TYPE, words, sizeof(words));
}

/* Sends set_cursor_rectangle on a zwp_text_input_v3 object. */
static void
input_set_cursor(
	struct kwl_object *input,
	int32_t x,
	int32_t y)
{
	int32_t rect[4];

	rect[0] = x;
	rect[1] = y;
	rect[2] = 1;
	rect[3] = 16;
	input_req(input, INPUT_SET_CURSOR_RECTANGLE, rect, sizeof(rect));
}

/* Enables an ordinary field and commits. */
static void
input_enable(
	struct kwl_object *input)
{
	input_req(input, INPUT_ENABLE, NULL, 0U);
	input_set_content_type(input, 0U, 0U);
	input_set_surrounding(input, "abc");
	input_req(input, INPUT_COMMIT, NULL, 0U);
}

/* Disables a text input and commits. */
static void
input_disable(
	struct kwl_object *input)
{
	input_req(input, INPUT_DISABLE, NULL, 0U);
	input_req(input, INPUT_COMMIT, NULL, 0U);
}

/* Enables a password field and commits. */
static void
input_secret(
	struct kwl_object *input)
{
	input_req(input, INPUT_ENABLE, NULL, 0U);
	input_set_content_type(input, SECRET_HINT, SECRET_PURPOSE);
	input_req(input, INPUT_COMMIT, NULL, 0U);
}

/* Sends zwp_input_method_v2.commit_string from the active input method. */
static void
ime_commit_string(
	const char *text)
{
	unsigned char bytes[128];
	uint32_t length;
	size_t padded;
	int error;

	/* Encodes length and padded NUL-terminated string. */
	length = (uint32_t)strlen(text) + 1U;
	padded = ((size_t)length + 3U) & ~(size_t)3U;
	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes, &length, 4U);
	memcpy(bytes + 4U, text, length);
	error = kwl_ime_request(test_ime.method, IME_METHOD_COMMIT_STRING, bytes, 4U + padded);
	check(error == 0, "input method commit_string succeeds");
}

/* Sends zwp_input_method_v2.set_preedit_string from the active input method. */
static void
ime_set_preedit(
	const char *text,
	int32_t begin,
	int32_t end)
{
	unsigned char bytes[128];
	uint32_t length;
	size_t padded;
	int error;

	/* Encodes length, padded NUL-terminated string, cursor begin and end. */
	length = (uint32_t)strlen(text) + 1U;
	padded = ((size_t)length + 3U) & ~(size_t)3U;
	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes, &length, 4U);
	memcpy(bytes + 4U, text, length);
	memcpy(bytes + 4U + padded, &begin, 4U);
	memcpy(bytes + 4U + padded + 4U, &end, 4U);
	error = kwl_ime_request(test_ime.method, IME_METHOD_SET_PREEDIT_STRING, bytes, 4U + padded + 8U);
	check(error == 0, "input method set_preedit_string succeeds");
}

/* Sends zwp_input_method_v2.delete_surrounding_text from the active input method. */
static void
ime_delete_surrounding(
	uint32_t before,
	uint32_t after)
{
	uint32_t words[2];
	int error;

	words[0] = before;
	words[1] = after;
	error = kwl_ime_request(test_ime.method,
				IME_METHOD_DELETE_SURROUNDING,
				(const unsigned char *)words,
				sizeof(words));
	check(error == 0, "input method delete_surrounding_text succeeds");
}

/* Sends zwp_input_method_v2.commit with a serial from the active input method. */
static void
ime_commit(
	uint32_t serial)
{
	uint32_t word;
	int error;

	word = serial;
	error = kwl_ime_request(test_ime.method,
				IME_METHOD_COMMIT,
				(const unsigned char *)&word,
				sizeof(word));
	check(error == 0, "input method commit succeeds");
}

/* Disable then enable drops commits carrying earlier serials and accepts the new serial. */
static void
case_disable_enable(void)
{
	uint32_t old_done;
	uint32_t deactivate_done;
	uint32_t new_done;

	start_case(0U);
	test_input1 = create_text_input(&test_text_manager1, 40U);

	/* First activation: commits with its done serial reach the application. */
	input_enable(test_input1);
	old_done = test_ime_dones;
	check(old_done == 1U, "first enable sends one done");
	ime_set_preedit("ka", 0, 2);
	ime_commit(old_done);
	check_text(test_said1, "preedit(ka)done(1)", "first activation delivers preedit");

	/* Application disables and re-enables for another field. */
	input_disable(test_input1);
	deactivate_done = test_ime_dones;
	input_enable(test_input1);
	new_done = test_ime_dones;
	check(deactivate_done == 2U, "disable sends deactivate done");
	check(new_done == 3U, "second enable sends activate done");

	/* A late commit with the old activation's serial is dropped, while watch and bypass still clear. */
	test_ime.watching = 1U;
	test_ime.bypass = 1U;
	ime_set_preedit("kan", 0, 3);
	ime_commit_string("KAN");
	ime_delete_surrounding(3U, 1U);
	ime_commit(old_done);
	check_text(test_said1, "", "late commit from previous activation is dropped");
	check(test_ime.preedit_shown == NULL, "dropped commit does not change preedit_shown");
	check(test_ime.watching == 0U, "dropped commit still clears watching");
	check(test_ime.bypass == 0U, "dropped commit still clears bypass");

	/* A commit naming the deactivate done is also earlier than the new activation. */
	ime_commit_string("MID");
	ime_commit(deactivate_done);
	check_text(test_said1, "", "commit from deactivate done is dropped");

	/* A commit naming the new activation's done reaches the application. */
	ime_set_preedit("ji", 0, 2);
	ime_commit(new_done);
	check_text(test_said1, "preedit(ji)done(3)", "new activation delivers preedit");

	ime_set_preedit("", 0, 0);
	ime_commit_string("JI");
	ime_delete_surrounding(2U, 1U);
	ime_commit(new_done);
	check_text(test_said1, "preedit()commit(JI)delete(2,1)done(3)", "new activation delivers commit and delete");
}

/* Commits with the activation's serial keep working after many state updates in the same activation. */
static void
case_same_activation_stale(void)
{
	uint32_t act_done;
	unsigned index;
	char text[32];
	char expected[64];

	start_case(0U);
	test_input1 = create_text_input(&test_text_manager1, 40U);
	input_enable(test_input1);
	act_done = test_ime_dones;

	/* Sends 40 surrounding text and cursor updates without deactivating. */
	for (index = 0U; index < STATE_UPDATES; index++) {
		snprintf(text, sizeof(text), "s%u", index);
		input_set_surrounding(test_input1, text);
		input_set_cursor(test_input1, (int32_t)(10U + index), 20);
		input_req(test_input1, INPUT_COMMIT, NULL, 0U);
	}

	/* Verifies all 40 state updates advanced the done count. */
	check(test_ime_dones == act_done + STATE_UPDATES, "40 state updates advanced done count by 40");

	/* A commit still carrying the activation's original done serial is delivered. */
	ime_set_preedit("", 0, 0);
	ime_commit_string("OK");
	ime_commit(act_done);
	snprintf(expected, sizeof(expected), "preedit()commit(OK)done(%u)", (unsigned)(1U + STATE_UPDATES));
	check_text(test_said1, expected, "commit with activation serial works after 40 state updates");

	/* A second enable without disable keeps the same activation and accepts the same serial. */
	input_enable(test_input1);
	ime_set_preedit("", 0, 0);
	ime_commit_string("SAME");
	ime_commit(act_done);
	snprintf(expected, sizeof(expected), "preedit()commit(SAME)done(%u)", (unsigned)(2U + STATE_UPDATES));
	check_text(test_said1, expected, "second enable without disable does not drop activation serial");
}

/* Fast typing: 40 preedit and commit pairs with an unadvanced serial interleaved with app commits. */
static void
case_fast_typing(void)
{
	uint32_t act_done;
	unsigned index;
	uint32_t app_commits;
	char word[16];
	char surrounding[64];
	char expected[128];

	start_case(0U);
	test_input1 = create_text_input(&test_text_manager1, 40U);
	input_enable(test_input1);
	act_done = test_ime_dones;
	app_commits = 1U;

	/* Types 40 preedit-and-commit pairs while the app commits surrounding and cursor after each. */
	for (index = 0U; index < FAST_TYPED; index++) {
		snprintf(word, sizeof(word), "W%u", index);

		ime_set_preedit("ka", 0, 2);
		ime_commit(act_done);
		snprintf(expected, sizeof(expected), "preedit(ka)done(%u)", (unsigned)app_commits);
		check_text(test_said1, expected, "fast typing delivers preedit");

		ime_set_preedit("", 0, 0);
		ime_commit_string(word);
		ime_commit(act_done);
		snprintf(expected, sizeof(expected), "preedit()commit(%s)done(%u)", word, (unsigned)app_commits);
		check_text(test_said1, expected, "fast typing delivers commit in order");

		snprintf(surrounding, sizeof(surrounding), "buf%u", index);
		input_set_surrounding(test_input1, surrounding);
		input_req(test_input1, INPUT_COMMIT, NULL, 0U);
		app_commits++;

		input_set_cursor(test_input1, (int32_t)(10U + index), 12);
		input_req(test_input1, INPUT_COMMIT, NULL, 0U);
		app_commits++;
	}

	/* Confirms the input method stayed 80 dones behind without losing a single character. */
	check(test_ime_dones == act_done + 2U * FAST_TYPED, "fast typing advanced done count by 80");
}

/* Moving focus to another window commits preedit to the old window once and drops late commits on the new one. */
static void
case_focus_move(void)
{
	uint32_t win1_done;
	uint32_t win2_done;

	start_case(0U);
	test_input1 = create_text_input(&test_text_manager1, 40U);
	test_input2 = create_text_input(&test_text_manager2, 41U);

	/* Window 1 enables text input and shows composed text. */
	input_enable(test_input1);
	win1_done = test_ime_dones;
	ime_set_preedit("kana", 0, 4);
	ime_commit(win1_done);
	check_text(test_said1, "preedit(kana)done(1)", "window 1 shows preedit");

	/* Focus moves to window 2: window 1 gets its composed text committed once. */
	test_server.focus = &test_window2;
	kwl_ime_focus(&test_server, &test_window1);
	check_text(test_said1, "preedit()commit(kana)done(1)", "window 1 receives its preedit committed once on focus leave");
	check_text(test_said2, "", "window 2 receives nothing before enabling");

	/* Window 2 enables its text input. */
	input_enable(test_input2);
	win2_done = test_ime_dones;
	check(win2_done == win1_done + 2U, "window 2 activation follows deactivate and activate");

	/* A late commit from window 1's serial reaches neither window. */
	ime_set_preedit("", 0, 0);
	ime_commit_string("KANA");
	ime_commit(win1_done);
	check_text(test_said1, "", "late commit does not go to window 1");
	check_text(test_said2, "", "late commit does not enter window 2");

	/* A commit for window 2's serial reaches window 2. */
	ime_set_preedit("", 0, 0);
	ime_commit_string("TWO");
	ime_commit(win2_done);
	check_text(test_said2, "preedit()commit(TWO)done(1)", "window 2 receives commit with its own serial");
}

/* Moving to compositor's own fields (and directly between them) drops earlier commits. */
static void
case_compositor_fields(void)
{
	uint32_t app_done;
	uint32_t bar1_done;
	uint32_t home_done;
	uint32_t bar2_done;
	uint32_t bar_win2_done;
	unsigned prev_deactivates;
	unsigned prev_activates;

	start_case(0U);
	test_input1 = create_text_input(&test_text_manager1, 40U);
	input_enable(test_input1);
	app_done = test_ime_dones;

	/* Moves from application text input to the titlebar field. */
	test_field_surface = &test_window1;
	kwl_ime_field_changed(&test_server);
	bar1_done = test_ime_dones;
	check(bar1_done == app_done + 2U, "moving to titlebar field deactivates and activates");

	/* Late commit from the application's serial does not enter the titlebar field. */
	ime_commit_string("FROM_APP");
	ime_commit(app_done);
	check_text(test_said_titlebar, "", "late commit from app does not enter titlebar field");
	check_text(test_said1, "", "late commit from app does not reach app either");

	/* Current serial enters the titlebar field. */
	ime_commit_string("URL1");
	ime_commit(bar1_done);
	check_text(test_said_titlebar, "commit(URL1)", "titlebar field receives commit with its serial");

	/* Switches directly from titlebar field to App Home search field. */
	prev_deactivates = test_ime_deactivates;
	prev_activates = test_ime_activates;
	test_home_active = 1;
	kwl_ime_field_changed(&test_server);
	home_done = test_ime_dones;
	check(test_ime_deactivates == prev_deactivates + 1U, "titlebar to Home search deactivates IME");
	check(test_ime_activates == prev_activates + 1U, "titlebar to Home search activates IME");

	/* Late commit from titlebar does not enter Home search; current serial does. */
	ime_commit_string("FROM_BAR");
	ime_commit(bar1_done);
	check_text(test_said_home, "", "late commit from titlebar does not enter Home search");
	check_text(test_said_titlebar, "", "late commit does not reach titlebar");

	ime_commit_string("HOME");
	ime_commit(home_done);
	check_text(test_said_home, "commit(HOME)", "Home search receives commit with its serial");

	/* Switches directly from App Home search back to titlebar field. */
	prev_deactivates = test_ime_deactivates;
	prev_activates = test_ime_activates;
	test_home_active = 0;
	test_field_surface = &test_window1;
	kwl_ime_field_changed(&test_server);
	bar2_done = test_ime_dones;
	check(test_ime_deactivates == prev_deactivates + 1U, "Home search to titlebar deactivates IME");
	check(test_ime_activates == prev_activates + 1U, "Home search to titlebar activates IME");

	/* Late commit from Home search does not enter titlebar field; current serial does. */
	ime_commit_string("FROM_HOME");
	ime_commit(home_done);
	check_text(test_said_titlebar, "", "late commit from Home search does not enter titlebar field");
	check_text(test_said_home, "", "late commit does not reach Home search");

	ime_commit_string("URL2");
	ime_commit(bar2_done);
	check_text(test_said_titlebar, "commit(URL2)", "titlebar field receives commit after switch from Home");

	/* Switches directly from window 1's titlebar field to window 2's titlebar field. */
	prev_deactivates = test_ime_deactivates;
	prev_activates = test_ime_activates;
	test_server.focus = &test_window2;
	test_field_surface = &test_window2;
	kwl_ime_field_changed(&test_server);
	bar_win2_done = test_ime_dones;
	check(test_ime_deactivates == prev_deactivates + 1U, "titlebar window 1 to window 2 deactivates IME");
	check(test_ime_activates == prev_activates + 1U, "titlebar window 1 to window 2 activates IME");

	/* Late commit from window 1's titlebar does not enter window 2's titlebar. */
	ime_commit_string("FROM_WIN1");
	ime_commit(bar2_done);
	check_text(test_said_titlebar, "", "late commit from window 1 titlebar does not enter window 2 titlebar");

	/* Same titlebar field state update does not reactivate; window 2's activation serial stays valid. */
	prev_deactivates = test_ime_deactivates;
	prev_activates = test_ime_activates;
	kwl_ime_field_changed(&test_server);
	check(test_ime_deactivates == prev_deactivates, "same titlebar field update does not deactivate IME");
	check(test_ime_activates == prev_activates, "same titlebar field update does not reactivate IME");

	ime_commit_string("URL3");
	ime_commit(bar_win2_done);
	check_text(test_said_titlebar, "commit(URL3)", "same titlebar field accepts commit with its activation serial");

	/* Leaves the titlebar field back to window 1's application text input. */
	test_field_surface = NULL;
	test_server.focus = &test_window1;
	kwl_ime_field_changed(&test_server);
	app_done = test_ime_dones;
	ime_commit_string("FROM_WIN2_BAR");
	ime_commit(bar_win2_done);
	check_text(test_said1, "", "late commit from titlebar does not enter application text input");
	check_text(test_said_titlebar, "", "late commit does not reach left titlebar field");

	ime_commit_string("BACK_APP");
	ime_commit(app_done);
	check_text(test_said1, "preedit()commit(BACK_APP)done(1)", "application receives commit after leaving titlebar");
}

/* Moving to a secret (password) field and back to an ordinary field drops commits from before the password. */
static void
case_secret_roundtrip(void)
{
	uint32_t before_done;
	uint32_t secret_done;
	uint32_t after_done;

	start_case(0U);
	test_input1 = create_text_input(&test_text_manager1, 40U);

	/* Ordinary field, then password field, then ordinary field again. */
	input_enable(test_input1);
	before_done = test_ime_dones;
	input_secret(test_input1);
	secret_done = test_ime_dones;
	input_enable(test_input1);
	after_done = test_ime_dones;
	check(after_done == before_done + 2U, "secret roundtrip deactivates and reactivates IME");

	/* Late commits from before or during the password field are dropped. */
	ime_commit_string("OLD");
	ime_commit(before_done);
	check_text(test_said1, "", "late commit from before password field is dropped");

	ime_commit_string("MID");
	ime_commit(secret_done);
	check_text(test_said1, "", "late commit from password deactivation is dropped");

	/* Commit for the reactivated ordinary field is delivered. */
	ime_commit_string("OK");
	ime_commit(after_done);
	check_text(test_said1, "preedit()commit(OK)done(3)", "commit after password roundtrip is delivered");
}

/* When the input method disconnects and a new method connects (serial from 0), its commits are accepted. */
static void
case_ime_restart(void)
{
	unsigned index;
	char text[32];

	start_case(0U);
	test_input1 = create_text_input(&test_text_manager1, 40U);
	input_enable(test_input1);

	/* Drives done_count well above zero before the input method disconnects. */
	for (index = 0U; index < 10U; index++) {
		snprintf(text, sizeof(text), "x%u", index);
		input_set_surrounding(test_input1, text);
		input_req(test_input1, INPUT_COMMIT, NULL, 0U);
	}

	/* Verifies done_count moved ahead before disconnect. */
	check(test_ime_dones == 11U, "done count reached 11 before disconnect");

	/* Old input method disconnects, and a fresh input method binds and starts counting dones from 0. */
	kwl_ime_client_gone(&test_ime_client1);
	check(test_ime.method == NULL, "disconnect clears active input method");

	bind_input_method(&test_ime_client2, 31U);
	check(test_ime_dones == 1U, "reconnected input method receives activation done numbered 1");

	/* New input method sends preedit and commit using its fresh serial 1. */
	ime_set_preedit("a", 0, 1);
	ime_commit(1U);
	check_text(test_said1, "preedit(a)done(11)", "reconnected input method delivers preedit");

	ime_set_preedit("", 0, 0);
	ime_commit_string("A");
	ime_commit(1U);
	check_text(test_said1, "preedit()commit(A)done(11)", "reconnected input method delivers commit");

	/* After a disable and enable on the new input method, serial 1 is dropped and serial 3 is accepted. */
	input_disable(test_input1);
	input_enable(test_input1);
	check(test_ime_dones == 3U, "reconnected input method done count advances to 3");

	ime_commit_string("STALE");
	ime_commit(1U);
	check_text(test_said1, "", "reconnected input method drops stale serial after reactivation");

	ime_commit_string("NEW");
	ime_commit(3U);
	check_text(test_said1, "preedit()commit(NEW)done(13)", "reconnected input method delivers new serial");
}

/* Pending preedit, commit and delete of a dropped commit do not leak into the next commit. */
static void
case_dropped_pending_cleared(void)
{
	uint32_t old_done;
	uint32_t new_done;

	start_case(0U);
	test_input1 = create_text_input(&test_text_manager1, 40U);
	input_enable(test_input1);
	old_done = test_ime_dones;
	input_disable(test_input1);
	input_enable(test_input1);
	new_done = test_ime_dones;

	/* Sets all three pending fields and commits with an old serial (dropped). */
	ime_set_preedit("stale_preedit", 1, 5);
	ime_commit_string("STALE_COMMIT");
	ime_delete_surrounding(4U, 2U);
	ime_commit(old_done);
	check_text(test_said1, "", "stale commit with all pending fields is dropped");

	/* Sends only commit_string on the new serial: stale preedit and delete must not appear. */
	ime_commit_string("FRESH");
	ime_commit(new_done);
	check_text(test_said1, "preedit()commit(FRESH)done(3)", "dropped preedit and delete do not leak into next commit");

	/* Repeats in reverse: stale commit and delete dropped, then only preedit sent. */
	old_done = new_done;
	input_disable(test_input1);
	input_enable(test_input1);
	new_done = test_ime_dones;

	ime_commit_string("STALE2");
	ime_delete_surrounding(5U, 1U);
	ime_commit(old_done);
	check_text(test_said1, "", "second stale commit is dropped");

	ime_set_preedit("clean", 0, 5);
	ime_commit(new_done);
	check_text(test_said1, "preedit(clean)done(5)", "dropped commit and delete do not leak into next preedit");
}

/* What the input method set and never committed goes with it, whether its connection or only its object goes. */
static void
case_lost_pending(void)
{
	start_case(0U);
	test_input1 = create_text_input(&test_text_manager1, 40U);
	input_enable(test_input1);

	/* The whole connection of the input method goes with a preedit and a deletion still pending. */
	ime_set_preedit("old", 1, 2);
	ime_delete_surrounding(3U, 0U);
	kwl_ime_client_gone(&test_ime_client1);
	bind_input_method(&test_ime_client2, 31U);

	/* Only the new commit reaches the application. */
	ime_commit_string("a");
	ime_commit(1U);
	check_text(test_said1, "preedit()commit(a)done(1)", "pending deletion of a lost connection does not reach the application");

	/* The input method's object alone goes, with a commit, a preedit and a deletion pending, and it is made again. */
	start_case(0U);
	test_input1 = create_text_input(&test_text_manager1, 40U);
	input_enable(test_input1);
	ime_commit_string("OLD");
	ime_set_preedit("old", 1, 2);
	ime_delete_surrounding(3U, 0U);
	kwl_ime_object_gone(test_ime.method);
	bind_input_method(&test_ime_client1, 31U);

	/* Only the new preedit reaches the application. */
	ime_set_preedit("b", 0, 1);
	ime_commit(1U);
	check_text(test_said1, "preedit(b)done(1)", "pending state of a gone input method object does not reach the application");
}

/* Serial comparison remains accurate when done_count wraps past UINT32_MAX. */
static void
case_wraparound(void)
{
	uint32_t first_done;
	uint32_t deact_done;
	uint32_t second_done;
	uint32_t act_done;
	unsigned index;
	char text[32];
	char expected[64];

	/* Disable and enable across UINT32_MAX: old serials before wrap are dropped after wrap. */
	start_case(UINT32_MAX - 1U);
	test_input1 = create_text_input(&test_text_manager1, 40U);
	input_enable(test_input1);
	first_done = test_ime_dones;
	check(first_done == UINT32_MAX, "first enable reaches UINT32_MAX");

	input_disable(test_input1);
	deact_done = test_ime_dones;
	check(deact_done == 0U, "disable wraps done count to 0");

	input_enable(test_input1);
	second_done = test_ime_dones;
	check(second_done == 1U, "second enable advances wrapped done count to 1");

	ime_commit_string("OLD_MAX");
	ime_commit(first_done);
	check_text(test_said1, "", "pre-wrap serial UINT32_MAX is dropped after wrap");

	ime_commit_string("OLD_ZERO");
	ime_commit(deact_done);
	check_text(test_said1, "", "wrapped deactivate serial 0 is dropped after activation at 1");

	ime_commit_string("NOW");
	ime_commit(second_done);
	check_text(test_said1, "preedit()commit(NOW)done(3)", "post-wrap activation serial 1 is delivered");

	/* Same activation across UINT32_MAX: 40 state updates wrap done_count while activation serial stays valid. */
	start_case(UINT32_MAX - 2U);
	test_input1 = create_text_input(&test_text_manager1, 40U);
	input_enable(test_input1);
	act_done = test_ime_dones;
	check(act_done == UINT32_MAX - 1U, "activation done sits before wrap");

	/* Drives 40 state updates across UINT32_MAX without deactivating. */
	for (index = 0U; index < STATE_UPDATES; index++) {
		snprintf(text, sizeof(text), "w%u", index);
		input_set_surrounding(test_input1, text);
		input_req(test_input1, INPUT_COMMIT, NULL, 0U);
	}

	/* Verifies done_count wrapped as expected. */
	check(test_ime_dones == (uint32_t)(act_done + STATE_UPDATES), "40 state updates wrapped done count");

	ime_commit_string("BEFORE");
	ime_commit(act_done - 1U);
	check_text(test_said1, "", "serial before pre-wrap activation is dropped");

	ime_commit_string("AT_ACT");
	ime_commit(act_done);
	snprintf(expected, sizeof(expected), "preedit()commit(AT_ACT)done(%u)", (unsigned)(1U + STATE_UPDATES));
	check_text(test_said1, expected, "pre-wrap activation serial stays valid after 40 wrapped state updates");

	ime_commit_string("AFTER_WRAP");
	ime_commit(5U);
	snprintf(expected, sizeof(expected), "preedit()commit(AFTER_WRAP)done(%u)", (unsigned)(1U + STATE_UPDATES));
	check_text(test_said1, expected, "post-wrap serial in same activation is delivered");
}
