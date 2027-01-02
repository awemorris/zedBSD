/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the application indicators the compositor keeps
 * (kl_app_indicator_manager_v1 and kl_app_indicator_v1): the real requests
 * (app-indicator.c), objects (objects.c) and the title's cleaning
 * (notify.c), with the clock, the timer and the wire faked.  Clients make
 * indicators and menus; requests are written as a client writes them, and
 * what the records keep, what is sent, what is refused and when a commit
 * held back by the rate comes are compared with the protocol's rules.
 * Every payload is sent from a buffer of exactly its size, so that a
 * reading past a request's end is found by ASan.
 *
 * app-indicator.c is taken in here so that the records left behind can be
 * counted.
 *
 *   sh tests/wayland-app-indicator-host-test.sh
 */

#include "userland/desktop/wayland/app-indicator.c"
#include "userland/desktop/wayland/backend/keiland-backend-gpu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most events remembered, the most bytes of a request built, and the most applications. */
#define EVENT_LIMIT		256U
#define PAYLOAD_LIMIT		4096U
#define APP_LIMIT		16U

/* One application: its connection, its manager and the next ID it takes. */
struct test_app {
	struct kwl_client client;
	struct kwl_object *manager;
	uint32_t next_id;
};

/* The compositor, and the applications. */
static struct kwl_server test_server;
static struct test_app apps[APP_LIMIT];
static unsigned app_count;

/* What was sent: the object, the opcode and the first word. */
static struct {
	struct kwl_client *client;
	uint32_t object;
	uint32_t opcode;
	uint32_t word;
} test_events[EVENT_LIMIT];
static unsigned test_event_count;

/* The last protocol error raised. */
static uint32_t test_error_object;
static uint32_t test_error_code;

/* The clock, the serials and the time the timer was last armed for. */
static uint64_t test_now = 1000U;
static uint32_t test_serial;
static uint64_t test_wake = UINT64_MAX;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* Two shapes, as a client writes them. */
static uint8_t shape_one[KL_APP_INDICATOR_WIRE_SHAPE_BYTES];
static uint8_t shape_two[KL_APP_INDICATOR_WIRE_SHAPE_BYTES];

/* The parts of the compositor the path reaches. */
uint64_t kwl_milliseconds(void) { return test_now; }
uint32_t kwl_next_serial(struct kwl_server *server) { (void)server; return ++test_serial; }
void kwl_client_fail(struct kwl_client *client) { client->fatal = 1; }
void kwl_delete_id(struct kwl_client *client, uint32_t id) { (void)client; (void)id; }
void kwl_overlay_init_buffer(struct kwl_object *object) { (void)object; }
void kwl_menu_object_gone(struct kwl_object *object) { (void)object; }
const struct kl_backend_protocol_host *kwl_gpu_host(void) { return NULL; }
struct kl_backend_resource *kwl_gpu_resource(struct kwl_object *object) { (void)object; return NULL; }
void kl_backend_gpu_resource_free(const struct kl_backend_protocol_host *host, struct kl_backend_resource *resource) { (void)host; (void)resource; }
void kwl_import_destroy_with(struct kwl_compose *compose, struct kwl_object *buffer) { (void)compose; (void)buffer; }
void kwl_perf_vk_outside(struct kwl_server *server, uint64_t cycles) { (void)server; (void)cycles; }
uint64_t kwl_cycles(void) { return 0U; }
uint64_t kwl_microseconds(void) { return 1000000U; }

/* Remembers the time the loop is to be woken at. */
void
kwl_timer_wake_at(
	struct kwl_server *server,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)server;
	(void)timer;
	(void)name;
	test_wake = at_ms;
}

/* Remembers what is sent. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	assert(test_event_count < EVENT_LIMIT);
	test_events[test_event_count].client = client;
	test_events[test_event_count].object = object;
	test_events[test_event_count].opcode = opcode;
	test_events[test_event_count].word = 0U;
	if (size >= 4U)
		memcpy(&test_events[test_event_count].word, payload, 4U);
	test_event_count++;
	return 0;
}

/* Remembers a protocol error and fails the client, as the compositor does. */
int
kwl_error_code(
	struct kwl_client *client,
	uint32_t object,
	uint32_t code,
	const char *reason)
{
	(void)reason;
	test_error_object = object;
	test_error_code = code;
	client->fatal = 1;
	return EPROTO;
}

/* Counts a check, and says whether it passed. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (passed) {
		printf("ok: %s\n", what);
		return;
	}

	test_failures++;
	printf("FAIL: %s\n", what);
}

/* Starts an application with its manager. */
static struct test_app *
app_start(void)
{
	struct test_app *app;

	assert(app_count < APP_LIMIT);
	app = &apps[app_count++];
	app->client.server = &test_server;
	app->client.number = app_count + 1U;
	app->client.next = test_server.clients;
	test_server.clients = &app->client;
	app->next_id = 10U;
	app->manager = kwl_create(&app->client, 2U, KWL_APP_INDICATOR_MANAGER, 1U);
	assert(app->manager != NULL);
	return app;
}

