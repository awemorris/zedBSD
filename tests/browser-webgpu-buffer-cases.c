/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the buffers of WebGPU's device layer: createBuffer, mapAsync,
 * unmap, destroy, writeBuffer, onSubmittedWorkDone and the order in which what
 * waits for the GPU is answered.
 *
 * Work in flight is made by a submit of the null backend, which moves its
 * serial on; it is over when the check says so with webgpu_session_complete.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/sampler.h"
#include "webgpu/texture-object.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	1000

/* The largest buffer of a default device: 256 MiB. */
#define LARGEST		268435456ULL

/* One range a mapAsync or a writeBuffer asks for, and whether the rules allow it. */
struct range_case {
	uint64_t offset;
	uint64_t size;
	int allowed;
};

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture fixture;

static struct webgpu_device *open_device(void);
static struct webgpu_buffer *make_buffer(struct webgpu_device *device, uint64_t size, uint32_t usage, int mapped);
static void release_buffer(struct webgpu_buffer *buffer);
static void release_device(struct webgpu_device *device);
static void pend(void);
static void complete(uint64_t serial);
static int reply_is(size_t index, enum webgpu_reply_kind kind, enum webgpu_error error, uint64_t token);
static int error_only(size_t count);
static int contents_are(struct webgpu_buffer *buffer, uint64_t offset, const void *expected, size_t length);
static int data_is(size_t index, const void *expected, size_t length);
static void check_usages(void);
static void check_sizes(void);
static void check_map_ranges(void);
static void check_map_modes(void);
static void check_write_ranges(void);
static void check_contents(void);
static void check_order(void);
static void check_pending(void);
static void check_lost(void);
static void check_holds(void);
static void check_device_destroy(void);
static void check_failures(void);
static void check_buffer_memory(void);
static void run_buffer_scenario(void);

/*
 * Runs the checks of the buffers.
 */
void
test_buffer_cases(
	void)
{
	/* Each rule in turn. */
	check_usages();
	check_sizes();
	check_map_ranges();
	check_map_modes();
	check_write_ranges();
	check_contents();
	check_order();
	check_pending();
	check_lost();
	check_holds();
	check_device_destroy();
	check_failures();
	check_buffer_memory();
}

/* Prepares a session with one open device and no replies kept. */
static struct webgpu_device *
open_device(
	void)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_device *device;

	test_open(&fixture);

	/* The page's handle. */
	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (object == NULL)
		return NULL;

	/* A core device with the defaults, whose token is 1. */
	device = (struct webgpu_device *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	webgpu_device_open(&fixture.session, device, 1, 1, &descriptor);
	test_forget_replies(&fixture);
	return device;
}

