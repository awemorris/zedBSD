/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the page's side of WebGPU (libbrowser/webgpu: the command
 * stream, the dispatch of the commands and the client), run against the device
 * layer on the backend that touches no GPU.
 *
 * The flush function runs the chunks on the spot, or holds them for a check to
 * run later or to read.  The session's replies go to the client, and the checks
 * take them from it as the bindings would.  The expected answers are written by
 * hand from the rules of WebGPU.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/client.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	2000

/* The token of the device of the checks. */
#define TOKEN		7U

/* The most promises a scenario records. */
#define NOTED_MOST	32U

/* One session and client, with the chunks a check holds back. */
struct client_fixture {
	struct null_state null;
	struct webgpu_session session;
	struct webgpu_client client;
	struct webgpu_chunk *held, *held_last;
	uint32_t flushes;
	int hold;
};

/* What the unmaps have told, and the promises and losses taken. */
struct log {
	uint64_t noted[NOTED_MOST];
	uint32_t settled[NOTED_MOST];
	size_t noted_count;
	uint32_t lost;
	uint32_t aborts;
	uint32_t detaches;
	uint64_t aborted;
	uint64_t detached_offset;
	uint64_t detached_size;
	void *detached_address;
};

/* The fixture and the log of the checks; they are large, so they do not sit on the stack. */
static struct client_fixture fixture;
static struct log told;

static void fixture_open(void);
static void fixture_close(void);
static void fixture_flush(void *context, struct webgpu_chunk *chunks, int failed);
static void fixture_run(struct webgpu_chunk *chunks);
static void fixture_run_held(void);
static void fixture_orphans(void);
static void log_abort(void *context, uint64_t promise);
static void log_detach(void *context, struct webgpu_client_buffer *buffer, uint64_t offset, uint64_t size, void *address);
static void log_note(uint64_t number);
static void log_settle(uint64_t number);
static void drain(void);
static int take_is(enum webgpu_reply_kind kind, enum webgpu_error error, uint64_t token);
static int take_none(void);
static struct webgpu_device *open_device(uint64_t token);
static struct webgpu_buffer *make_handle(void);
static int create(struct webgpu_client_buffer *buffer, struct webgpu_device *device, uint64_t size, uint32_t usage, int mapped);
static void release_device(struct webgpu_device *device);
static void pend(void);
static void complete(uint64_t serial);
static void write_buffer(struct webgpu_device *device, struct webgpu_client_buffer *buffer, const void *bytes, uint64_t size);
static uint64_t ask(enum webgpu_reply_kind kind, enum webgpu_op op, struct webgpu_device *device);
static int range_is(struct webgpu_client_buffer *buffer, uint64_t offset, uint64_t size, int has_size, int expected, void **address);
static uint64_t read_back(struct webgpu_client_buffer *buffer, uint64_t offset, uint64_t size, unsigned char *bytes);
static void check_flow(void);
static void check_stream(void);
static void check_marked(uint32_t count);
static void check_ranges(void);
static void check_mapped_part(void);
static void check_creation(void);
static void check_map_states(void);
static void check_destroy(void);
static void check_answers(void);
static void check_broken(void);
static void check_failures(void);
static void run_client_scenario(struct webgpu_device *device);
static void check_request_failures(void);

/* The callbacks of the unmaps of the checks. */
static const struct webgpu_client_unmapping unmapping = {
	log_abort,
	log_detach,
	NULL
};

/*
 * Runs the checks of the page's side.
 */
void
test_client_cases(
	void)
{
	/* Each part in turn. */
	check_flow();
	check_stream();
	check_ranges();
	check_mapped_part();
	check_creation();
	check_map_states();
	check_destroy();
	check_answers();
	check_broken();
	check_failures();
	check_request_failures();
}

/* Prepares a session and a client that answer each other, and an empty log. */
static void
fixture_open(
	void)
{
	memset(&fixture, 0, sizeof(fixture));
	memset(&told, 0, sizeof(told));
	null_init(&fixture.null);
	webgpu_session_init(&fixture.session, &null_backend, &fixture.null, webgpu_client_receive, &fixture.client);
	fixture.session.features = WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_COMPRESSION_BC;
	fixture.session.limits.max_bind_groups = 8;
	webgpu_client_init(&fixture.client, fixture_flush, &fixture);
}

/* Runs what is left, releases what is orphaned and ends both sides. */
static void
fixture_close(
	void)
{
	fixture.hold = 0;
	webgpu_client_flush(&fixture.client);
	fixture_run_held();
	fixture_orphans();
	webgpu_client_finish(&fixture.client);
	webgpu_session_release(&fixture.session);
}

/* The flush function: runs the chunks, or holds them; a failed client loses the session. */
static void
fixture_flush(
	void *context,
	struct webgpu_chunk *chunks,
	int failed)
{
	UNUSED_PARAMETER(context);

	fixture.flushes++;
	if (fixture.hold != 0 && failed == 0) {
		if (fixture.held == NULL) {
			fixture.held = chunks;
		} else {
			fixture.held_last->next = chunks;
		}

		while (chunks->next != NULL)
			chunks = chunks->next;
		fixture.held_last = chunks;
		return;
	}

	fixture_run_held();
	fixture_run(chunks);
	if (failed != 0)
		webgpu_session_lose(&fixture.session, "the client failed");
	if (fixture.session.broken != 0)
		webgpu_client_break(&fixture.client);
	fixture_orphans();
}

/* Runs a list of chunks in order. */
static void
fixture_run(
	struct webgpu_chunk *chunks)
{
	struct webgpu_chunk *next;

	for (; chunks != NULL; chunks = next) {
		next = chunks->next;
		webgpu_dispatch(&fixture.session, chunks);
	}
}

/* Runs the chunks held back. */
static void
fixture_run_held(
	void)
{
	struct webgpu_chunk *chunks;

	chunks = fixture.held;
	fixture.held = NULL;
	fixture.held_last = NULL;
	fixture_run(chunks);
}