/* Sends a request from a buffer of exactly its size; the answer is returned. */
static int
send_raw(
	struct kwl_object *object,
	uint32_t opcode,
	const void *bytes,
	size_t size)
{
	unsigned char *copy;
	int error;

	copy = malloc(size != 0U ? size : 1U);
	assert(copy != NULL);
	if (size != 0U)
		memcpy(copy, bytes, size);
	error = kwl_app_indicator_request(object, opcode, copy, size);
	free(copy);
	return error;
}

/* Writes a word into a request, and returns the end. */
static size_t
put_word(
	unsigned char *payload,
	size_t at,
	uint32_t word)
{
	memcpy(payload + at, &word, 4U);
	return at + 4U;
}

/* Writes a string or an array (its length, its bytes, padding), and returns the end. */
static size_t
put_bytes(
	unsigned char *payload,
	size_t at,
	const void *bytes,
	uint32_t length)
{
	size_t padded;

	at = put_word(payload, at, length);
	padded = ((size_t)length + 3U) & ~(size_t)3U;
	assert(at + padded <= PAYLOAD_LIMIT);
	memset(payload + at, 0, padded);
	memcpy(payload + at, bytes, length);
	return at + padded;
}

/* The payload of create: the new ID and the application ID. */
static size_t
create_payload(
	unsigned char *payload,
	uint32_t id,
	const char *app_id)
{
	size_t at;

	at = put_word(payload, 0U, id);
	return put_bytes(payload, at, app_id, (uint32_t)strlen(app_id) + 1U);
}

/* Asks for an indicator; returns the object (NULL when none was made) and the request's answer. */
static struct kwl_object *
create_with(
	struct test_app *app,
	const char *app_id,
	int *answer)
{
	unsigned char payload[PAYLOAD_LIMIT];
	size_t size;
	uint32_t id;
	int error;

	id = app->next_id++;
	size = create_payload(payload, id, app_id);
	error = send_raw(app->manager, KL_APP_INDICATOR_WIRE_MANAGER_CREATE, payload, size);
	if (answer != NULL)
		*answer = error;
	return kwl_find(&app->client, id);
}

/* Asks for an indicator that is to be made. */
static struct kwl_object *
create(
	struct test_app *app,
	const char *app_id)
{
	struct kwl_object *object;
	int error;

	object = create_with(app, app_id, &error);
	assert(error == 0 && object != NULL);
	return object;
}

/* Gives a title. */
static int
set_title(
	struct kwl_object *object,
	const char *title)
{
	unsigned char payload[PAYLOAD_LIMIT];
	size_t size;

	size = put_bytes(payload, 0U, title, (uint32_t)strlen(title) + 1U);
	return send_raw(object, KL_APP_INDICATOR_WIRE_SET_TITLE, payload, size);
}

/* Gives a whole shape. */
static int
set_shape(
	struct kwl_object *object,
	const uint8_t *shape)
{
	unsigned char payload[PAYLOAD_LIMIT];
	size_t size;

	size = put_bytes(payload, 0U, shape, KL_APP_INDICATOR_WIRE_SHAPE_BYTES);
	return send_raw(object, KL_APP_INDICATOR_WIRE_SET_SHAPE, payload, size);
}

/* Gives a menu by its ID (0: none). */
static int
set_menu(
	struct kwl_object *object,
	uint32_t menu)
{
	unsigned char payload[4];

	(void)put_word(payload, 0U, menu);
	return send_raw(object, KL_APP_INDICATOR_WIRE_SET_MENU, payload, 4U);
}

/* Marks or unmarks. */
static int
set_attention(
	struct kwl_object *object,
	uint32_t on)
{
	unsigned char payload[4];

	(void)put_word(payload, 0U, on);
	return send_raw(object, KL_APP_INDICATOR_WIRE_SET_ATTENTION, payload, 4U);
}

/* Commits. */
static int
commit(
	struct kwl_object *object)
{
	return send_raw(object, KL_APP_INDICATOR_WIRE_COMMIT, NULL, 0U);
}

/* Takes a complete indicator into the bar. */
static struct kwl_object *
shown(
	struct test_app *app,
	const char *app_id)
{
	struct kwl_object *object;
	int error;

	object = create(app, app_id);
	error = set_title(object, app_id);
	error |= set_shape(object, shape_one);
	error |= commit(object);
	assert(error == 0);
	return object;
}

/* The indicators listed now; list has room for 64. */
static unsigned
listed(
	const struct kwl_app_indicator **list)
{
	static const struct kwl_app_indicator *own[64];

	if (list == NULL)
		list = own;
	return kwl_app_indicators(list, 64U);
}