/* Makes a buffer of a device as createBuffer does; NULL without memory. */
static struct webgpu_buffer *
make_buffer(
	struct webgpu_device *device,
	uint64_t size,
	uint32_t usage,
	int mapped)
{
	struct webgpu_buffer_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_buffer *buffer;

	/* The page's handle. */
	object = webgpu_object_make(WEBGPU_KIND_BUFFER);
	if (object == NULL)
		return NULL;

	buffer = (struct webgpu_buffer *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = size;
	descriptor.usage = usage;
	descriptor.mapped = 0;
	if (mapped != 0)
		descriptor.mapped = 1;
	webgpu_buffer_create(device, buffer, &descriptor);
	return buffer;
}

/* Releases the page's hold of a buffer. */
static void
release_buffer(
	struct webgpu_buffer *buffer)
{
	/* The handle is the object at the start of the buffer. */
	webgpu_object_release(&buffer->object);
}

/* Releases the page's hold of a device. */
static void
release_device(
	struct webgpu_device *device)
{
	/* The handle is the object at the start of the device. */
	webgpu_object_release(&device->object);
}

/* Puts work in flight. */
static void
pend(
	void)
{
	/* A submit of nothing moves the serial on by one. */
	null_backend.submit(&fixture.null, NULL, 0);
}

/* Says that the work up to a serial is over. */
static void
complete(
	uint64_t serial)
{
	/* Both the backend and the session hear of it. */
	null_complete(&fixture.null, serial);
	webgpu_session_complete(&fixture.session, serial);
}

/* Tells whether a reply is of a kind, an error and a token. */
static int
reply_is(
	size_t index,
	enum webgpu_reply_kind kind,
	enum webgpu_error error,
	uint64_t token)
{
	const struct webgpu_reply *reply;

	/* There is a reply at the index. */
	if (index >= fixture.reply_count)
		return 0;

	reply = &fixture.replies[index];
	if (reply->kind != kind || reply->error != error)
		return 0;
	if (reply->token != token)
		return 0;

	/* The reply is the one expected. */
	return 1;
}

/* Tells whether there are exactly count validation errors of the device and nothing else. */
static int
error_only(
	size_t count)
{
	size_t index;
	int is;

	if (fixture.reply_count != count)
		return 0;

	/* Each is an uncaptured validation error. */
	for (index = 0; index < count; index++) {
		is = reply_is(index, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_VALIDATION, 1);
		if (is == 0)
			return 0;
	}

	/* They are all as expected. */
	return 1;
}

/* Tells whether the backend holds the expected bytes of a buffer. */
static int
contents_are(
	struct webgpu_buffer *buffer,
	uint64_t offset,
	const void *expected,
	size_t length)
{
	unsigned char bytes[64];
	int error;
	int differs;

	error = null_backend.read(&fixture.null, buffer, offset, length, bytes);
	if (error != 0)
		return 0;

	differs = memcmp(bytes, expected, length);
	if (differs != 0)
		return 0;

	/* The contents are the expected ones. */
	return 1;
}

/* Tells whether a MAPPED reply carries the expected bytes. */
static int
data_is(
	size_t index,
	const void *expected,
	size_t length)
{
	int differs;

	if (index >= fixture.reply_count || fixture.replies[index].size != length)
		return 0;
	if (fixture.replies[index].data == NULL)
		return 0;

	differs = memcmp(fixture.replies[index].data, expected, length);
	if (differs != 0)
		return 0;

	/* The data is the expected one. */
	return 1;
}

/*
 * Checks createBuffer with each of the 1,024 sets of usage flags and a flag past
 * them.  The allowed ones, written apart from the code: any non-empty set
 * without MAP_READ and MAP_WRITE (255 sets of the other 8 flags), MAP_READ alone
 * or with COPY_DST, and MAP_WRITE alone or with COPY_SRC.
 */
static void
check_usages(
	void)
{
	static const uint32_t beyond[] = {0x400U, 0x401U, 0x80000000U, 0xffffffffU};
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	uint32_t usage;
	uint32_t index;
	uint32_t allowed_count;
	int allowed;
	int agrees;
	int all_agree;

	device = open_device();
	if (device == NULL)
		return;

	allowed_count = 0;
	all_agree = 1;
	for (usage = 0; usage < 1024U; usage++) {
		allowed = 0;
		if (usage != 0 && (usage & 0x3U) == 0)
			allowed = 1;
		if (usage == 0x1U || usage == 0x9U)
			allowed = 1;
		if (usage == 0x2U || usage == 0x6U)
			allowed = 1;
		allowed_count += (uint32_t)allowed;

		buffer = make_buffer(device, 4, usage, 0);
		if (buffer == NULL)
			return;

		agrees = 0;
		if (allowed != 0 && buffer->object.invalid == 0 && fixture.reply_count == 0)
			agrees = 1;
		if (allowed == 0 && buffer->object.invalid != 0 && error_only(1) != 0)
			agrees = 1;
		if (agrees == 0)
			all_agree = 0;

		release_buffer(buffer);
		test_forget_replies(&fixture);
	}

	test_check("every set of usage flags is judged as the rules say", all_agree == 1);
	test_check("259 sets are allowed", allowed_count == 259);

	/* A flag the device does not know is refused. */
	for (index = 0; index < sizeof(beyond) / sizeof(beyond[0]); index++) {
		buffer = make_buffer(device, 4, beyond[index], 0);
		if (buffer == NULL)
			return;

		test_check("a flag past the known ones is refused", buffer->object.invalid != 0 && error_only(1) != 0);
		release_buffer(buffer);
		test_forget_replies(&fixture);
	}

	release_device(device);
	test_close(&fixture);
}

/* Checks the sizes of createBuffer, and mappedAtCreation. */
static void
check_sizes(
	void)
{
	static const struct range_case cases[] = {
		{0, 0, 1},
		{0, 4, 1},
		{0, LARGEST, 1},
		{0, LARGEST + 1ULL, 0},
		{0, 9007199254740992ULL, 0},
		{0, UINT64_MAX, 0}
	};
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	uint32_t index;
	uint32_t releases;

	device = open_device();
	if (device == NULL)
		return;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		buffer = make_buffer(device, cases[index].size, WEBGPU_BUFFER_COPY_DST, 0);
		if (buffer == NULL)
			return;

		if (cases[index].allowed != 0) {
			test_check("a size up to maxBufferSize is made", buffer->object.invalid == 0 && fixture.reply_count == 0);
		} else {
			test_check("a size past maxBufferSize is refused", buffer->object.invalid != 0 && error_only(1) != 0);
		}

		release_buffer(buffer);
		test_forget_replies(&fixture);
	}

	/* A mappedAtCreation buffer starts mapped, and cannot be submitted until unmapped. */
	buffer = make_buffer(device, 8, WEBGPU_BUFFER_VERTEX, 1);
	if (buffer == NULL)
		return;

	test_check("mappedAtCreation without MAP flags is valid", buffer->object.invalid == 0 && fixture.reply_count == 0);
	test_check("it is mapped", buffer->state == WEBGPU_BUFFER_MAPPED);
	test_check("and not free to use", webgpu_buffer_free_to_use(buffer) == 0);
	webgpu_buffer_unmap(buffer, 0, "abcdefgh", 8);
	test_check("after unmap it is available", buffer->state == WEBGPU_BUFFER_AVAILABLE && webgpu_buffer_free_to_use(buffer) == 1);
	test_check("the written bytes are in it", contents_are(buffer, 0, "abcdefgh", 8) == 1);
	webgpu_buffer_destroy(buffer);
	test_check("a destroyed buffer is not free to use", webgpu_buffer_free_to_use(buffer) == 0 && buffer->state == WEBGPU_BUFFER_DESTROYED);
	releases = fixture.null.releases;
	webgpu_buffer_destroy(buffer);
	test_check("destroy twice is fine", fixture.null.releases == releases + 1U && fixture.reply_count == 0);
	release_buffer(buffer);
	test_check("the backend keeps nothing", fixture.null.alive == 0);

	/* A mappedAtCreation size not a multiple of 4 is refused, but the buffer is still mapped. */
	buffer = make_buffer(device, 6, WEBGPU_BUFFER_VERTEX, 1);
	if (buffer == NULL)
		return;

	test_check("a mappedAtCreation size of 6 is refused", buffer->object.invalid != 0 && error_only(1) != 0);
	test_check("an invalid buffer is mapped too", buffer->state == WEBGPU_BUFFER_MAPPED);
	test_forget_replies(&fixture);
	webgpu_buffer_unmap(buffer, 0, "abcdef", 6);
	webgpu_buffer_destroy(buffer);
	test_check("unmap and destroy of an invalid buffer raise nothing", fixture.reply_count == 0 && fixture.null.alive == 0);
	release_buffer(buffer);

	release_device(device);
	test_close(&fixture);
}