/* Releases the handles whose release could not be sent. */
static void
fixture_orphans(
	void)
{
	struct webgpu_object *orphan;
	struct webgpu_object *next;

	for (orphan = webgpu_client_orphans(&fixture.client); orphan != NULL; orphan = next) {
		next = orphan->orphan_next;
		webgpu_object_release(orphan);
	}
}

/* Notes a cancelled map. */
static void
log_abort(
	void *context,
	uint64_t promise)
{
	UNUSED_PARAMETER(context);

	told.aborts++;
	told.aborted = promise;
	log_settle(promise);
}

/* Notes a range to detach. */
static void
log_detach(
	void *context,
	struct webgpu_client_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	void *address)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(buffer);

	told.detaches++;
	told.detached_offset = offset;
	told.detached_size = size;
	told.detached_address = address;
}

/* Records a promise the scenario waits for. */
static void
log_note(
	uint64_t number)
{
	if (number == 0 || told.noted_count == NOTED_MOST)
		return;

	told.noted[told.noted_count] = number;
	told.noted_count++;
}

/* Counts one settlement of a recorded promise. */
static void
log_settle(
	uint64_t number)
{
	size_t index;

	for (index = 0; index < told.noted_count; index++) {
		if (told.noted[index] == number)
			told.settled[index]++;
	}
}

/* Takes every event there is, counting the losses and the settlements. */
static void
drain(
	void)
{
	struct webgpu_event event;
	int given;

	for (;;) {
		given = webgpu_client_take(&fixture.client, &event);
		if (given == 0)
			return;

		if (event.kind == WEBGPU_REPLY_LOST) {
			told.lost++;
		} else if (event.kind != WEBGPU_REPLY_ERROR) {
			log_settle(event.token);
		}

		free(event.text);
		free(event.data);
	}
}

/* Takes one event and tells whether it is of a kind, an error and a token. */
static int
take_is(
	enum webgpu_reply_kind kind,
	enum webgpu_error error,
	uint64_t token)
{
	struct webgpu_event event;
	int given;

	given = webgpu_client_take(&fixture.client, &event);
	if (given == 0)
		return 0;

	free(event.text);
	free(event.data);
	if (event.kind != kind || event.error != error || event.token != token)
		return 0;

	return 1;
}

/* Tells whether there is no event. */
static int
take_none(
	void)
{
	struct webgpu_event event;
	int given;

	given = webgpu_client_take(&fixture.client, &event);
	if (given == 0)
		return 1;

	printf("an unexpected event of kind %d, token %llu\n", (int)event.kind, (unsigned long long)event.token);
	free(event.text);
	free(event.data);
	return 0;
}

/* Makes a handle, asks for a device of a token and takes its DEVICE event; NULL without memory. */
static struct webgpu_device *
open_device(
	uint64_t token)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_object *object;
	uint64_t promise;
	int error;

	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (object == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	promise = 0;
	error = webgpu_client_request_device(&fixture.client, (struct webgpu_device *)object, token, &descriptor, &promise);
	test_check("a device is asked for", error == 0);
	test_check("the device opens", take_is(WEBGPU_REPLY_DEVICE, WEBGPU_ERROR_NONE, promise));
	return (struct webgpu_device *)object;
}

/* Makes the handle of a buffer; NULL without memory. */
static struct webgpu_buffer *
make_handle(
	void)
{
	struct webgpu_object *object;

	object = webgpu_object_make(WEBGPU_KIND_BUFFER);
	return (struct webgpu_buffer *)object;
}

/* createBuffer of a new handle for the device of TOKEN; the handle is released when it fails. */
static int
create(
	struct webgpu_client_buffer *buffer,
	struct webgpu_device *device,
	uint64_t size,
	uint32_t usage,
	int mapped)
{
	struct webgpu_buffer_descriptor descriptor;
	struct webgpu_buffer *handle;
	int error;

	handle = make_handle();
	if (handle == NULL) {
		memset(buffer, 0, sizeof(*buffer));
		return ENOMEM;
	}

	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = size;
	descriptor.usage = usage;
	descriptor.mapped = 0;
	if (mapped != 0)
		descriptor.mapped = 1;
	error = webgpu_client_buffer_create(&fixture.client, buffer, handle, device, TOKEN, &descriptor);
	if (error != 0) {
		webgpu_client_release_object(&fixture.client, (struct webgpu_object *)handle);
		buffer->handle = NULL;
	}

	return error;
}

/* Releases the page's hold of a device handle. */
static void
release_device(
	struct webgpu_device *device)
{
	webgpu_client_release_object(&fixture.client, (struct webgpu_object *)device);
}

/* Puts work in flight. */
static void
pend(
	void)
{
	null_backend.submit(&fixture.null, NULL, 0);
}

/* Says that the work up to a serial is over. */
static void
complete(
	uint64_t serial)
{
	null_complete(&fixture.null, serial);
	webgpu_session_complete(&fixture.session, serial);
}

/* writeBuffer at offset 0, with a copy of the bytes that the command takes over. */
static void
write_buffer(
	struct webgpu_device *device,
	struct webgpu_client_buffer *buffer,
	const void *bytes,
	uint64_t size)
{
	struct webgpu_command_write_buffer command;
	void *copy;

	copy = malloc((size_t)size);
	if (copy == NULL)
		return;

	memcpy(copy, bytes, (size_t)size);
	memset(&command, 0, sizeof(command));
	command.device = device;
	command.buffer = buffer->handle;
	command.data.bytes = copy;
	command.data.size = size;
	webgpu_client_put(&fixture.client, WEBGPU_OP_WRITE_BUFFER, &command, sizeof(command), NULL, 0);
}