/* The records kept, shown or not. */
static unsigned
records(void)
{
	struct indicator *record;
	unsigned count;

	count = 0U;
	for (record = indicators; record != NULL; record = record->next)
		count++;
	return count;
}

/* Makes a menu object of an application. */
static struct kwl_object *
make_menu(
	struct test_app *app)
{
	struct kwl_object *menu;

	menu = kwl_create(&app->client, app->next_id++, KWL_MENU, 1U);
	assert(menu != NULL);
	return menu;
}

/* Lets a client that heard an error be used again. */
static void
forgive(
	struct test_app *app)
{
	app->client.fatal = 0;
}

/* Checks that the request answered an error of a code on an object, and forgives. */
static void
expect_error(
	struct test_app *app,
	int answer,
	struct kwl_object *object,
	uint32_t code,
	const char *what)
{
	check(answer != 0 && test_error_object == object->id && test_error_code == code, what);
	test_error_object = 0U;
	test_error_code = 0xffffffffU;
	forgive(app);
}

/* Destroys every indicator and menu of every application. */
static void
clear_all(void)
{
	struct kwl_object *object;
	unsigned index;

	for (index = 0; index < app_count; index++) {
		for (;;) {
			for (object = apps[index].client.objects; object != NULL; object = object->next) {
				if (!object->dead && (object->kind == KWL_APP_INDICATOR || object->kind == KWL_MENU))
					break;
			}
			if (object == NULL)
				break;
			kwl_object_destroy(object);
		}
	}
}

/* Create, the first commit, and what the list holds. */
static void
case_first(
	struct test_app *app)
{
	const struct kwl_app_indicator *list[64];
	struct kwl_object *object;
	unsigned events;
	int error;

	object = create(app, "music");
	check(listed(NULL) == 0U && kwl_app_indicator_of(object) == NULL, "a new indicator is not listed");
	check(records() == 1U, "but it has a record");

	/* Nothing is shown by set_* alone. */
	events = test_event_count;
	test_server.dirty = 0U;
	error = set_title(object, "Playing: Song A");
	error |= set_shape(object, shape_one);
	check(error == 0, "a title and a shape are taken");
	check(listed(NULL) == 0U && test_server.dirty == 0U, "set_* shows nothing");

	error = commit(object);
	check(error == 0, "the commit is taken");
	check(listed(list) == 1U, "it is listed");
	check(list[0] == kwl_app_indicator_of(object), "and found by its object");
	check(list[0]->object == object && list[0]->menu == NULL && list[0]->attention == 0U, "with no menu and no mark");
	check(strcmp(list[0]->app_id, "music") == 0 && strcmp(list[0]->title, "Playing: Song A") == 0, "its app and title");
	check(memcmp(list[0]->shape, shape_one, sizeof(shape_one)) == 0, "its shape");
	check(list[0]->serial != 0U, "a serial that is not 0");
	check(test_server.dirty == 1U, "the screen is to be drawn");
	check(test_event_count == events, "nothing is sent");
	kwl_object_destroy(object);
}

/* The serial follows the shape, and an unchanged commit does nothing. */
static void
case_serial(
	struct test_app *app)
{
	struct kwl_object *object;
	const struct kwl_app_indicator *one;
	uint32_t serial;
	int error;

	object = shown(app, "serial");
	one = kwl_app_indicator_of(object);
	serial = one->serial;

	test_now += 200U;
	test_server.dirty = 0U;
	error = commit(object);
	check(error == 0 && test_server.dirty == 0U && one->serial == serial, "a commit with nothing new draws nothing");

	test_now += 200U;
	error = set_title(object, "Another title");
	error |= commit(object);
	check(error == 0 && strcmp(one->title, "Another title") == 0, "a title alone is taken");
	check(one->serial == serial && test_server.dirty == 1U, "it draws, and the shape's serial stays");

	test_now += 200U;
	test_server.dirty = 0U;
	error = set_shape(object, shape_one);
	error |= commit(object);
	check(error == 0 && one->serial == serial && test_server.dirty == 0U, "the same shape again changes nothing");

	test_now += 200U;
	error = set_shape(object, shape_two);
	error |= commit(object);
	check(error == 0 && one->serial != serial && one->serial != 0U, "another shape has another serial");
	check(memcmp(one->shape, shape_two, sizeof(shape_two)) == 0, "and is the one kept");
	serial = one->serial;

	test_now += 200U;
	test_server.dirty = 0U;
	error = set_attention(object, 1U);
	error |= commit(object);
	check(error == 0 && one->attention == 1U && test_server.dirty == 1U && one->serial == serial, "a mark draws, the serial stays");
	kwl_object_destroy(object);
}

/* The application IDs' and the titles' limits. */
static void
case_strings(
	struct test_app *app)
{
	struct kwl_object *object;
	char text[200];
	int error;