/* Checks the ranges of mapAsync on a buffer of 32 bytes. */
static void
check_map_ranges(
	void)
{
	static const struct range_case cases[] = {
		{0, 0, 1},
		{0, 4, 1},
		{0, 32, 1},
		{8, 24, 1},
		{32, 0, 1},
		{4, 4, 0},
		{0, 2, 0},
		{0, 36, 0},
		{8, 28, 0},
		{40, 0, 0},
		{9007199254740992ULL, 4, 0},
		{8, UINT64_MAX - 3ULL, 0},
		{UINT64_MAX - 7ULL, 8, 0}
	};
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	uint32_t index;

	device = open_device();
	if (device == NULL)
		return;

	buffer = make_buffer(device, 32, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	if (buffer == NULL)
		return;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		webgpu_buffer_map(buffer, WEBGPU_MAP_READ, cases[index].offset, cases[index].size, 10);
		if (cases[index].allowed != 0) {
			test_check("an allowed range is mapped at once", fixture.reply_count == 1 && reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, 10) != 0);
			test_check("the reply has the size of the range", fixture.reply_count == 1 && fixture.replies[0].size == cases[index].size);
			webgpu_buffer_unmap(buffer, cases[index].offset, NULL, cases[index].size);
		} else {
			test_check("a refused range: the promise, then an error", fixture.reply_count == 2 && reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 10) != 0 && reply_is(1, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_VALIDATION, 1) != 0);
			test_check("the buffer stays available", buffer->state == WEBGPU_BUFFER_AVAILABLE);
		}

		test_forget_replies(&fixture);
	}

	release_buffer(buffer);
	release_device(device);
	test_close(&fixture);
}

/* Checks the modes of mapAsync against the usage of the buffer. */
static void
check_map_modes(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *read;
	struct webgpu_buffer *write;
	struct webgpu_buffer *plain;
	struct webgpu_buffer *invalid;
	static const uint32_t refused[] = {0, 3, 4, 5};
	uint32_t index;

	device = open_device();
	if (device == NULL)
		return;

	read = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ, 0);
	write = make_buffer(device, 8, WEBGPU_BUFFER_MAP_WRITE, 0);
	plain = make_buffer(device, 8, WEBGPU_BUFFER_COPY_DST, 0);
	invalid = make_buffer(device, 8, 0, 0);
	if (read == NULL || write == NULL || plain == NULL || invalid == NULL)
		return;

	test_forget_replies(&fixture);

	/* Only READ or WRITE, and each on a buffer made for it. */
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++) {
		webgpu_buffer_map(read, refused[index], 0, 8, 10);
		test_check("a mode that is not one of the two", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 10) != 0);
		test_forget_replies(&fixture);
	}

	webgpu_buffer_map(read, WEBGPU_MAP_WRITE, 0, 8, 11);
	test_check("WRITE on a MAP_READ buffer", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 11) != 0);
	test_forget_replies(&fixture);
	webgpu_buffer_map(write, WEBGPU_MAP_READ, 0, 8, 12);
	test_check("READ on a MAP_WRITE buffer", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 12) != 0);
	test_forget_replies(&fixture);
	webgpu_buffer_map(plain, WEBGPU_MAP_READ, 0, 8, 13);
	test_check("a buffer with no MAP flag", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 13) != 0);
	test_forget_replies(&fixture);
	webgpu_buffer_map(invalid, WEBGPU_MAP_READ, 0, 8, 14);
	test_check("an invalid buffer", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 14) != 0 && reply_is(1, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_VALIDATION, 1) != 0);
	test_forget_replies(&fixture);

	/* A mapped buffer cannot be mapped again, nor a destroyed one. */
	webgpu_buffer_map(write, WEBGPU_MAP_WRITE, 0, 8, 15);
	test_check("a write map succeeds", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, 15) != 0 && write->state == WEBGPU_BUFFER_MAPPED);
	test_check("its contents start as zeros", data_is(0, "\0\0\0\0\0\0\0\0", 8) == 1);
	test_forget_replies(&fixture);
	webgpu_buffer_map(write, WEBGPU_MAP_WRITE, 0, 8, 16);
	test_check("a second map of a mapped buffer", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 16) != 0 && write->state == WEBGPU_BUFFER_MAPPED);
	test_forget_replies(&fixture);
	webgpu_buffer_destroy(write);
	webgpu_buffer_map(write, WEBGPU_MAP_WRITE, 0, 8, 17);
	test_check("a map of a destroyed buffer", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 17) != 0);
	test_forget_replies(&fixture);

	release_buffer(read);
	release_buffer(write);
	release_buffer(plain);
	release_buffer(invalid);
	release_device(device);
	test_close(&fixture);
}