/* Makes a promise of a kind and queues the command that answers it. */
static uint64_t
ask(
	enum webgpu_reply_kind kind,
	enum webgpu_op op,
	struct webgpu_device *device)
{
	struct webgpu_command_promise command;
	struct webgpu_command_adapter adapter;
	uint64_t number;

	number = webgpu_client_promise(&fixture.client, kind);
	if (number == 0)
		return 0;

	if (op == WEBGPU_OP_ADAPTER) {
		memset(&adapter, 0, sizeof(adapter));
		adapter.promise = number;
		webgpu_client_put(&fixture.client, op, &adapter, sizeof(adapter), NULL, 0);
		return number;
	}

	memset(&command, 0, sizeof(command));
	command.device = device;
	command.promise = number;
	webgpu_client_put(&fixture.client, op, &command, sizeof(command), NULL, 0);
	return number;
}

/* Tells whether getMappedRange answers with the errno expected. */
static int
range_is(
	struct webgpu_client_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	int has_size,
	int expected,
	void **address)
{
	void *place;
	uint64_t length;
	int error;

	place = NULL;
	length = 0;
	error = webgpu_client_buffer_range(&fixture.client, buffer, offset, size, has_size, &place, &length);
	if (address != NULL)
		*address = place;

	if (error != expected) {
		printf("range %llu+%llu: %d\n", (unsigned long long)offset, (unsigned long long)size, error);
		return 0;
	}

	return 1;
}

/* mapAsync for reading, the contents copied out, and unmap; the number of bytes read. */
static uint64_t
read_back(
	struct webgpu_client_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	unsigned char *bytes)
{
	uint64_t promise;
	uint64_t length;
	void *address;
	int error;

	error = webgpu_client_buffer_map(&fixture.client, buffer, WEBGPU_MAP_READ, offset, size, 1, &promise);
	if (error != 0)
		return 0;

	if (take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, promise) == 0)
		return 0;

	error = webgpu_client_buffer_range(&fixture.client, buffer, offset, size, 1, &address, &length);
	if (error != 0)
		return 0;

	memcpy(bytes, address, (size_t)length);
	webgpu_client_buffer_unmap(&fixture.client, buffer, &unmapping);
	return length;
}

/* The adapter, a device and three buffers: what is written is what is read back. */
static void
check_flow(
	void)
{
	static struct webgpu_client_buffer reader, writer, fresh;
	struct webgpu_device_descriptor descriptor;
	struct webgpu_limit_request request;
	struct webgpu_capabilities *capabilities;
	struct webgpu_object *object;
	struct webgpu_device *device;
	struct webgpu_event event;
	unsigned char bytes[16];
	unsigned char got[16];
	char text[] = "maxBindGroups";
	char label[] = "main";
	uint64_t promise;
	uint64_t length;
	void *address;
	uint32_t index;
	int error;
	int given;

	fixture_open();
	promise = ask(WEBGPU_REPLY_ADAPTER, WEBGPU_OP_ADAPTER, NULL);
	given = webgpu_client_take(&fixture.client, &event);
	test_check("requestAdapter is answered at once", given == 1 && event.kind == WEBGPU_REPLY_ADAPTER && event.token == promise);
	capabilities = event.data;
	test_check("the adapter tells its features", capabilities != NULL && capabilities->features == (WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_COMPRESSION_BC));
	free(event.data);

	/* The names and the label are copied into the command; what the page does to them afterwards does not matter. */
	fixture.hold = 1;
	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	device = (struct webgpu_device *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	request.name = 0;
	request.length = 13;
	request.value = 8;
	descriptor.limits = &request;
	descriptor.limit_count = 1;
	descriptor.text = text;
	descriptor.label = label;
	error = webgpu_client_request_device(&fixture.client, device, TOKEN, &descriptor, &promise);
	test_check("requestDevice is queued and flushed", error == 0 && fixture.held != NULL);
	memset(text, 'x', sizeof(text) - 1U);
	memset(label, 'y', sizeof(label) - 1U);
	request.value = 1;
	fixture.hold = 0;
	fixture_run_held();
	given = webgpu_client_take(&fixture.client, &event);
	test_check("the device opens", given == 1 && event.kind == WEBGPU_REPLY_DEVICE && event.error == WEBGPU_ERROR_NONE && event.token == promise);
	capabilities = event.data;
	test_check("the device has the limit it asked for", capabilities != NULL && capabilities->limits.max_bind_groups == 8);
	free(event.data);
	test_check("the device keeps the label of the page", device->object.label != NULL && strcmp(device->object.label, "main") == 0);

	/* writeBuffer, mapAsync, getMappedRange and unmap. */
	for (index = 0; index < 16; index++)
		bytes[index] = (unsigned char)(index + 1U);
	error = create(&reader, device, 16, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	test_check("createBuffer", error == 0 && webgpu_client_buffer_state(&reader) == WEBGPU_CLIENT_UNMAPPED);
	write_buffer(device, &reader, bytes, 16);
	error = webgpu_client_buffer_map(&fixture.client, &reader, WEBGPU_MAP_READ, 0, 0, 0, &promise);
	test_check("mapAsync is queued", error == 0 && webgpu_client_buffer_state(&reader) == WEBGPU_CLIENT_PENDING);
	test_check("the map is answered", take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, promise) && webgpu_client_buffer_state(&reader) == WEBGPU_CLIENT_MAPPED);
	error = webgpu_client_buffer_range(&fixture.client, &reader, 0, 0, 0, &address, &length);
	test_check("getMappedRange of the whole", error == 0 && length == 16);
	test_check("the written bytes are read", memcmp(address, bytes, 16) == 0);
	((unsigned char *)address)[0] = 99;
	webgpu_client_buffer_unmap(&fixture.client, &reader, &unmapping);
	test_check("unmap detaches the range", told.detaches == 1 && told.detached_offset == 0 && told.detached_size == 16 && told.detached_address == address);
	test_check("the buffer is unmapped", webgpu_client_buffer_state(&reader) == WEBGPU_CLIENT_UNMAPPED);
	length = read_back(&reader, 0, 16, got);
	test_check("changes to a read mapping are thrown away", length == 16 && memcmp(got, bytes, 16) == 0);

	/* A mapping for writing is kept. */
	error = create(&writer, device, 16, WEBGPU_BUFFER_MAP_WRITE | WEBGPU_BUFFER_COPY_SRC, 0);
	test_check("a buffer to map for writing", error == 0);
	error = webgpu_client_buffer_map(&fixture.client, &writer, WEBGPU_MAP_WRITE, 8, 8, 1, &promise);
	test_check("mapAsync for writing", error == 0 && take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, promise));
	test_check("the range of the map", range_is(&writer, 8, 8, 1, 0, &address));
	memcpy(address, "written!", 8);
	webgpu_client_buffer_unmap(&fixture.client, &writer, &unmapping);
	error = webgpu_client_buffer_map(&fixture.client, &writer, WEBGPU_MAP_WRITE, 8, 8, 1, &promise);
	test_check("a second map for writing", error == 0 && take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, promise));
	test_check("its range", range_is(&writer, 8, 8, 1, 0, &address) && memcmp(address, "written!", 8) == 0);
	webgpu_client_buffer_unmap(&fixture.client, &writer, &unmapping);

	/* A mappedAtCreation buffer is written without any map. */
	error = create(&fresh, device, 8, WEBGPU_BUFFER_COPY_SRC, 1);
	test_check("mappedAtCreation begins mapped", error == 0 && webgpu_client_buffer_state(&fresh) == WEBGPU_CLIENT_MAPPED);
	test_check("its range", range_is(&fresh, 0, 8, 1, 0, &address) && memcmp(address, "\0\0\0\0\0\0\0\0", 8) == 0);
	memcpy(address, "abcdefgh", 8);
	webgpu_client_buffer_unmap(&fixture.client, &fresh, &unmapping);
	webgpu_client_flush(&fixture.client);
	error = null_backend.read(&fixture.null, fresh.handle, 0, 8, got);
	test_check("its bytes reach the buffer", error == 0 && memcmp(got, "abcdefgh", 8) == 0);
	test_check("nothing else is told", take_none());

	webgpu_client_buffer_release(&fixture.client, &reader);
	webgpu_client_buffer_release(&fixture.client, &writer);
	webgpu_client_buffer_release(&fixture.client, &fresh);
	release_device(device);
	fixture_close();
}