	memset(text, 'a', sizeof(text));
	text[63] = '\0';
	object = create_with(app, text, &error);
	check(error == 0 && object != NULL, "an app ID of 63 bytes is taken");
	kwl_object_destroy(object);
	object = create_with(app, "a", &error);
	check(error == 0 && object != NULL, "one of 1 byte too");
	kwl_object_destroy(object);
	object = create_with(app, "Org.x_y-z.9", &error);
	check(error == 0 && object != NULL, "letters, digits, dot, underscore and hyphen");
	kwl_object_destroy(object);

	text[63] = 'a';
	text[64] = '\0';
	object = create_with(app, text, &error);
	expect_error(app, error, app->manager, KL_APP_INDICATOR_WIRE_MANAGER_ERROR_INVALID_VALUE, "an app ID of 64 bytes is refused");
	check(object == NULL, "and no object is made");
	(void)create_with(app, "", &error);
	expect_error(app, error, app->manager, KL_APP_INDICATOR_WIRE_MANAGER_ERROR_INVALID_VALUE, "an empty one is refused");
	(void)create_with(app, "a b", &error);
	expect_error(app, error, app->manager, KL_APP_INDICATOR_WIRE_MANAGER_ERROR_INVALID_VALUE, "a space is refused");
	(void)create_with(app, "a/b", &error);
	expect_error(app, error, app->manager, KL_APP_INDICATOR_WIRE_MANAGER_ERROR_INVALID_VALUE, "a slash is refused");
	(void)create_with(app, "\xc3\xa9", &error);
	expect_error(app, error, app->manager, KL_APP_INDICATOR_WIRE_MANAGER_ERROR_INVALID_VALUE, "a letter out of ASCII is refused");
	check(records() == 0U, "no record is left by a refused create");

	object = create(app, "t");
	memset(text, 't', sizeof(text));
	text[127] = '\0';
	error = set_title(object, text);
	check(error == 0, "a title of 127 bytes is taken");
	text[127] = 't';
	text[128] = '\0';
	error = set_title(object, text);
	expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE, "one of 128 bytes is refused");

	error = set_title(object, "one\ntwo\tthree\x01");
	error |= set_shape(object, shape_one);
	error |= commit(object);
	check(error == 0 && strcmp(kwl_app_indicator_of(object)->title, "one two three ") == 0, "control characters become spaces");
	kwl_object_destroy(object);

	object = create(app, "t");
	error = set_title(object, "");
	error |= set_shape(object, shape_one);
	check(error == 0, "an empty title is only remembered");
	error = commit(object);
	expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE, "a commit of an empty title is refused");
	check(listed(NULL) == 0U, "and shows nothing");
	kwl_object_destroy(object);
}

/* The first commit needs a title and a shape; attention is 0 or 1. */
static void
case_values(
	struct test_app *app)
{
	struct kwl_object *object;
	int error;

	object = create(app, "v");
	error = commit(object);
	expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INCOMPLETE, "a commit with nothing is incomplete");
	error = set_title(object, "v");
	error |= commit(object);
	expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INCOMPLETE, "a title without a shape is incomplete");
	kwl_object_destroy(object);

	object = create(app, "v");
	error = set_shape(object, shape_one);
	error |= commit(object);
	expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INCOMPLETE, "a shape without a title is incomplete");
	check(listed(NULL) == 0U, "nothing is shown");
	error = set_attention(object, 2U);
	expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE, "a mark of 2 is refused");
	error = set_attention(object, 0xffffffffU);
	expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE, "a mark of all bits is refused");
	kwl_object_destroy(object);
}

/* The array of a shape tells its length truly, or is refused. */
static void
case_array_lies(
	struct test_app *app)
{
	static const uint32_t lies[] = { 0U, 2303U, 2305U };
	unsigned char payload[PAYLOAD_LIMIT];
	struct kwl_object *object;
	unsigned index;
	size_t size;
	int error;

	object = create(app, "l");
	for (index = 0; index < 3U; index++) {
		memset(payload, 0, sizeof(payload));
		size = put_word(payload, 0U, lies[index]);
		error = send_raw(object, KL_APP_INDICATOR_WIRE_SET_SHAPE, payload, size + ((lies[index] + 3U) & ~3U));
		expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE, "a shape of another length is refused");
	}

	/* A length told that the request does not carry. */
	memset(payload, 0, sizeof(payload));
	size = put_word(payload, 0U, 0xffffffffU);
	error = send_raw(object, KL_APP_INDICATOR_WIRE_SET_SHAPE, payload, size + 8U);
	check(error != 0, "a length of all bits is refused");
	forgive(app);
	size = put_word(payload, 0U, KL_APP_INDICATOR_WIRE_SHAPE_BYTES);
	error = send_raw(object, KL_APP_INDICATOR_WIRE_SET_SHAPE, payload, size);
	check(error != 0, "a length of 2304 without the bytes is refused");
	forgive(app);
	kwl_object_destroy(object);
}