/* Checks the ranges of writeBuffer on a buffer of 32 bytes. */
static void
check_write_ranges(
	void)
{
	static const struct range_case cases[] = {
		{0, 32, 1},
		{28, 4, 1},
		{32, 0, 1},
		{0, 0, 1},
		{36, 0, 0},
		{2, 4, 0},
		{0, 2, 0},
		{32, 4, 0},
		{UINT64_MAX - 3ULL, 8, 0},
		{4, UINT64_MAX - 3ULL, 0}
	};
	static const unsigned char bytes[32] = {1, 2, 3, 4};
	struct webgpu_device_descriptor descriptor;
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer *unwritable;
	uint32_t index;

	device = open_device();
	if (device == NULL)
		return;

	buffer = make_buffer(device, 32, WEBGPU_BUFFER_COPY_DST, 0);
	unwritable = make_buffer(device, 32, WEBGPU_BUFFER_VERTEX, 0);
	if (buffer == NULL || unwritable == NULL)
		return;

	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		webgpu_queue_write_buffer(device, buffer, cases[index].offset, bytes, cases[index].size);
		if (cases[index].allowed != 0) {
			test_check("an allowed write", fixture.reply_count == 0);
		} else {
			test_check("a refused write", error_only(1) != 0);
		}

		test_forget_replies(&fixture);
	}

	/* The write of 4 bytes at 28 landed. */
	test_check("the bytes are written", contents_are(buffer, 28, "\x01\x02\x03\x04", 4) == 1);

	/* COPY_DST, available and of the same device. */
	webgpu_queue_write_buffer(device, unwritable, 0, bytes, 4);
	test_check("a buffer without COPY_DST", error_only(1) != 0);
	test_forget_replies(&fixture);
	webgpu_buffer_destroy(buffer);
	webgpu_queue_write_buffer(device, buffer, 0, bytes, 4);
	test_check("a destroyed buffer", error_only(1) != 0);
	test_forget_replies(&fixture);
	release_buffer(buffer);

	buffer = make_buffer(device, 8, WEBGPU_BUFFER_COPY_DST, 1);
	if (buffer == NULL)
		return;

	webgpu_queue_write_buffer(device, buffer, 0, bytes, 4);
	test_check("a mapped buffer", error_only(1) != 0);
	test_forget_replies(&fixture);
	release_buffer(buffer);

	/* The queue of another device cannot write it. */
	other = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (other != NULL) {
		memset(&descriptor, 0, sizeof(descriptor));
		webgpu_device_open(&fixture.session, other, 2, 2, &descriptor);
		test_forget_replies(&fixture);
		buffer = make_buffer(device, 8, WEBGPU_BUFFER_COPY_DST, 0);
		if (buffer != NULL) {
			webgpu_queue_write_buffer(other, buffer, 0, bytes, 4);
			test_check("a buffer of another device", fixture.reply_count == 1 && reply_is(0, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_VALIDATION, 2) != 0);
			release_buffer(buffer);
		}

		release_device(other);
		test_forget_replies(&fixture);
	}

	release_buffer(unwritable);
	release_device(device);
	test_close(&fixture);
}