/* The records of the stream: the boundaries of a chunk, many records, big tails and owned blocks. */
static void
check_stream(
	void)
{
	static const size_t tails[5] = {65504, 65505, 100, 65368, 1};
	struct webgpu_command_label label;
	struct webgpu_command_write_buffer write;
	struct webgpu_tail tail;
	struct webgpu_chunk *chunk;
	struct webgpu_chunk *next;
	char *bytes;
	size_t index;

	/* With a command of 16 bytes and a head of 16, a tail of 65504 fills a chunk exactly and one byte more needs a larger one. */
	fixture_open();
	fixture.hold = 1;
	bytes = malloc(65536);
	memset(bytes, 'a', 65536);
	memset(&label, 0, sizeof(label));
	tail.bytes = bytes;
	tail.place = (uint32_t)offsetof(struct webgpu_command_label, label);
	for (index = 0; index < 5; index++) {
		tail.size = tails[index];
		webgpu_client_put(&fixture.client, WEBGPU_OP_LABEL, &label, sizeof(label), &tail, 1);
	}

	test_check("four chunks are handed on without being asked for", fixture.flushes == 1 && fixture.held != NULL);
	chunk = fixture.held;
	test_check("a record can fill a chunk exactly", chunk != NULL && chunk->size == 65536 && chunk->used == 65536);
	chunk = chunk->next;
	test_check("a larger record has a chunk of its own", chunk != NULL && chunk->size == 65544 && chunk->used == 65544);
	chunk = chunk->next;
	test_check("a record that fits what is left goes there", chunk != NULL && chunk->size == 65536 && chunk->used == 65536);
	chunk = chunk->next;
	test_check("the next one starts a chunk", chunk != NULL && chunk->used == 40 && chunk->next == NULL);
	for (chunk = fixture.held; chunk != NULL; chunk = next) {
		next = chunk->next;
		webgpu_chunk_discard(chunk);
	}

	fixture.held = NULL;
	free(bytes);

	/* A block a command owns counts into its chunk, and goes with it. */
	memset(&write, 0, sizeof(write));
	write.data.bytes = malloc(4096);
	write.data.size = 4096;
	webgpu_client_put(&fixture.client, WEBGPU_OP_WRITE_BUFFER, &write, sizeof(write), NULL, 0);
	test_check("a block counts into its chunk", fixture.client.stream.first != NULL && fixture.client.stream.first->weight == 65536U + 4096U);
	webgpu_client_flush(&fixture.client);
	chunk = fixture.held;
	fixture.held = NULL;
	webgpu_chunk_discard(chunk);
	fixture_close();

	check_marked(100000);
}