/* Strings that are not strings. */
static void
case_string_lies(
	struct test_app *app)
{
	unsigned char payload[PAYLOAD_LIMIT];
	struct kwl_object *object;
	size_t size;
	size_t at;
	int error;

	object = create(app, "s");

	/* No NUL, an early NUL, a length of 0 (a null string), a length past the request. */
	size = put_bytes(payload, 0U, "abcd", 4U);
	error = send_raw(object, KL_APP_INDICATOR_WIRE_SET_TITLE, payload, size);
	check(error != 0, "a title without its NUL is refused");
	forgive(app);
	size = put_bytes(payload, 0U, "a\0b", 4U);
	error = send_raw(object, KL_APP_INDICATOR_WIRE_SET_TITLE, payload, size);
	check(error != 0, "a title with a NUL within is refused");
	forgive(app);
	size = put_word(payload, 0U, 0U);
	error = send_raw(object, KL_APP_INDICATOR_WIRE_SET_TITLE, payload, size);
	check(error != 0, "a null title is refused");
	forgive(app);
	size = put_word(payload, 0U, 0xffffffffU);
	size = put_word(payload, size, 0U);
	error = send_raw(object, KL_APP_INDICATOR_WIRE_SET_TITLE, payload, size);
	check(error != 0, "a title's length of all bits is refused");
	forgive(app);

	at = put_word(payload, 0U, app->next_id++);
	size = put_bytes(payload, at, "abcd", 4U);
	error = send_raw(app->manager, KL_APP_INDICATOR_WIRE_MANAGER_CREATE, payload, size);
	check(error != 0, "an app ID without its NUL is refused");
	forgive(app);
	size = put_word(payload, at, 0U);
	error = send_raw(app->manager, KL_APP_INDICATOR_WIRE_MANAGER_CREATE, payload, size);
	check(error != 0, "a null app ID is refused");
	forgive(app);
	kwl_object_destroy(object);
	check(records() == 0U, "no record is left");
}

/* Every request cut short, or with bytes after it, is refused. */
static void
case_lengths(
	struct test_app *app)
{
	static const uint32_t opcodes[6] = {
		KL_APP_INDICATOR_WIRE_DESTROY,
		KL_APP_INDICATOR_WIRE_SET_TITLE,
		KL_APP_INDICATOR_WIRE_SET_SHAPE,
		KL_APP_INDICATOR_WIRE_SET_MENU,
		KL_APP_INDICATOR_WIRE_SET_ATTENTION,
		KL_APP_INDICATOR_WIRE_COMMIT
	};
	static unsigned char bodies[6][2320];
	unsigned char payload[PAYLOAD_LIMIT];
	struct kwl_object *object;
	struct kwl_object *menu;
	size_t sizes[6];
	unsigned request;
	unsigned passed;
	size_t cut;
	size_t size;
	int error;

	object = shown(app, "n");
	menu = make_menu(app);
	sizes[0] = 0U;
	sizes[1] = put_bytes(bodies[1], 0U, "Title", 6U);
	sizes[2] = put_bytes(bodies[2], 0U, shape_two, KL_APP_INDICATOR_WIRE_SHAPE_BYTES);
	sizes[3] = put_word(bodies[3], 0U, menu->id);
	sizes[4] = put_word(bodies[4], 0U, 1U);
	sizes[5] = 0U;

	/* Each request, every shorter length of it, and a byte and a word longer. */
	passed = 1U;
	for (request = 0; request < 6U; request++) {
		for (cut = 0; cut < sizes[request]; cut++) {
			error = send_raw(object, opcodes[request], bodies[request], cut);
			if (error == 0)
				passed = 0U;
			forgive(app);
		}
		for (size = sizes[request] + 1U; size <= sizes[request] + 4U; size += 3U) {
			error = send_raw(object, opcodes[request], bodies[request], size);
			if (error == 0)
				passed = 0U;
			forgive(app);
		}
	}
	check(passed, "every short and long request is refused");
	check(kwl_app_indicator_of(object) != NULL && strcmp(kwl_app_indicator_of(object)->title, "n") == 0, "and changes nothing");

	/* create cut short and extended, and the manager's destroy with bytes. */
	passed = 1U;
	memset(payload, 0, sizeof(payload));
	size = create_payload(payload, 500U, "n");
	for (cut = 0; cut < size; cut++) {
		error = send_raw(app->manager, KL_APP_INDICATOR_WIRE_MANAGER_CREATE, payload, cut);
		if (error == 0)
			passed = 0U;
		forgive(app);
	}
	error = send_raw(app->manager, KL_APP_INDICATOR_WIRE_MANAGER_CREATE, payload, size + 4U);
	if (error == 0)
		passed = 0U;
	forgive(app);
	error = send_raw(app->manager, KL_APP_INDICATOR_WIRE_MANAGER_DESTROY, payload, 4U);
	if (error == 0)
		passed = 0U;
	forgive(app);
	check(passed && kwl_find(&app->client, 500U) == NULL, "every short and long manager request is refused");

