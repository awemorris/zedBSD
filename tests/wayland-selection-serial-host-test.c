/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of wl_data_device.set_selection and
 * zwp_primary_selection_device_v1.set_selection focus and serial validation
 * in userland/desktop/wayland/data.c and userland/desktop/wayland/primary.c.
 */

#include "userland/desktop/wayland/data.h"

#include <stdio.h>
#include <string.h>

/* Wire opcodes for wl_data_device / wl_data_source. */
#define DATA_DEVICE_SET_SELECTION	1U
#define DATA_SOURCE_CANCELLED		2U

/* Wire opcodes for zwp_primary_selection_device_v1 / source_v1. */
#define PRIMARY_DEVICE_SET_SELECTION	0U
#define PRIMARY_SOURCE_CANCELLED	1U

/* Recorded protocol event emitted during a test step. */
struct emitted_event {
	struct kwl_client *client;
	uint32_t id;
	uint32_t opcode;
};

/* Maximum events recorded during one test step. */
#define RECORDED_EVENTS_MAX	32U

/* Test counters for checks and failures. */
static unsigned test_checks;
static unsigned test_failures;

/* Recorded kwl_emit calls for the current test step. */
static struct emitted_event recorded_events[RECORDED_EVENTS_MAX];
static unsigned recorded_event_count;

/* Count of kwl_clipboard_selected calls and the last source passed to it. */
static unsigned clipboard_selected_calls;
static struct kwl_object *clipboard_selected_source;

/* Pool of server-allocated offer objects returned by kwl_create_server. */
static struct kwl_object server_offers[16];
static unsigned server_offer_count;

static void reset_observations(void);
static void check_int(long long got, long long want, const char *name);
static void check_ptr(const void *got, const void *want, const char *name);
static int has_emitted(const struct kwl_client *client, uint32_t id, uint32_t opcode);
static void init_client(struct kwl_server *server, struct kwl_client *client, uint64_t number);
static void add_object(struct kwl_client *client, struct kwl_object *object, uint32_t id, enum kwl_kind kind);
static int call_data_set_selection(struct kwl_object *device, uint32_t source_id, uint32_t serial);
static int call_primary_set_selection(struct kwl_object *device, uint32_t source_id, uint32_t serial);
static void test_clipboard_selection(void);
static void test_clipboard_wrap(void);
static void test_primary_selection(void);
static void test_primary_wrap(void);
static void test_selection_independence(void);

/* Looks up an object by protocol ID on a test client. */
struct kwl_object *
kwl_find(
	struct kwl_client *client,
	uint32_t id)
{
	struct kwl_object *object;

	/* Walks the client's object list for the requested ID. */
	for (object = client->objects; object != NULL; object = object->next) {
		if (object->id == id && !object->dead)
			return object;
	}

	/* Reports that no live object has that ID. */
	return NULL;
}

/* Allocates a server-side offer object for selection notifications. */
struct kwl_object *
kwl_create_server(
	struct kwl_client *client,
	enum kwl_kind kind,
	uint32_t version)
{
	struct kwl_object *object;

	/* Refuses allocation when the test pool is exhausted. */
	if (server_offer_count >= sizeof(server_offers) / sizeof(server_offers[0]))
		return NULL;

	/* Initializes the offer from the test pool. */
	object = &server_offers[server_offer_count];
	server_offer_count++;
	memset(object, 0, sizeof(*object));
	object->client = client;
	object->id = 0xff000000U + server_offer_count;
	object->kind = kind;
	object->version = version;

	/* Returns the new server object. */
	return object;
}

/* Records one emitted Wayland event without performing socket I/O. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t id,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	(void)payload;
	(void)size;

	/* Stores the event when space remains in the observation buffer. */
	if (recorded_event_count < RECORDED_EVENTS_MAX) {
		recorded_events[recorded_event_count].client = client;
		recorded_events[recorded_event_count].id = id;
		recorded_events[recorded_event_count].opcode = opcode;
		recorded_event_count++;
	}

	/* Reports successful queueing. */
	return 0;
}