/* Puts count records, some with a tail of 1 MiB, and reads them back from the chunks. */
static void
check_marked(
	uint32_t count)
{
	struct webgpu_command_label label;
	struct webgpu_command_label *found;
	struct webgpu_record *record;
	struct webgpu_tail tail;
	struct webgpu_chunk *chunk;
	struct webgpu_chunk *next;
	char small[16];
	char *big;
	const char *expected;
	uint32_t index;
	uint32_t seen;
	uint32_t wrong;
	size_t at;

	fixture_open();
	fixture.hold = 1;
	big = malloc(1048576);
	for (index = 0; index < 1048575; index++)
		big[index] = (char)('A' + index % 23U);
	big[1048575] = '\0';

	/* Every 10000th record has the big tail; the others a short text, none or an empty one. */
	for (index = 0; index < count; index++) {
		memset(&label, 0, sizeof(label));
		label.object = (struct webgpu_object *)(uintptr_t)(index + 1U);
		tail.place = (uint32_t)offsetof(struct webgpu_command_label, label);
		snprintf(small, sizeof(small), "%u", index);
		tail.bytes = small;
		tail.size = strlen(small) + 1U;
		if (index % 10000U == 5000U) {
			tail.bytes = big;
			tail.size = 1048576;
		} else if (index % 1000U == 1U) {
			tail.bytes = NULL;
			tail.size = 0;
		} else if (index % 1000U == 2U) {
			tail.bytes = "";
			tail.size = 1;
		}

		webgpu_client_put(&fixture.client, WEBGPU_OP_LABEL, &label, sizeof(label), &tail, 1);
	}

	webgpu_client_flush(&fixture.client);
	seen = 0;
	wrong = 0;
	for (chunk = fixture.held; chunk != NULL; chunk = next) {
		next = chunk->next;
		for (at = 0; at < chunk->used; at += (size_t)record->total) {
			record = webgpu_chunk_record(chunk, at);
			found = (struct webgpu_command_label *)(record + 1);
			if (record->op != WEBGPU_OP_LABEL || found->object != (struct webgpu_object *)(uintptr_t)(seen + 1U))
				wrong++;

			snprintf(small, sizeof(small), "%u", seen);
			expected = small;
			if (seen % 10000U == 5000U)
				expected = big;
			else if (seen % 1000U == 2U)
				expected = "";

			if (seen % 1000U == 1U) {
				if (found->label != NULL)
					wrong++;
			} else if (found->label == NULL || strcmp(found->label, expected) != 0) {
				wrong++;
			}

			seen++;
		}

		webgpu_chunk_discard(chunk);
	}

	fixture.held = NULL;
	test_check("every record comes back", seen == count);
	test_check("the records come back in order with their tails", wrong == 0);
	free(big);
	fixture_close();
}

/* getMappedRange: ranges given out may not overlap, and an empty one inside another overlaps it. */
static void
check_ranges(
	void)
{
	static const struct {
		uint64_t offset, size;
		int expected;
	} cases[] = {
		{0, 8, 0}, {0, 8, EINVAL}, {8, 8, 0}, {16, 16, 0}, {24, 4, EINVAL}, {16, 0, 0}, {24, 0, EINVAL},
		{32, 0, 0}, {32, 0, 0}, {32, 8, 0}, {40, 0, 0}, {56, 8, 0}, {48, 16, EINVAL}, {64, 0, 0},
		{68, 0, EINVAL}, {4, 4, EINVAL}, {48, 2, EINVAL}, {48, 6, EINVAL}, {48, 4, 0}, {40, 8, 0}
	};
	static struct webgpu_client_buffer first, second;
	struct webgpu_device *device;
	char *base;
	void *address;
	size_t index;
	int error;

	fixture_open();
	device = open_device(TOKEN);
	error = create(&first, device, 64, WEBGPU_BUFFER_MAP_WRITE | WEBGPU_BUFFER_COPY_SRC, 1);
	test_check("a mapped buffer", error == 0);
	base = NULL;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		test_check("a range", range_is(&first, cases[index].offset, cases[index].size, 1, cases[index].expected, &address));
		if (index == 0)
			base = address;
		if (cases[index].expected == 0)
			test_check("the range is at its offset", address == base + cases[index].offset);
	}

	test_check("the rest of the buffer overlaps", range_is(&first, 8, 0, 0, EINVAL, NULL));
	test_check("the rest at the end is empty", range_is(&first, 64, 0, 0, 0, NULL));
	webgpu_client_buffer_unmap(&fixture.client, &first, &unmapping);
	test_check("every range given out is detached", told.detaches == 13);
	test_check("there is no range of an unmapped buffer", range_is(&first, 0, 8, 1, EINVAL, NULL));

	/* A range that contains an empty one overlaps it; touching it does not. */
	error = create(&second, device, 16, WEBGPU_BUFFER_MAP_WRITE | WEBGPU_BUFFER_COPY_SRC, 1);
	test_check("another mapped buffer", error == 0);
	test_check("an empty range", range_is(&second, 8, 0, 1, 0, NULL));
	test_check("a range around it", range_is(&second, 0, 16, 1, EINVAL, NULL));
	test_check("a range up to it", range_is(&second, 0, 8, 1, 0, NULL));
	test_check("a range from it", range_is(&second, 8, 8, 1, 0, NULL));
	webgpu_client_buffer_unmap(&fixture.client, &second, &unmapping);

	webgpu_client_buffer_release(&fixture.client, &first);
	webgpu_client_buffer_release(&fixture.client, &second);
	release_device(device);
	fixture_close();
}

/* The ranges of a map of part of a buffer stay inside the part. */
static void
check_mapped_part(
	void)
{
	static struct webgpu_client_buffer part;
	struct webgpu_device *device;
	uint64_t promise;
	int error;

	fixture_open();
	device = open_device(TOKEN);
	error = create(&part, device, 64, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	test_check("a buffer to map in part", error == 0);
	error = webgpu_client_buffer_map(&fixture.client, &part, WEBGPU_MAP_READ, 8, 16, 1, &promise);
	test_check("map of 8 to 24", error == 0 && take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, promise));
	test_check("before the map", range_is(&part, 0, 8, 1, EINVAL, NULL));
	test_check("past the map", range_is(&part, 16, 16, 1, EINVAL, NULL));
	test_check("the rest of the buffer is past the map", range_is(&part, 8, 0, 0, EINVAL, NULL));
	test_check("empty at the end of the map", range_is(&part, 24, 0, 1, 0, NULL));
	test_check("the whole map", range_is(&part, 8, 16, 1, 0, NULL));
	webgpu_client_buffer_release(&fixture.client, &part);
	release_device(device);
	fixture_close();
}