/* Checks where the bytes of a mapping go, and where they come from. */
static void
check_contents(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *read;
	struct webgpu_buffer *write;

	device = open_device();
	if (device == NULL)
		return;

	read = make_buffer(device, 16, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	write = make_buffer(device, 16, WEBGPU_BUFFER_MAP_WRITE | WEBGPU_BUFFER_COPY_SRC, 0);
	if (read == NULL || write == NULL)
		return;

	/* A read map gives what was written, and what the page changes in it is thrown away. */
	webgpu_queue_write_buffer(device, read, 8, "12345678", 8);
	webgpu_buffer_map(read, WEBGPU_MAP_READ, 8, 8, 10);
	test_check("a read map gives the written bytes", data_is(0, "12345678", 8) == 1);
	test_forget_replies(&fixture);
	webgpu_buffer_unmap(read, 8, "XXXXXXXX", 8);
	test_check("a read map writes nothing back", contents_are(read, 8, "12345678", 8) == 1);

	/* A write map stores its bytes, from the start of its range. */
	webgpu_buffer_map(write, WEBGPU_MAP_WRITE, 8, 8, 11);
	test_forget_replies(&fixture);
	null_fail(&fixture.null, NULL_WRITE, 1, ENOMEM);
	webgpu_buffer_unmap(write, 8, "abcdefgh", 8);
	test_check("a write map stores rather than writes", fixture.reply_count == 0 && contents_are(write, 8, "abcdefgh", 8) == 1);
	null_fail(&fixture.null, NULL_WRITE, 0, 0);
	test_check("the first bytes are still zero", contents_are(write, 0, "\0\0\0\0\0\0\0\0", 8) == 1);

	/* Bytes outside the mapped range are not written. */
	webgpu_buffer_map(write, WEBGPU_MAP_WRITE, 8, 8, 12);
	test_forget_replies(&fixture);
	webgpu_buffer_unmap(write, 0, "ZZZZ", 4);
	webgpu_buffer_map(write, WEBGPU_MAP_WRITE, 8, 8, 13);
	webgpu_buffer_unmap(write, 8, "ZZZZZZZZZZZZZZZZ", 16);
	test_forget_replies(&fixture);
	test_check("nothing outside the range is written", contents_are(write, 0, "\0\0\0\0\0\0\0\0abcdefgh", 16) == 1);
	release_buffer(read);
	release_buffer(write);

	/* A mappedAtCreation buffer is written, not stored. */
	write = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 1);
	if (write == NULL)
		return;

	null_fail(&fixture.null, NULL_STORE, 1, ENOMEM);
	webgpu_buffer_unmap(write, 0, "mnopqrst", 8);
	null_fail(&fixture.null, NULL_STORE, 0, 0);
	test_check("mappedAtCreation bytes are written", fixture.reply_count == 0 && contents_are(write, 0, "mnopqrst", 8) == 1);
	release_buffer(write);

	release_device(device);
	test_close(&fixture);
}

/* Checks the order in which what waits for the GPU is answered. */
static void
check_order(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer *other;

	device = open_device();
	if (device == NULL)
		return;

	buffer = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ, 0);
	other = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ, 0);
	if (buffer == NULL || other == NULL)
		return;

	/* With nothing in flight both answer at once. */
	webgpu_queue_done(device, 20);
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 21);
	test_check("nothing in flight: done at once", reply_is(0, WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, 20) != 0);
	test_check("and a map at once", reply_is(1, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, 21) != 0);
	webgpu_buffer_unmap(buffer, 0, NULL, 8);
	test_forget_replies(&fixture);

	/* Three waits of three serials, completed one at a time. */
	pend();
	webgpu_queue_done(device, 30);
	pend();
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 31);
	pend();
	webgpu_queue_done(device, 32);
	test_check("nothing is answered while work is in flight", fixture.reply_count == 0);
	complete(1);
	test_check("the first done", fixture.reply_count == 1 && reply_is(0, WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, 30) != 0);
	complete(2);
	test_check("the map before the later done", fixture.reply_count == 2 && reply_is(1, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, 31) != 0);
	complete(3);
	test_check("the last done", fixture.reply_count == 3 && reply_is(2, WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, 32) != 0);
	complete(2);
	test_check("an older serial changes nothing", fixture.reply_count == 3 && fixture.session.completed == 3);
	webgpu_buffer_unmap(buffer, 0, NULL, 8);
	test_forget_replies(&fixture);

	/* Several that become ready together keep the order they were asked. */
	pend();
	webgpu_queue_done(device, 40);
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 41);
	webgpu_buffer_map(other, WEBGPU_MAP_READ, 0, 8, 42);
	webgpu_queue_done(device, 43);
	complete(4);
	test_check("done, map, map, done", fixture.reply_count == 4 && reply_is(0, WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, 40) != 0 && reply_is(1, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, 41) != 0);
	test_check("in the order asked", reply_is(2, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, 42) != 0 && reply_is(3, WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, 43) != 0);

	release_buffer(buffer);
	release_buffer(other);
	release_device(device);
	test_close(&fixture);
}

/* Checks what ends a pending map without an answer. */
static void
check_pending(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;

	device = open_device();
	if (device == NULL)
		return;

	buffer = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ, 0);
	if (buffer == NULL)
		return;

	/* A second map while one is pending is refused. */
	pend();
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 50);
	test_check("a pending map", buffer->state == WEBGPU_BUFFER_PENDING && webgpu_buffer_free_to_use(buffer) == 0);
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 51);
	test_check("the second is refused", fixture.reply_count == 2 && reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 51) != 0);
	test_check("the first is still pending", buffer->state == WEBGPU_BUFFER_PENDING);
	test_forget_replies(&fixture);

	/* unmap drops the pending map. */
	webgpu_buffer_unmap(buffer, 0, NULL, 0);
	test_check("unmap makes it available", buffer->state == WEBGPU_BUFFER_AVAILABLE && fixture.session.waits.count == 0);
	complete(1);
	test_check("and no reply comes", fixture.reply_count == 0);

	/* destroy drops it too. */
	pend();
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 52);
	webgpu_buffer_destroy(buffer);
	complete(2);
	test_check("destroy of a pending map answers nothing", fixture.reply_count == 0 && buffer->state == WEBGPU_BUFFER_DESTROYED);
	test_check("and the backend keeps nothing", fixture.null.alive == 0);
	release_buffer(buffer);

	/* destroy of a mapped buffer. */
	buffer = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ, 0);
	if (buffer == NULL)
		return;

	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 53);
	webgpu_buffer_destroy(buffer);
	webgpu_buffer_unmap(buffer, 0, NULL, 8);
	test_check("a destroyed buffer stays destroyed", buffer->state == WEBGPU_BUFFER_DESTROYED && fixture.null.alive == 0);
	release_buffer(buffer);

	release_device(device);
	test_close(&fixture);
}