	/* Opcodes that there are not. */
	error = send_raw(object, 6U, NULL, 0U);
	check(error != 0, "an unknown request of an indicator is refused");
	forgive(app);
	error = send_raw(app->manager, 2U, NULL, 0U);
	check(error != 0, "and of the manager");
	forgive(app);

	kwl_object_destroy(object);
	kwl_object_destroy(menu);
}

/* A menu of the client's own, none, what is no menu, and a menu that goes. */
static void
case_menu(
	struct test_app *app,
	struct test_app *other)
{
	struct kwl_object *object;
	struct kwl_object *menu;
	struct kwl_object *second;
	struct kwl_object *theirs;
	const struct kwl_app_indicator *one;
	unsigned events;
	int error;

	object = shown(app, "m");
	one = kwl_app_indicator_of(object);
	menu = make_menu(app);
	theirs = kwl_create(&other->client, 900U, KWL_MENU, 1U);
	assert(theirs != NULL);

	test_now += 200U;
	error = set_menu(object, menu->id);
	check(error == 0 && one->menu == NULL, "a menu is not seen before the commit");
	error = commit(object);
	check(error == 0 && one->menu == menu, "and then is");

	test_now += 200U;
	error = set_menu(object, 0U);
	error |= commit(object);
	check(error == 0 && one->menu == NULL, "NULL takes the menu away");

	error = set_menu(object, theirs->id);
	expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INVALID_MENU, "another client's menu is refused");
	error = set_menu(object, app->manager->id);
	expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INVALID_MENU, "an object that is no menu is refused");
	error = set_menu(object, 12345U);
	expect_error(app, error, object, KL_APP_INDICATOR_WIRE_ERROR_INVALID_MENU, "an ID that is nothing is refused");

	/* The menu goes while it is shown, and another is only set. */
	test_now += 200U;
	error = set_menu(object, menu->id);
	error |= commit(object);
	second = make_menu(app);
	error |= set_menu(object, second->id);
	check(error == 0 && one->menu == menu, "a second menu is set and not committed");
	events = test_event_count;
	kwl_object_destroy(menu);
	check(one->menu == NULL, "a menu that goes is no longer shown");
	kwl_object_destroy(second);
	test_now += 200U;
	error = commit(object);
	check(error == 0 && one->menu == NULL, "nor is one that was only set");
	check(test_event_count == events, "and the client is told nothing");

	/* The menu goes while a commit that holds it waits. */
	test_now += 200U;
	error = set_title(object, "m1");
	error |= commit(object);
	menu = make_menu(app);
	test_now += 10U;
	error |= set_menu(object, menu->id);
	error |= commit(object);
	check(error == 0 && one->menu == NULL, "a commit with a menu waits");
	kwl_object_destroy(menu);
	test_now += 200U;
	kwl_app_indicator_tick(&test_server, test_now);
	check(one->menu == NULL, "and the menu that went does not come with it");

	kwl_object_destroy(object);
	kwl_object_destroy(theirs);
}

/* The object and the connection go; the manager goes. */
static void
case_gone(
	struct test_app *app)
{
	struct kwl_object *object;
	struct kwl_object *menu;
	unsigned order;
	unsigned events;
	uint32_t id;

	object = shown(app, "g");
	test_server.dirty = 0U;
	events = test_event_count;
	kwl_object_destroy(object);
	check(listed(NULL) == 0U && records() == 0U && test_server.dirty == 1U, "a destroyed object leaves no record and draws");
	check(test_event_count == events, "and sends nothing");

	object = create(app, "g");
	test_server.dirty = 0U;
	kwl_object_destroy(object);
	check(records() == 0U && test_server.dirty == 0U, "a never shown one leaves without drawing");

	/* The connection ends: the menu first, and the indicator first. */
	for (order = 0; order < 2U; order++) {
		object = shown(app, "g");
		menu = make_menu(app);
		test_now += 200U;
		(void)set_menu(object, menu->id);
		(void)commit(object);
		app->client.fatal = 1U;
		if (order == 0U) {
			kwl_object_destroy(menu);
			kwl_object_destroy(object);
		} else {
			kwl_object_destroy(object);
			kwl_object_destroy(menu);
		}
		app->client.fatal = 0U;
		check(records() == 0U && listed(NULL) == 0U, order == 0U ? "a connection gone, the menu first: no record" : "a connection gone, the indicator first: no record");
	}

	/* The manager's destroy leaves its indicators. */
	object = shown(app, "g");
	id = object->id;
	check(send_raw(app->manager, KL_APP_INDICATOR_WIRE_MANAGER_DESTROY, NULL, 0U) == 0, "the manager is destroyed");
	check(kwl_find(&app->client, 2U) == NULL && listed(NULL) == 1U, "its indicator stays");
	app->manager = kwl_create(&app->client, 2U, KWL_APP_INDICATOR_MANAGER, 1U);
	assert(app->manager != NULL);
	check(send_raw(object, KL_APP_INDICATOR_WIRE_DESTROY, NULL, 0U) == 0, "an indicator's destroy request");
	check(records() == 0U && kwl_find(&app->client, id) == NULL, "leaves nothing");
}