/* mappedAtCreation: what the page's side refuses, and a buffer the device refuses. */
static void
check_creation(
	void)
{
	static struct webgpu_client_buffer odd, huge, most, poor, refused;
	struct webgpu_buffer_descriptor descriptor;
	struct webgpu_buffer *handle;
	struct webgpu_device *device;
	void *address;
	int error;

	fixture_open();
	device = open_device(TOKEN);
	error = create(&odd, device, 6, WEBGPU_BUFFER_COPY_SRC, 1);
	test_check("a size that is not a multiple of 4 is a RangeError", error == ERANGE);
	webgpu_client_flush(&fixture.client);
	test_check("and nothing is told of it", take_none());

	/* No mapping is allocated for more than maxBufferSize, 256 MiB. */
	error = create(&huge, device, 268435456U + 4U, WEBGPU_BUFFER_COPY_SRC, 1);
	test_check("a mapping past maxBufferSize is a RangeError", error == ERANGE && huge.data == NULL);
	webgpu_client_flush(&fixture.client);
	test_check("and nothing is told of that one either", take_none());
	error = create(&most, device, 268435456U, WEBGPU_BUFFER_COPY_SRC, 1);
	test_check("a mapping of maxBufferSize is had", error == 0 && most.data != NULL);
	webgpu_client_buffer_release(&fixture.client, &most);

	/* The allocation of the mapping is the client's first after the handle's. */
	handle = make_handle();
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = 16;
	descriptor.usage = WEBGPU_BUFFER_COPY_SRC;
	descriptor.mapped = 1;
	test_allocation_fail(1);
	error = webgpu_client_buffer_create(&fixture.client, &poor, handle, device, TOKEN, &descriptor);
	test_allocation_fail(0);
	test_check("a mapping that cannot be had is a RangeError", error == ERANGE && fixture.client.failed == 0);
	webgpu_client_release_object(&fixture.client, (struct webgpu_object *)handle);

	error = create(&refused, device, 16, 0, 1);
	test_check("a buffer the device refuses", error == 0 && webgpu_client_buffer_state(&refused) == WEBGPU_CLIENT_MAPPED);
	test_check("its mapping can be written", range_is(&refused, 0, 16, 1, 0, &address));
	memset(address, 1, 16);
	webgpu_client_buffer_unmap(&fixture.client, &refused, &unmapping);
	webgpu_client_flush(&fixture.client);
	test_check("the device has one error", take_is(WEBGPU_REPLY_ERROR, WEBGPU_ERROR_VALIDATION, TOKEN) && take_none());
	webgpu_client_buffer_release(&fixture.client, &refused);
	release_device(device);
	fixture_close();
}

/* mapAsync twice, unmap and destroy of a pending or made map, and a buffer released while it waits. */
static void
check_map_states(
	void)
{
	static struct webgpu_client_buffer buffer;
	struct webgpu_device *device;
	uint64_t first;
	uint64_t second;
	int error;

	fixture_open();
	device = open_device(TOKEN);
	error = create(&buffer, device, 16, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	test_check("a buffer to map", error == 0);

	/* A map of a mapped buffer is refused at once, and the device has an error. */
	error = webgpu_client_buffer_map(&fixture.client, &buffer, WEBGPU_MAP_READ, 0, 16, 1, &first);
	test_check("a map", error == 0 && take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, first));
	error = webgpu_client_buffer_map(&fixture.client, &buffer, WEBGPU_MAP_READ, 0, 16, 1, &second);
	test_check("a map of a mapped buffer is refused", error == EINVAL);
	test_check("the device has the error", take_is(WEBGPU_REPLY_ERROR, WEBGPU_ERROR_VALIDATION, TOKEN) && take_none());
	webgpu_client_buffer_unmap(&fixture.client, &buffer, &unmapping);

	/* The same while a map waits. */
	pend();
	error = webgpu_client_buffer_map(&fixture.client, &buffer, WEBGPU_MAP_READ, 0, 16, 1, &first);
	test_check("a map in flight", error == 0 && webgpu_client_buffer_state(&buffer) == WEBGPU_CLIENT_PENDING);
	test_check("is not answered yet", take_none());
	error = webgpu_client_buffer_map(&fixture.client, &buffer, WEBGPU_MAP_READ, 0, 16, 1, &second);
	test_check("a map of a pending buffer is refused", error == EINVAL && take_is(WEBGPU_REPLY_ERROR, WEBGPU_ERROR_VALIDATION, TOKEN));
	complete(1);
	test_check("the first one is answered", take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, first));
	webgpu_client_buffer_unmap(&fixture.client, &buffer, &unmapping);

	/* unmap while the map waits for the GPU. */
	pend();
	error = webgpu_client_buffer_map(&fixture.client, &buffer, WEBGPU_MAP_READ, 0, 16, 1, &first);
	webgpu_client_buffer_unmap(&fixture.client, &buffer, &unmapping);
	test_check("unmap aborts the pending map", told.aborts == 1 && told.aborted == first && webgpu_client_buffer_state(&buffer) == WEBGPU_CLIENT_UNMAPPED);
	complete(2);
	webgpu_client_flush(&fixture.client);
	test_check("and nothing comes of it", take_none());

	/* unmap while the answer of a map is on its way: the late answer is dropped. */
	error = webgpu_client_buffer_map(&fixture.client, &buffer, WEBGPU_MAP_READ, 0, 16, 1, &first);
	webgpu_client_buffer_unmap(&fixture.client, &buffer, &unmapping);
	webgpu_client_flush(&fixture.client);
	test_check("a late MAPPED is dropped", told.aborts == 2 && take_none() && webgpu_client_buffer_state(&buffer) == WEBGPU_CLIENT_UNMAPPED);
	error = webgpu_client_buffer_map(&fixture.client, &buffer, WEBGPU_MAP_READ, 0, 16, 1, &first);
	test_check("the buffer maps again", error == 0 && take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, first));

	/* destroy while mapped. */
	told.detaches = 0;
	test_check("a range", range_is(&buffer, 0, 8, 1, 0, NULL));
	webgpu_client_buffer_destroy(&fixture.client, &buffer, &unmapping);
	test_check("destroy detaches", told.detaches == 1 && webgpu_client_buffer_state(&buffer) == WEBGPU_CLIENT_UNMAPPED);
	error = webgpu_client_buffer_map(&fixture.client, &buffer, WEBGPU_MAP_READ, 0, 16, 1, &first);
	test_check("a map of a destroyed buffer is rejected", error == 0 && take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, first));
	test_check("with an error of the device", take_is(WEBGPU_REPLY_ERROR, WEBGPU_ERROR_VALIDATION, TOKEN) && take_none());
	webgpu_client_buffer_release(&fixture.client, &buffer);

	/* A buffer the page has let go of while its map waited. */
	error = create(&buffer, device, 16, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	pend();
	error = webgpu_client_buffer_map(&fixture.client, &buffer, WEBGPU_MAP_READ, 0, 16, 1, &first);
	webgpu_client_buffer_release(&fixture.client, &buffer);
	webgpu_client_flush(&fixture.client);
	complete(3);
	test_check("its map is aborted", take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_INTERNAL, first) && take_none());

	release_device(device);
	fixture_close();
}