/* Checks what the loss of a device does to what waits, and what is asked of a lost device. */
static void
check_lost(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer *late;

	device = open_device();
	if (device == NULL)
		return;

	buffer = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ, 0);
	if (buffer == NULL)
		return;

	/* A destroy of the device: LOST first, then each wait in order, a map rejected. */
	pend();
	webgpu_queue_done(device, 60);
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 61);
	webgpu_queue_done(device, 62);
	webgpu_device_lose(device, 1, "destroyed");
	test_check("the loss answers everything", fixture.reply_count == 4);
	test_check("LOST first", reply_is(0, WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, 1) != 0);
	test_check("done resolves", reply_is(1, WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, 60) != 0);
	test_check("the map is aborted", reply_is(2, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_INTERNAL, 61) != 0);
	test_check("the later done resolves", reply_is(3, WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, 62) != 0);
	test_check("nothing waits, and the buffer is destroyed with its device", fixture.session.waits.count == 0 && buffer->state == WEBGPU_BUFFER_DESTROYED);
	test_forget_replies(&fixture);

	/* A map or a done asked of a lost device is answered at once and raises nothing. */
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 63);
	webgpu_queue_done(device, 64);
	test_check("a map on a lost device aborts", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_INTERNAL, 63) != 0);
	test_check("a done on a lost device resolves", reply_is(1, WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, 64) != 0 && fixture.reply_count == 2);
	test_forget_replies(&fixture);

	/* Nothing is made, written or reported on a lost device. */
	late = make_buffer(device, 8, WEBGPU_BUFFER_COPY_DST, 0);
	if (late != NULL) {
		test_check("a buffer of a lost device is invalid", late->object.invalid != 0);
		webgpu_queue_write_buffer(device, late, 0, "abcd", 4);
		release_buffer(late);
		test_check("and nothing is raised", fixture.reply_count == 0);
	}

	release_buffer(buffer);
	release_device(device);
	test_close(&fixture);
}

/* Checks that a wait keeps its objects, and that the end of a session gives them up. */
static void
check_holds(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	uint32_t releases;

	device = open_device();
	if (device == NULL)
		return;

	buffer = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ, 0);
	if (buffer == NULL)
		return;

	/* The page lets go of the buffer while it is pending: the wait keeps it until it is answered. */
	pend();
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 70);
	releases = fixture.null.releases;
	release_buffer(buffer);
	test_check("the wait holds the buffer", fixture.null.releases == releases);
	complete(1);
	test_check("the map is answered", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_NONE, 70) != 0);
	test_check("and then the buffer goes", fixture.null.releases == releases + 1U && fixture.null.alive == 0);
	test_forget_replies(&fixture);

	/* The page lets go of everything while waits are pending: the end of the session drops them. */
	buffer = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ, 0);
	if (buffer == NULL)
		return;

	pend();
	webgpu_queue_done(device, 71);
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 72);
	release_buffer(buffer);
	release_device(device);
	test_check("the device is held", fixture.session.devices.count == 1);
	test_close(&fixture);
	test_check("the session's end frees the buffer and the device", fixture.null.alive == 0);
}

/*
 * destroy() of a device gives back what its buffers, textures and query sets
 * have on the GPU at once, while the page still holds them, also when the
 * device was lost before; a loss that is not a destroy() keeps them.
 */