/* Records a clipboard history selection notification. */
void
kwl_clipboard_selected(
	struct kwl_server *server,
	struct kwl_object *source)
{
	(void)server;

	/* Records the notification for test assertions. */
	clipboard_selected_calls++;
	clipboard_selected_source = source;
}

/* The history hears the selection's source went: nothing to do here. */
void
kwl_clipboard_gone(
	struct kwl_server *server)
{
	(void)server;
}

int
main(void)
{
	/* Runs clipboard, primary selection, wrap-around, and independence checks. */
	test_clipboard_selection();
	test_clipboard_wrap();
	test_primary_selection();
	test_primary_wrap();
	test_selection_independence();

	/* Reports the test summary. */
	printf("wayland-selection-serial-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Reports that every check passed. */
	return 0;
}

/* Verifies focus and serial rules for wl_data_device.set_selection. */
static void
test_clipboard_selection(void)
{
	struct kwl_server server;
	struct kwl_client focused_client;
	struct kwl_client other_client;
	struct kwl_object focused_surface;
	struct kwl_object focused_device;
	struct kwl_object focused_source_a;
	struct kwl_object focused_source_b;
	struct kwl_object focused_source_c;
	struct kwl_object other_device;
	struct kwl_object other_source;
	int error;
	int cancelled;

	/* Initializes one server with a focused client and an unfocused client. */
	memset(&server, 0, sizeof(server));
	server.serial = 100U;
	init_client(&server, &focused_client, 1U);
	init_client(&server, &other_client, 2U);
	focused_client.next = &other_client;
	server.clients = &focused_client;

	/* Registers protocol objects for both clients. */
	add_object(&focused_client, &focused_surface, 10U, KWL_SURFACE);
	add_object(&focused_client, &focused_device, 11U, KWL_DATA_DEVICE);
	add_object(&focused_client, &focused_source_a, 12U, KWL_DATA_SOURCE);
	add_object(&focused_client, &focused_source_b, 13U, KWL_DATA_SOURCE);
	add_object(&focused_client, &focused_source_c, 14U, KWL_DATA_SOURCE);
	add_object(&other_client, &other_device, 21U, KWL_DATA_DEVICE);
	add_object(&other_client, &other_source, 22U, KWL_DATA_SOURCE);
	server.focus = &focused_surface;

	/* 1. Focused client with a valid serial sets the selection. */
	reset_observations();
	error = call_data_set_selection(&focused_device, focused_source_a.id, 50U);
	check_int(error, 0, "clipboard: focused valid serial returns 0");
	check_ptr(server.selection, &focused_source_a, "clipboard: focused valid serial sets selection");
	check_int(clipboard_selected_calls, 1, "clipboard: focused valid serial notifies clipboard history");

	/* 2. Unfocused client cannot replace the selection; its source is cancelled. */
	reset_observations();
	error = call_data_set_selection(&other_device, other_source.id, 60U);
	check_int(error, 0, "clipboard: unfocused client returns 0");
	check_ptr(server.selection, &focused_source_a, "clipboard: unfocused client keeps existing selection");
	cancelled = has_emitted(&other_client, other_source.id, DATA_SOURCE_CANCELLED);
	check_int(cancelled, 1, "clipboard: unfocused client source receives cancelled");
	check_int(clipboard_selected_calls, 0, "clipboard: unfocused client does not notify clipboard history");

	/* 3. Unfocused client cannot clear the selection with a null source. */
	reset_observations();
	error = call_data_set_selection(&other_device, 0U, 60U);
	check_int(error, 0, "clipboard: unfocused clear returns 0");
	check_ptr(server.selection, &focused_source_a, "clipboard: unfocused clear keeps existing selection");

	/* 4. Focused client with serial 0 is ignored and its source is cancelled. */
	reset_observations();
	error = call_data_set_selection(&focused_device, focused_source_b.id, 0U);
	check_int(error, 0, "clipboard: zero serial returns 0");
	check_ptr(server.selection, &focused_source_a, "clipboard: zero serial keeps existing selection");
	cancelled = has_emitted(&focused_client, focused_source_b.id, DATA_SOURCE_CANCELLED);
	check_int(cancelled, 1, "clipboard: zero serial cancels rejected source");

	/* 5. Focused client with a serial older than the active selection is ignored. */
	reset_observations();
	error = call_data_set_selection(&focused_device, focused_source_b.id, 49U);
	check_int(error, 0, "clipboard: older serial returns 0");
	check_ptr(server.selection, &focused_source_a, "clipboard: older serial keeps existing selection");
	cancelled = has_emitted(&focused_client, focused_source_b.id, DATA_SOURCE_CANCELLED);
	check_int(cancelled, 1, "clipboard: older serial cancels rejected source");

	/* 6. Focused client with a serial ahead of server->serial is ignored. */
	reset_observations();
	error = call_data_set_selection(&focused_device, focused_source_b.id, 101U);
	check_int(error, 0, "clipboard: future serial returns 0");
	check_ptr(server.selection, &focused_source_a, "clipboard: future serial keeps existing selection");
	cancelled = has_emitted(&focused_client, focused_source_b.id, DATA_SOURCE_CANCELLED);
	check_int(cancelled, 1, "clipboard: future serial cancels rejected source");

	/* 7. Focused client repeating the same serial replaces the selection. */
	reset_observations();
	error = call_data_set_selection(&focused_device, focused_source_b.id, 50U);
	check_int(error, 0, "clipboard: same serial returns 0");
	check_ptr(server.selection, &focused_source_b, "clipboard: same serial replaces selection");
	cancelled = has_emitted(&focused_client, focused_source_a.id, DATA_SOURCE_CANCELLED);
	check_int(cancelled, 1, "clipboard: replaced source receives cancelled");

	/* 8. Focused client with a newer serial up to server->serial replaces the selection. */
	reset_observations();
	error = call_data_set_selection(&focused_device, focused_source_c.id, 100U);
	check_int(error, 0, "clipboard: newer serial returns 0");
	check_ptr(server.selection, &focused_source_c, "clipboard: newer serial replaces selection");

	/* 9. Focused client with a valid serial can clear the selection. */
	reset_observations();
	error = call_data_set_selection(&focused_device, 0U, 100U);
	check_int(error, 0, "clipboard: focused clear returns 0");
	check_ptr(server.selection, NULL, "clipboard: focused clear empties selection");
	cancelled = has_emitted(&focused_client, focused_source_c.id, DATA_SOURCE_CANCELLED);
	check_int(cancelled, 1, "clipboard: cleared source receives cancelled");

	/* 10. Request with no focused surface is ignored. */
	error = call_data_set_selection(&focused_device, focused_source_b.id, 100U);
	check_int(error, 0, "clipboard: restore before no-focus returns 0");
	server.focus = NULL;
	reset_observations();
	error = call_data_set_selection(&focused_device, focused_source_c.id, 100U);
	check_int(error, 0, "clipboard: no focus returns 0");
	check_ptr(server.selection, &focused_source_b, "clipboard: no focus keeps existing selection");
	cancelled = has_emitted(&focused_client, focused_source_c.id, DATA_SOURCE_CANCELLED);
	check_int(cancelled, 1, "clipboard: no focus cancels rejected source");
}

/* Verifies 32-bit serial wrap-around ordering for wl_data_device.set_selection. */
static void
test_clipboard_wrap(void)
{
	struct kwl_server server;
	struct kwl_client client;
	struct kwl_object surface;
	struct kwl_object device;
	struct kwl_object source_a;
	struct kwl_object source_b;
	struct kwl_object source_c;
	int error;
	int cancelled;

	/* Initializes a fresh server at the top of the 32-bit serial range. */
	memset(&server, 0, sizeof(server));
	server.serial = 0xffffffffU;
	init_client(&server, &client, 1U);
	server.clients = &client;
	add_object(&client, &surface, 10U, KWL_SURFACE);
	add_object(&client, &device, 11U, KWL_DATA_DEVICE);
	add_object(&client, &source_a, 12U, KWL_DATA_SOURCE);
	add_object(&client, &source_b, 13U, KWL_DATA_SOURCE);
	add_object(&client, &source_c, 14U, KWL_DATA_SOURCE);
	server.focus = &surface;

	/* Sets selection at UINT32_MAX, then advances past wrap to 1. */
	reset_observations();
	error = call_data_set_selection(&device, source_a.id, 0xffffffffU);
	check_int(error, 0, "clipboard wrap: max uint32 serial returns 0");
	check_ptr(server.selection, &source_a, "clipboard wrap: max uint32 serial sets selection");

	server.serial = 2U;
	reset_observations();
	error = call_data_set_selection(&device, source_b.id, 1U);
	check_int(error, 0, "clipboard wrap: wrapped newer serial returns 0");
	check_ptr(server.selection, &source_b, "clipboard wrap: wrapped newer serial replaces selection");

	/* Rejects the pre-wrap serial once the wrapped serial was accepted. */
	reset_observations();
	error = call_data_set_selection(&device, source_c.id, 0xffffffffU);
	check_int(error, 0, "clipboard wrap: pre-wrap older serial returns 0");
	check_ptr(server.selection, &source_b, "clipboard wrap: pre-wrap older serial is ignored");
	cancelled = has_emitted(&client, source_c.id, DATA_SOURCE_CANCELLED);
	check_int(cancelled, 1, "clipboard wrap: pre-wrap older serial cancels rejected source");
}

/* Verifies focus and serial rules for zwp_primary_selection_device_v1.set_selection. */
static void
test_primary_selection(void)
{
	struct kwl_server server;
	struct kwl_client focused_client;
	struct kwl_client other_client;
	struct kwl_object focused_surface;
	struct kwl_object focused_device;
	struct kwl_object focused_source_a;
	struct kwl_object focused_source_b;
	struct kwl_object focused_source_c;
	struct kwl_object other_device;
	struct kwl_object other_source;
	int error;
	int cancelled;

	/* Initializes one server with a focused client and an unfocused client. */
	memset(&server, 0, sizeof(server));
	server.serial = 100U;
	init_client(&server, &focused_client, 1U);
	init_client(&server, &other_client, 2U);
	focused_client.next = &other_client;
	server.clients = &focused_client;

	/* Registers primary selection protocol objects for both clients. */
	add_object(&focused_client, &focused_surface, 10U, KWL_SURFACE);
	add_object(&focused_client, &focused_device, 31U, KWL_PRIMARY_DEVICE);
	add_object(&focused_client, &focused_source_a, 32U, KWL_PRIMARY_SOURCE);
	add_object(&focused_client, &focused_source_b, 33U, KWL_PRIMARY_SOURCE);
	add_object(&focused_client, &focused_source_c, 34U, KWL_PRIMARY_SOURCE);
	add_object(&other_client, &other_device, 41U, KWL_PRIMARY_DEVICE);
	add_object(&other_client, &other_source, 42U, KWL_PRIMARY_SOURCE);
	server.focus = &focused_surface;

	/* 1. Focused client with a valid serial sets the primary selection. */
	reset_observations();
	error = call_primary_set_selection(&focused_device, focused_source_a.id, 50U);
	check_int(error, 0, "primary: focused valid serial returns 0");
	check_ptr(server.primary, &focused_source_a, "primary: focused valid serial sets selection");

	/* 2. Unfocused client cannot replace the primary selection; its source is cancelled. */
	reset_observations();
	error = call_primary_set_selection(&other_device, other_source.id, 60U);
	check_int(error, 0, "primary: unfocused client returns 0");
	check_ptr(server.primary, &focused_source_a, "primary: unfocused client keeps existing selection");
	cancelled = has_emitted(&other_client, other_source.id, PRIMARY_SOURCE_CANCELLED);
	check_int(cancelled, 1, "primary: unfocused client source receives cancelled");

	/* 3. Unfocused client cannot clear the primary selection with a null source. */
	reset_observations();
	error = call_primary_set_selection(&other_device, 0U, 60U);
	check_int(error, 0, "primary: unfocused clear returns 0");
	check_ptr(server.primary, &focused_source_a, "primary: unfocused clear keeps existing selection");

	/* 4. Focused client with serial 0 is ignored and its source is cancelled. */
	reset_observations();
	error = call_primary_set_selection(&focused_device, focused_source_b.id, 0U);
	check_int(error, 0, "primary: zero serial returns 0");
	check_ptr(server.primary, &focused_source_a, "primary: zero serial keeps existing selection");
	cancelled = has_emitted(&focused_client, focused_source_b.id, PRIMARY_SOURCE_CANCELLED);
	check_int(cancelled, 1, "primary: zero serial cancels rejected source");

	/* 5. Focused client with an older serial is ignored and its source is cancelled. */
	reset_observations();
	error = call_primary_set_selection(&focused_device, focused_source_b.id, 49U);
	check_int(error, 0, "primary: older serial returns 0");
	check_ptr(server.primary, &focused_source_a, "primary: older serial keeps existing selection");
	cancelled = has_emitted(&focused_client, focused_source_b.id, PRIMARY_SOURCE_CANCELLED);
	check_int(cancelled, 1, "primary: older serial cancels rejected source");

	/* 6. Focused client with a future serial is ignored and its source is cancelled. */
	reset_observations();
	error = call_primary_set_selection(&focused_device, focused_source_b.id, 101U);
	check_int(error, 0, "primary: future serial returns 0");
	check_ptr(server.primary, &focused_source_a, "primary: future serial keeps existing selection");
	cancelled = has_emitted(&focused_client, focused_source_b.id, PRIMARY_SOURCE_CANCELLED);
	check_int(cancelled, 1, "primary: future serial cancels rejected source");

	/* 7. Focused client repeating the same serial replaces the primary selection. */
	reset_observations();
	error = call_primary_set_selection(&focused_device, focused_source_b.id, 50U);
	check_int(error, 0, "primary: same serial returns 0");
	check_ptr(server.primary, &focused_source_b, "primary: same serial replaces selection");
	cancelled = has_emitted(&focused_client, focused_source_a.id, PRIMARY_SOURCE_CANCELLED);
	check_int(cancelled, 1, "primary: replaced source receives cancelled");

	/* 8. Focused client with a newer serial up to server->serial replaces the primary selection. */
	reset_observations();
	error = call_primary_set_selection(&focused_device, focused_source_c.id, 100U);
	check_int(error, 0, "primary: newer serial returns 0");
	check_ptr(server.primary, &focused_source_c, "primary: newer serial replaces selection");

	/* 9. Focused client with a valid serial can clear the primary selection. */
	reset_observations();
	error = call_primary_set_selection(&focused_device, 0U, 100U);
	check_int(error, 0, "primary: focused clear returns 0");
	check_ptr(server.primary, NULL, "primary: focused clear empties selection");
	cancelled = has_emitted(&focused_client, focused_source_c.id, PRIMARY_SOURCE_CANCELLED);
	check_int(cancelled, 1, "primary: cleared source receives cancelled");

	/* 10. Request with no focused surface is ignored. */
	error = call_primary_set_selection(&focused_device, focused_source_b.id, 100U);
	check_int(error, 0, "primary: restore before no-focus returns 0");
	server.focus = NULL;
	reset_observations();
	error = call_primary_set_selection(&focused_device, focused_source_c.id, 100U);
	check_int(error, 0, "primary: no focus returns 0");
	check_ptr(server.primary, &focused_source_b, "primary: no focus keeps existing selection");
	cancelled = has_emitted(&focused_client, focused_source_c.id, PRIMARY_SOURCE_CANCELLED);
	check_int(cancelled, 1, "primary: no focus cancels rejected source");
}

/* Verifies 32-bit serial wrap-around ordering for primary selection. */
static void
test_primary_wrap(void)
{
	struct kwl_server server;
	struct kwl_client client;
	struct kwl_object surface;
	struct kwl_object device;
	struct kwl_object source_a;
	struct kwl_object source_b;
	struct kwl_object source_c;
	int error;
	int cancelled;

	/* Initializes a fresh server at the top of the 32-bit serial range. */
	memset(&server, 0, sizeof(server));
	server.serial = 0xffffffffU;
	init_client(&server, &client, 1U);
	server.clients = &client;
	add_object(&client, &surface, 10U, KWL_SURFACE);
	add_object(&client, &device, 31U, KWL_PRIMARY_DEVICE);
	add_object(&client, &source_a, 32U, KWL_PRIMARY_SOURCE);
	add_object(&client, &source_b, 33U, KWL_PRIMARY_SOURCE);
	add_object(&client, &source_c, 34U, KWL_PRIMARY_SOURCE);
	server.focus = &surface;

	/* Sets primary selection at UINT32_MAX, then advances past wrap to 1. */
	reset_observations();
	error = call_primary_set_selection(&device, source_a.id, 0xffffffffU);
	check_int(error, 0, "primary wrap: max uint32 serial returns 0");
	check_ptr(server.primary, &source_a, "primary wrap: max uint32 serial sets selection");

	server.serial = 2U;
	reset_observations();
	error = call_primary_set_selection(&device, source_b.id, 1U);
	check_int(error, 0, "primary wrap: wrapped newer serial returns 0");
	check_ptr(server.primary, &source_b, "primary wrap: wrapped newer serial replaces selection");

	/* Rejects the pre-wrap serial once the wrapped serial was accepted. */
	reset_observations();
	error = call_primary_set_selection(&device, source_c.id, 0xffffffffU);
	check_int(error, 0, "primary wrap: pre-wrap older serial returns 0");
	check_ptr(server.primary, &source_b, "primary wrap: pre-wrap older serial is ignored");
	cancelled = has_emitted(&client, source_c.id, PRIMARY_SOURCE_CANCELLED);
	check_int(cancelled, 1, "primary wrap: pre-wrap older serial cancels rejected source");
}

/* Verifies that clipboard and primary selection track their accepted serials independently. */
static void
test_selection_independence(void)
{
	struct kwl_server server;
	struct kwl_client client;
	struct kwl_object surface;
	struct kwl_object data_device;
	struct kwl_object data_source_a;
	struct kwl_object data_source_b;
	struct kwl_object primary_device;
	struct kwl_object primary_source_a;
	struct kwl_object primary_source_b;
	int error;

	/* Initializes one focused client with both clipboard and primary selection devices. */
	memset(&server, 0, sizeof(server));
	server.serial = 100U;
	init_client(&server, &client, 1U);
	server.clients = &client;
	add_object(&client, &surface, 10U, KWL_SURFACE);
	add_object(&client, &data_device, 11U, KWL_DATA_DEVICE);
	add_object(&client, &data_source_a, 12U, KWL_DATA_SOURCE);
	add_object(&client, &data_source_b, 13U, KWL_DATA_SOURCE);
	add_object(&client, &primary_device, 31U, KWL_PRIMARY_DEVICE);
	add_object(&client, &primary_source_a, 32U, KWL_PRIMARY_SOURCE);
	add_object(&client, &primary_source_b, 33U, KWL_PRIMARY_SOURCE);
	server.focus = &surface;

	/* Sets clipboard at serial 90, then sets primary at an earlier serial 60. */
	reset_observations();
	error = call_data_set_selection(&data_device, data_source_a.id, 90U);
	check_int(error, 0, "independence: clipboard serial 90 returns 0");
	check_ptr(server.selection, &data_source_a, "independence: clipboard serial 90 accepted");

	reset_observations();
	error = call_primary_set_selection(&primary_device, primary_source_a.id, 60U);
	check_int(error, 0, "independence: primary serial 60 returns 0");
	check_ptr(server.primary, &primary_source_a, "independence: primary serial 60 not blocked by clipboard 90");

	/* Advances primary to serial 95, then updates clipboard at serial 90. */
	reset_observations();
	error = call_primary_set_selection(&primary_device, primary_source_b.id, 95U);
	check_int(error, 0, "independence: primary serial 95 returns 0");
	check_ptr(server.primary, &primary_source_b, "independence: primary serial 95 accepted");

	reset_observations();
	error = call_data_set_selection(&data_device, data_source_b.id, 90U);
	check_int(error, 0, "independence: clipboard serial 90 after primary 95 returns 0");
	check_ptr(server.selection, &data_source_b, "independence: clipboard serial 90 not blocked by primary 95");
}

/* Clears recorded events and counters before a test step. */
static void
reset_observations(void)
{
	recorded_event_count = 0U;
	clipboard_selected_calls = 0U;
	clipboard_selected_source = NULL;
	server_offer_count = 0U;
}

/* Counts one integer comparison and prints a diagnostic on mismatch. */
static void
check_int(
	long long got,
	long long want,
	const char *name)
{
	test_checks++;
	if (got != want) {
		test_failures++;
		printf("FAIL %s: got %lld want %lld\n", name, got, want);
	}
}

/* Counts one pointer comparison and prints a diagnostic on mismatch. */
static void
check_ptr(
	const void *got,
	const void *want,
	const char *name)
{
	test_checks++;
	if (got != want) {
		test_failures++;
		printf("FAIL %s: got %p want %p\n", name, got, want);
	}
}

/* Reports whether a matching event was emitted during the current step. */
static int
has_emitted(
	const struct kwl_client *client,
	uint32_t id,
	uint32_t opcode)
{
	unsigned index;

	/* Searches the recorded events for the target client, object ID, and opcode. */
	for (index = 0U; index < recorded_event_count; index++) {
		if (recorded_events[index].client == client &&
		    recorded_events[index].id == id &&
		    recorded_events[index].opcode == opcode)
			return 1;
	}

	/* Reports that no matching event was recorded. */
	return 0;
}

/* Initializes a minimal client attached to the test server. */
static void
init_client(
	struct kwl_server *server,
	struct kwl_client *client,
	uint64_t number)
{
	memset(client, 0, sizeof(*client));
	client->server = server;
	client->number = number;
}

/* Registers a protocol object on a test client. */
static void
add_object(
	struct kwl_client *client,
	struct kwl_object *object,
	uint32_t id,
	enum kwl_kind kind)
{
	memset(object, 0, sizeof(*object));
	object->client = client;
	object->id = id;
	object->kind = kind;
	object->version = 3U;
	object->next = client->objects;
	client->objects = object;
}

/* Dispatches one wl_data_device.set_selection wire payload through kwl_data_request. */
static int
call_data_set_selection(
	struct kwl_object *device,
	uint32_t source_id,
	uint32_t serial)
{
	unsigned char payload[8];
	int error;

	/* Packs source ID and serial in native byte order as the wire decoder provides. */
	memcpy(payload, &source_id, sizeof(source_id));
	memcpy(payload + 4U, &serial, sizeof(serial));

	/* Invokes the data device request handler. */
	error = kwl_data_request(device, DATA_DEVICE_SET_SELECTION, payload, sizeof(payload));
	if (error != 0)
		return error;

	/* Reports successful dispatch. */
	return 0;
}

/* Dispatches one zwp_primary_selection_device_v1.set_selection wire payload through kwl_primary_request. */
static int
call_primary_set_selection(
	struct kwl_object *device,
	uint32_t source_id,
	uint32_t serial)
{
	unsigned char payload[8];
	int error;

	/* Packs source ID and serial in native byte order as the wire decoder provides. */
	memcpy(payload, &source_id, sizeof(source_id));
	memcpy(payload + 4U, &serial, sizeof(serial));

	/* Invokes the primary selection device request handler. */
	error = kwl_primary_request(device, PRIMARY_DEVICE_SET_SELECTION, payload, sizeof(payload));
	if (error != 0)
		return error;

	/* Reports successful dispatch. */
	return 0;
}