/* A commit past ten a second waits, and comes once at its time. */
static void
case_rate(
	struct test_app *app)
{
	struct kwl_object *object;
	const struct kwl_app_indicator *one;
	char title[32];
	char seen[128];
	unsigned count;
	unsigned applied;
	uint64_t start;
	uint32_t serial;
	int error;

	test_now = 100000U;
	object = shown(app, "r");
	one = kwl_app_indicator_of(object);
	serial = one->serial;

	test_now += 10U;
	test_wake = UINT64_MAX;
	error = set_title(object, "second");
	error |= set_shape(object, shape_two);
	error |= commit(object);
	check(error == 0 && strcmp(one->title, "r") == 0, "a commit too soon waits");
	kwl_app_indicator_tick(&test_server, test_now);
	check(test_wake == 100100U && strcmp(one->title, "r") == 0, "the loop is woken when it may come");

	/* The latest commit that waits is the one taken, not what is set after it. */
	error = set_title(object, "third");
	error |= commit(object);
	error |= set_title(object, "not committed");
	check(error == 0, "more requests while it waits");
	test_now = 100099U;
	kwl_app_indicator_tick(&test_server, test_now);
	check(strcmp(one->title, "r") == 0, "not before the time");
	test_now = 100100U;
	test_server.dirty = 0U;
	kwl_app_indicator_tick(&test_server, test_now);
	check(strcmp(one->title, "third") == 0, "a set_title after a waiting commit does not come with it");
	check(one->serial != serial && test_server.dirty == 1U, "the waiting commit's shape comes and is drawn");
	check(test_wake == UINT64_MAX, "and nothing waits");
	test_now = 100200U;
	kwl_app_indicator_tick(&test_server, test_now);
	check(strcmp(one->title, "third") == 0, "once");

	/* A commit past the time comes at once, even before the tick. */
	test_now = 100210U;
	error = set_title(object, "fourth");
	error |= commit(object);
	check(error == 0 && strcmp(one->title, "fourth") == 0, "a commit past the time comes at once");
	test_now = 100220U;
	error = set_title(object, "fifth");
	error |= commit(object);
	test_now = 100320U;
	error |= set_title(object, "sixth");
	error |= commit(object);
	check(error == 0 && strcmp(one->title, "sixth") == 0, "and a later one takes over from one that waits");
	kwl_app_indicator_tick(&test_server, test_now);
	check(strcmp(one->title, "sixth") == 0 && test_wake == UINT64_MAX, "the older one does not come back");

	/* 1000 commits in a second show at most 10 changes, and the last at the end. */
	test_now = 200000U;
	start = test_now;
	applied = 0U;
	snprintf(seen, sizeof(seen), "%s", one->title);
	for (count = 0; count < 1000U; count++) {
		snprintf(title, sizeof(title), "n%u", count);
		test_now = start + count;
		kwl_app_indicator_tick(&test_server, test_now);
		if (strcmp(one->title, seen) != 0) {
			applied++;
			snprintf(seen, sizeof(seen), "%s", one->title);
		}
		error = set_title(object, title);
		error |= commit(object);
		assert(error == 0);
		if (strcmp(one->title, seen) != 0) {
			applied++;
			snprintf(seen, sizeof(seen), "%s", one->title);
		}
	}
	check(applied <= 10U && applied >= 9U, "1000 commits in a second show at most 10");
	test_now = start + 1100U;
	kwl_app_indicator_tick(&test_server, test_now);
	check(strcmp(one->title, "n999") == 0, "and the last comes");

	/* One that goes while a commit waits leaves no record. */
	test_now += 1U;
	error = set_title(object, "gone");
	error |= commit(object);
	kwl_object_destroy(object);
	test_now += 500U;
	kwl_app_indicator_tick(&test_server, test_now);
	check(error == 0 && records() == 0U && test_wake == UINT64_MAX, "an object gone with a commit waiting");

	/* A failed client's waiting commit is not taken. */
	object = shown(app, "f");
	one = kwl_app_indicator_of(object);
	test_now += 10U;
	(void)set_title(object, "lost");
	(void)commit(object);
	app->client.fatal = 1U;
	test_now += 500U;
	kwl_app_indicator_tick(&test_server, test_now);
	check(strcmp(one->title, "f") == 0 && test_wake == UINT64_MAX, "a failed client's waiting commit is not taken");
	app->client.fatal = 0U;
	kwl_object_destroy(object);
}

/* A press with no menu tells the client, with a serial of the server's. */
static void
case_pressed(
	struct test_app *app)
{
	struct kwl_object *object;
	unsigned events;