static void
check_device_destroy(
	void)
{
	struct webgpu_texture_descriptor texture_descriptor;
	struct webgpu_query_set_descriptor query_descriptor;
	struct webgpu_device *device;
	struct webgpu_buffer *gone;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer *mapped;
	struct webgpu_texture *texture;
	struct webgpu_query_set *query_set;
	struct webgpu_object *object;
	int lost_first;

	/* Destroyed at once, then lost for another reason and destroyed after. */
	for (lost_first = 0; lost_first < 2; lost_first++) {
		device = open_device();
		if (device == NULL)
			return;

		/* One released before the destroy, which is then no longer the device's. */
		gone = make_buffer(device, 8, WEBGPU_BUFFER_COPY_DST, 0);
		buffer = make_buffer(device, 8, WEBGPU_BUFFER_COPY_DST, 0);
		mapped = make_buffer(device, 8, WEBGPU_BUFFER_COPY_SRC, 1);
		object = webgpu_object_make(WEBGPU_KIND_TEXTURE);
		texture = (struct webgpu_texture *)object;
		object = webgpu_object_make(WEBGPU_KIND_QUERY_SET);
		query_set = (struct webgpu_query_set *)object;
		if (gone == NULL || buffer == NULL || mapped == NULL || texture == NULL || query_set == NULL)
			return;

		memset(&texture_descriptor, 0, sizeof(texture_descriptor));
		texture_descriptor.shape.size.width = 4;
		texture_descriptor.shape.size.height = 4;
		texture_descriptor.shape.size.layers = 1;
		texture_descriptor.shape.levels = 1;
		texture_descriptor.shape.samples = 1;
		texture_descriptor.shape.dimension = WEBGPU_DIMENSION_2D;
		texture_descriptor.shape.format = WEBGPU_FORMAT_RGBA8UNORM;
		texture_descriptor.shape.usage = WEBGPU_TEXTURE_COPY_DST;
		webgpu_texture_create(device, texture, &texture_descriptor);
		memset(&query_descriptor, 0, sizeof(query_descriptor));
		query_descriptor.count = 4;
		webgpu_query_set_create(device, query_set, &query_descriptor);
		test_check("five things live on the GPU", fixture.null.alive == 5);
		release_buffer(gone);
		test_check("one released is gone", fixture.null.alive == 4);
		test_forget_replies(&fixture);

		if (lost_first != 0) {
			webgpu_device_lose(device, 0, "lost");
			test_check("a loss keeps what the page holds", fixture.null.alive == 4);
		}

		webgpu_device_lose(device, 1, "destroyed");
		test_check("destroy() of the device gives everything back", fixture.null.alive == 0);
		test_check("the buffers are destroyed", buffer->state == WEBGPU_BUFFER_DESTROYED && mapped->state == WEBGPU_BUFFER_DESTROYED);
		test_check("so are the texture and the query set", texture->object.destroyed != 0 && query_set->object.destroyed != 0);
		webgpu_device_lose(device, 1, "destroyed");
		test_check("a second destroy() does nothing", fixture.null.alive == 0);

		release_buffer(buffer);
		release_buffer(mapped);
		webgpu_object_release(&texture->object);
		webgpu_object_release(&query_set->object);
		release_device(device);
		test_close(&fixture);
	}
}

/* Checks each failure of the backend. */
static void
check_failures(
	void)
{
	static const int errors[] = {ENOMEM, ENOTSUP, EIO};
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	uint32_t index;

	/* make: an error of the device by what failed, or the loss of the session. */
	for (index = 0; index < 3; index++) {
		device = open_device();
		if (device == NULL)
			return;

		null_fail(&fixture.null, NULL_MAKE, 1, errors[index]);
		buffer = make_buffer(device, 8, WEBGPU_BUFFER_COPY_DST, 0);
		if (buffer == NULL)
			return;

		test_check("a buffer not made is invalid", buffer->object.invalid != 0);
		if (errors[index] == ENOMEM)
			test_check("make: out of memory", reply_is(0, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_MEMORY, 1) != 0);
		if (errors[index] == ENOTSUP)
			test_check("make: an internal error", reply_is(0, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_INTERNAL, 1) != 0);
		if (errors[index] == EIO)
			test_check("make: the device is lost", reply_is(0, WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, 1) != 0 && fixture.session.lost == 1);

		release_buffer(buffer);
		release_device(device);
		test_close(&fixture);
	}

	/* read: the map is refused, with the buffer available again, or aborted when the session goes. */
	for (index = 0; index < 3; index++) {
		device = open_device();
		if (device == NULL)
			return;

		buffer = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ, 0);
		if (buffer == NULL)
			return;

		pend();
		webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 80);
		null_fail(&fixture.null, NULL_READ, 1, errors[index]);
		complete(1);
		test_check("a map not read leaves the buffer available", buffer->state == WEBGPU_BUFFER_AVAILABLE);
		if (errors[index] == ENOMEM) {
			test_check("read: an OperationError", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 80) != 0);
			test_check("read: out of memory", reply_is(1, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_MEMORY, 1) != 0 && fixture.reply_count == 2);
		}

		if (errors[index] == ENOTSUP)
			test_check("read: an internal error", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_VALIDATION, 80) != 0 && reply_is(1, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_INTERNAL, 1) != 0);
		if (errors[index] == EIO)
			test_check("read: an AbortError, then LOST", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_INTERNAL, 80) != 0 && reply_is(1, WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, 1) != 0 && fixture.reply_count == 2);

		release_buffer(buffer);
		release_device(device);
		test_close(&fixture);
	}

	/* A read that loses the session: the map settles before the done asked after it. */
	device = open_device();
	if (device == NULL)
		return;

	buffer = make_buffer(device, 8, WEBGPU_BUFFER_MAP_READ, 0);
	if (buffer == NULL)
		return;

	pend();
	webgpu_buffer_map(buffer, WEBGPU_MAP_READ, 0, 8, 82);
	pend();
	webgpu_queue_done(device, 83);
	null_fail(&fixture.null, NULL_READ, 1, EIO);
	complete(1);
	test_check("the map, then LOST, then the done", reply_is(0, WEBGPU_REPLY_MAPPED, WEBGPU_ERROR_INTERNAL, 82) != 0 && reply_is(1, WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, 1) != 0 && reply_is(2, WEBGPU_REPLY_DONE, WEBGPU_ERROR_NONE, 83) != 0);
	release_buffer(buffer);
	release_device(device);
	test_close(&fixture);

	/* A write and a store that fail are errors of the device. */
	device = open_device();
	if (device == NULL)
		return;

	buffer = make_buffer(device, 8, WEBGPU_BUFFER_COPY_DST, 0);
	if (buffer == NULL)
		return;

	null_fail(&fixture.null, NULL_WRITE, 1, ENOMEM);
	webgpu_queue_write_buffer(device, buffer, 0, "abcd", 4);
	test_check("write: out of memory", reply_is(0, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_MEMORY, 1) != 0);
	test_forget_replies(&fixture);
	release_buffer(buffer);

	buffer = make_buffer(device, 8, WEBGPU_BUFFER_MAP_WRITE, 0);
	if (buffer == NULL)
		return;

	webgpu_buffer_map(buffer, WEBGPU_MAP_WRITE, 0, 8, 81);
	test_forget_replies(&fixture);
	null_fail(&fixture.null, NULL_STORE, 1, ENOTSUP);
	webgpu_buffer_unmap(buffer, 0, "abcdefgh", 8);
	test_check("store: an internal error", reply_is(0, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_INTERNAL, 1) != 0);
	test_check("the buffer is available all the same", buffer->state == WEBGPU_BUFFER_AVAILABLE);
	release_buffer(buffer);

	release_device(device);
	test_close(&fixture);
}