/* GPUDevice.destroy unmaps every buffer of the device before the device is lost. */
static void
check_destroy(
	void)
{
	static struct webgpu_client_buffer mapped, pending, plain;
	struct webgpu_device *device;
	struct webgpu_event event;
	uint64_t promise;
	int error;
	int given;

	fixture_open();
	device = open_device(TOKEN);
	error = create(&mapped, device, 16, WEBGPU_BUFFER_COPY_SRC, 1);
	test_check("a mapped buffer", error == 0 && range_is(&mapped, 0, 16, 1, 0, NULL));
	error = create(&pending, device, 16, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	pend();
	error = webgpu_client_buffer_map(&fixture.client, &pending, WEBGPU_MAP_READ, 0, 16, 1, &promise);
	error = create(&plain, device, 16, WEBGPU_BUFFER_COPY_DST, 0);
	webgpu_client_device_destroy(&fixture.client, device, TOKEN, &unmapping);
	test_check("destroy unmaps the buffers", told.detaches == 1 && told.aborts == 1 && told.aborted == promise);
	test_check("both are unmapped", webgpu_client_buffer_state(&mapped) == WEBGPU_CLIENT_UNMAPPED && webgpu_client_buffer_state(&pending) == WEBGPU_CLIENT_UNMAPPED);
	webgpu_client_flush(&fixture.client);
	given = webgpu_client_take(&fixture.client, &event);
	test_check("the device is lost as destroyed", given == 1 && event.kind == WEBGPU_REPLY_LOST && event.token == TOKEN && event.state == 1);
	free(event.text);
	complete(1);
	test_check("and nothing else", take_none());
	webgpu_client_buffer_release(&fixture.client, &mapped);
	webgpu_client_buffer_release(&fixture.client, &pending);
	webgpu_client_buffer_release(&fixture.client, &plain);
	release_device(device);
	fixture_close();
}

/* The promises that carry no state: popErrorScope and onSubmittedWorkDone. */
static void
check_answers(
	void)
{
	struct webgpu_command_errors_push push;
	struct webgpu_device *device;
	uint64_t scope;
	uint64_t done;

	fixture_open();
	device = open_device(TOKEN);
	memset(&push, 0, sizeof(push));
	push.device = device;
	push.filter = WEBGPU_ERROR_VALIDATION;
	webgpu_client_put(&fixture.client, WEBGPU_OP_ERRORS_PUSH, &push, sizeof(push), NULL, 0);
	scope = ask(WEBGPU_REPLY_SCOPE, WEBGPU_OP_ERRORS_POP, device);
	test_check("popErrorScope is answered", take_is(WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_NONE, scope));
	pend();
	done = ask(WEBGPU_REPLY_DONE, WEBGPU_OP_QUEUE_DONE, device);
	test_check("onSubmittedWorkDone waits", take_none());
	complete(1);
	test_check("and is answered", take_is(WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, done) && take_none());
	release_device(device);
	fixture_close();
}

/* A broken client settles every promise once, loses the open devices and drops what comes later. */
static void
check_broken(
	void)
{
	static struct webgpu_client_buffer buffer;
	struct webgpu_device_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_device *device;
	uint64_t mapped, done, scope, adapter, pipeline, information, opening;
	int error;

	fixture_open();
	device = open_device(TOKEN);
	error = create(&buffer, device, 16, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	test_check("a buffer to map", error == 0);
	webgpu_client_flush(&fixture.client);

	fixture.hold = 1;
	error = webgpu_client_buffer_map(&fixture.client, &buffer, WEBGPU_MAP_READ, 0, 16, 1, &mapped);
	done = ask(WEBGPU_REPLY_DONE, WEBGPU_OP_QUEUE_DONE, device);
	scope = ask(WEBGPU_REPLY_SCOPE, WEBGPU_OP_ERRORS_POP, device);
	adapter = ask(WEBGPU_REPLY_ADAPTER, WEBGPU_OP_ADAPTER, NULL);
	pipeline = webgpu_client_promise(&fixture.client, WEBGPU_REPLY_PIPELINE);
	information = webgpu_client_promise(&fixture.client, WEBGPU_REPLY_INFORMATION);
	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	memset(&descriptor, 0, sizeof(descriptor));
	error = webgpu_client_request_device(&fixture.client, (struct webgpu_device *)object, TOKEN + 1U, &descriptor, &opening);
	test_check("a second device is asked for", error == 0);
	test_check("nothing has answered", take_none());

	webgpu_client_break(&fixture.client);
	test_check("the open device is lost first", take_is(WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, TOKEN));
	test_check("the map is aborted", take_is(WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_INTERNAL, mapped));
	test_check("the work is done", take_is(WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, done));
	test_check("the scope has no error", take_is(WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_NONE, scope));
	test_check("there is no adapter", take_is(WEBGPU_REPLY_ADAPTER, WEBGPU_ERROR_INTERNAL, adapter));
	test_check("the pipeline resolves", take_is(WEBGPU_REPLY_PIPELINE, WEBGPU_ERROR_NONE, pipeline));
	test_check("the information resolves", take_is(WEBGPU_REPLY_INFORMATION, WEBGPU_ERROR_NONE, information));
	test_check("the device that was not open is refused", take_is(WEBGPU_REPLY_DEVICE, WEBGPU_ERROR_INTERNAL, opening));
	test_check("each once", take_none() && webgpu_client_buffer_state(&buffer) == WEBGPU_CLIENT_UNMAPPED);
	fixture.hold = 0;
	fixture_run_held();
	test_check("what the device answers later is dropped", take_none());

	webgpu_client_buffer_release(&fixture.client, &buffer);
	release_device(device);
	release_device((struct webgpu_device *)object);
	fixture_close();
}

/* Each allocation of a whole run fails in turn: every promise settles once and the device is lost once. */
static void
check_failures(
	void)
{
	struct webgpu_device *device;
	long countdown;
	size_t index;
	int reached;
	int once;

	for (countdown = 1; countdown <= SWEEP_MOST; countdown++) {
		/* The device is opened before anything fails, so that there is one to lose. */
		fixture_open();
		device = open_device(TOKEN);
		test_allocation_fail(countdown);
		run_client_scenario(device);
		reached = !test_allocation_pending();
		test_allocation_fail(0);
		webgpu_client_flush(&fixture.client);
		drain();

		once = 1;
		for (index = 0; index < told.noted_count; index++) {
			if (told.settled[index] != 1)
				once = 0;
		}

		test_check("every promise settles once", once);
		test_check("the device is lost once", told.lost == 1);
		fixture_close();
		if (reached == 0)
			break;
	}

	test_check("the sweep ends", countdown <= SWEEP_MOST);
}

/* Each allocation of a requestDevice fails in turn: its promise settles once, and the device is not lost. */
static void
check_request_failures(
	void)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_object *object;
	uint64_t promise;
	long countdown;
	int reached;
	int error;

	for (countdown = 1; countdown <= SWEEP_MOST; countdown++) {
		fixture_open();
		object = webgpu_object_make(WEBGPU_KIND_DEVICE);
		memset(&descriptor, 0, sizeof(descriptor));
		descriptor.label = "device";
		test_allocation_fail(countdown);
		error = webgpu_client_request_device(&fixture.client, (struct webgpu_device *)object, TOKEN, &descriptor, &promise);
		if (error == 0)
			log_note(promise);

		drain();
		reached = !test_allocation_pending();
		test_allocation_fail(0);
		webgpu_client_flush(&fixture.client);
		drain();
		test_check("the DEVICE promise settles once", error != 0 || told.settled[0] == 1);
		test_check("the device is lost only if the page had it", told.lost <= 1);
		release_device((struct webgpu_device *)object);
		fixture_close();
		if (reached == 0)
			break;
	}

	test_check("the sweep of requestDevice ends", countdown <= SWEEP_MOST);
}

/* The calls of one run on an open device, which it destroys and lets go of at the end. */
static void
run_client_scenario(
	struct webgpu_device *device)
{
	static struct webgpu_client_buffer read, fresh;
	struct webgpu_command_errors_push push;
	uint64_t promise;
	uint64_t number;
	void *address;
	uint64_t length;
	int read_made;
	int fresh_made;
	int error;

	number = ask(WEBGPU_REPLY_ADAPTER, WEBGPU_OP_ADAPTER, NULL);
	log_note(number);
	read_made = create(&read, device, 16, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0) == 0;
	fresh_made = create(&fresh, device, 8, WEBGPU_BUFFER_COPY_SRC, 1) == 0;
	memset(&push, 0, sizeof(push));
	push.device = device;
	push.filter = WEBGPU_ERROR_VALIDATION;
	webgpu_client_put(&fixture.client, WEBGPU_OP_ERRORS_PUSH, &push, sizeof(push), NULL, 0);
	if (read_made != 0)
		write_buffer(device, &read, "0123456789abcdef", 16);
	pend();
	if (read_made != 0) {
		error = webgpu_client_buffer_map(&fixture.client, &read, WEBGPU_MAP_READ, 0, 16, 1, &promise);
		if (error == 0)
			log_note(promise);
	}

	number = ask(WEBGPU_REPLY_DONE, WEBGPU_OP_QUEUE_DONE, device);
	log_note(number);
	number = ask(WEBGPU_REPLY_SCOPE, WEBGPU_OP_ERRORS_POP, device);
	log_note(number);
	if (fresh_made != 0) {
		webgpu_client_buffer_range(&fixture.client, &fresh, 0, 8, 1, &address, &length);
		webgpu_client_buffer_unmap(&fixture.client, &fresh, &unmapping);
	}

	drain();
	complete(1);
	webgpu_client_flush(&fixture.client);
	drain();
	webgpu_client_device_destroy(&fixture.client, device, TOKEN, &unmapping);
	webgpu_client_flush(&fixture.client);
	drain();

	/* The page lets go of everything; a failed client keeps the handles for the device's thread. */
	if (read_made != 0)
		webgpu_client_buffer_release(&fixture.client, &read);
	if (fresh_made != 0)
		webgpu_client_buffer_release(&fixture.client, &fresh);
	release_device(device);
}