	object = shown(app, "p");
	events = test_event_count;
	kwl_app_indicator_pressed(object);
	check(test_event_count == events + 1U &&
	      test_events[events].object == object->id &&
	      test_events[events].opcode == KL_APP_INDICATOR_WIRE_EVENT_PRESSED &&
	      test_events[events].word == test_serial, "a press is told with a new serial");
	app->client.fatal = 1U;
	kwl_app_indicator_pressed(object);
	check(test_event_count == events + 1U, "a failed client is told nothing");
	app->client.fatal = 0U;
	kwl_object_destroy(object);
}

/* Four of a client, thirty two of all, and what a refused one hears. */
static void
case_limits(void)
{
	const struct kwl_app_indicator *list[64];
	struct test_app *own[9];
	struct kwl_object *objects[9][4];
	struct kwl_object *extra;
	struct kwl_object *refused;
	unsigned client;
	unsigned index;
	unsigned events;
	unsigned count;
	int error;

	for (client = 0; client < 9U; client++)
		own[client] = app_start();

	/* The fifth of one client is an error of the manager. */
	for (index = 0; index < 4U; index++)
		objects[0][index] = shown(own[0], "lim");
	(void)create_with(own[0], "lim", &error);
	expect_error(own[0], error, own[0]->manager, KL_APP_INDICATOR_WIRE_MANAGER_ERROR_TOO_MANY, "a client's fifth is too many");
	check(records() == 4U, "and makes no record");

	/* Thirty two of all, over eight clients. */
	for (client = 1; client < 8U; client++) {
		for (index = 0; index < 4U; index++)
			objects[client][index] = shown(own[client], "lim");
	}
	check(listed(NULL) == 32U, "thirty two are shown");

	events = test_event_count;
	refused = create(own[8], "over");
	check(test_event_count == events + 1U &&
	      test_events[events].client == &own[8]->client &&
	      test_events[events].object == refused->id &&
	      test_events[events].opcode == KL_APP_INDICATOR_WIRE_EVENT_REFUSED &&
	      test_events[events].word == KL_APP_INDICATOR_WIRE_REASON_FULL, "the thirty third is told it is refused");
	check(kwl_app_indicator_of(refused) == NULL && listed(NULL) == 32U, "and is not listed");

	/* Its requests are thrown away, even a commit with nothing; their shape is still checked. */
	error = commit(refused);
	check(error == 0, "a refused one's commit with nothing is ignored");
	error = set_title(refused, "x");
	error |= set_shape(refused, shape_one);
	error |= set_menu(refused, 0U);
	error |= set_attention(refused, 1U);
	error |= commit(refused);
	check(error == 0 && listed(NULL) == 32U, "a complete one too, and nothing shows");
	error = set_attention(refused, 5U);
	expect_error(own[8], error, refused, KL_APP_INDICATOR_WIRE_ERROR_INVALID_VALUE, "a bad mark of a refused one is still an error");
	error = send_raw(refused, KL_APP_INDICATOR_WIRE_SET_TITLE, NULL, 0U);
	check(error != 0, "and a short request");
	forgive(own[8]);
	error = send_raw(refused, 9U, NULL, 0U);
	check(error != 0, "and an unknown one");
	forgive(own[8]);

	/* A refused one counts to its client's four. */
	for (index = 0; index < 3U; index++)
		(void)create(own[8], "over");
	(void)create_with(own[8], "over", &error);
	expect_error(own[8], error, own[8]->manager, KL_APP_INDICATOR_WIRE_MANAGER_ERROR_TOO_MANY, "a refused one counts to the client's four");

	/* A place freed is taken by a new one. */
	kwl_object_destroy(objects[3][1]);
	kwl_object_destroy(refused);
	events = test_event_count;
	extra = shown(own[8], "freed");
	check(test_event_count == events && listed(NULL) == 32U && kwl_app_indicator_of(extra) != NULL, "a freed place is taken");

	/* The order they were made in. */
	count = listed(list);
	check(count == 32U && list[0]->object == objects[0][0] && list[1]->object == objects[0][1] && list[count - 1U]->object == extra, "listed in the order they were made");
	check(kwl_app_indicators(list, 3U) == 3U && list[2]->object == objects[0][2], "no more than the room");

	clear_all();
	check(records() == 0U, "all gone: no record");
}

int
main(void)
{
	struct test_app *app;
	struct test_app *other;
	unsigned index;

	for (index = 0; index < sizeof(shape_one); index++) {
		shape_one[index] = (uint8_t)index;
		shape_two[index] = (uint8_t)(255U - (index & 255U));
	}

	app = app_start();
	other = app_start();

	case_first(app);
	case_serial(app);
	case_strings(app);
	case_values(app);
	case_array_lies(app);
	case_string_lies(app);
	case_lengths(app);
	case_menu(app, other);
	case_gone(app);
	case_rate(app);
	case_pressed(app);
	case_limits();

	printf("app-indicator host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}