/* Checks that the failure of any one allocation leaves nothing behind and no promise unanswered. */
static void
check_buffer_memory(
	void)
{
	long countdown;
	int pending;

	/* Fails each allocation of the scenario in turn, until it runs through with none to fail. */
	for (countdown = 1; countdown < SWEEP_MOST; countdown++) {
		test_open(&fixture);
		test_allocation_fail(countdown);
		run_buffer_scenario();
		pending = test_allocation_pending();
		test_allocation_fail(0);
		test_close(&fixture);
		test_check("the backend keeps nothing after the scenario", fixture.null.alive == 0);
		if (pending != 0)
			break;
	}

	test_check("the buffer scenario ran through", countdown < SWEEP_MOST && countdown > 10);
}

/*
 * Runs one session with two buffers, maps and dones before and after a loss of
 * the session, and checks that every promise asked got one answer or the session
 * broke.  The promises are 101 to 106.
 */
static void
run_buffer_scenario(
	void)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_device *device;
	struct webgpu_buffer *read;
	struct webgpu_buffer *created;
	unsigned int asked[7];
	unsigned int answers[7];
	size_t index;
	uint64_t token;

	memset(asked, 0, sizeof(asked));
	memset(answers, 0, sizeof(answers));

	/* The page's handle of the device; without it nothing is asked for. */
	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (device == NULL)
		return;

	memset(&descriptor, 0, sizeof(descriptor));
	webgpu_device_open(&fixture.session, device, 1, 100, &descriptor);

	read = make_buffer(device, 16, WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST, 0);
	created = make_buffer(device, 8, WEBGPU_BUFFER_MAP_WRITE | WEBGPU_BUFFER_COPY_SRC, 1);

	if (created != NULL)
		webgpu_buffer_unmap(created, 0, "abcdefgh", 8);
	if (read != NULL)
		webgpu_queue_write_buffer(device, read, 0, "abcd", 4);

	/* Work in flight, and what waits for it. */
	pend();
	webgpu_queue_done(device, 101);
	asked[1] = 1;
	if (read != NULL) {
		webgpu_buffer_map(read, WEBGPU_MAP_READ, 0, 16, 102);
		asked[2] = 1;
	}

	if (created != NULL) {
		webgpu_buffer_map(created, WEBGPU_MAP_WRITE, 0, 8, 103);
		asked[3] = 1;
	}

	webgpu_queue_done(device, 104);
	asked[4] = 1;
	complete(1);

	if (read != NULL)
		webgpu_buffer_unmap(read, 0, NULL, 16);
	if (created != NULL)
		webgpu_buffer_unmap(created, 0, "ABCDEFGH", 8);

	/* More waits, ended by the loss of the session. */
	pend();
	if (read != NULL) {
		webgpu_buffer_map(read, WEBGPU_MAP_READ, 0, 16, 105);
		asked[5] = 1;
	}

	webgpu_queue_done(device, 106);
	asked[6] = 1;
	webgpu_session_lose(&fixture.session, "gone");

	/* The end of the handles. */
	if (read != NULL) {
		webgpu_buffer_destroy(read);
		release_buffer(read);
	}

	if (created != NULL)
		release_buffer(created);
	release_device(device);

	/* Every promise has one answer unless a reply could not be made. */
	for (index = 0; index < fixture.reply_count; index++) {
		token = fixture.replies[index].token;
		if (fixture.replies[index].kind != WEBGPU_REPLY_DONE && fixture.replies[index].kind != WEBGPU_REPLY_MAPPED)
			continue;
		if (token > 100 && token <= 106)
			answers[token - 100]++;
	}

	for (index = 1; index <= 6; index++)
		test_check("a promise is answered once", answers[index] == asked[index] || (answers[index] == 0 && fixture.session.broken == 1));
}
