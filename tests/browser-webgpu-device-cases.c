/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the objects, the devices, the errors and the session of
 * WebGPU's device layer, and of the failure of each allocation.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/buffer.h"
#include "webgpu/format.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	1000

/* The promises and the device token of the scenario that runs out of memory. */
#define SWEEP_TOKEN	7U
#define SWEEP_DEVICE	100U
#define SWEEP_SCOPE	101U

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture fixture;

static struct webgpu_device *open_with(uint64_t token, uint32_t features, int compatibility, const char *name, uint64_t value);
static struct webgpu_device *open_plain(uint64_t token);
static void release_device(struct webgpu_device *device);
static struct webgpu_object *make_child(struct webgpu_device *device, const char *label);
static int reply_is(size_t index, enum webgpu_reply_kind kind, enum webgpu_error error, uint32_t state, uint64_t token, const char *text);
static const struct webgpu_capabilities *capabilities_of(size_t index);
static void check_text(void);
static void check_objects(void);
static void check_open(void);
static void check_refusals(void);
static void check_refusal(const char *label, uint32_t features, int compatibility, const char *name, uint64_t value, enum webgpu_error expected);
static void check_count(void);
static void check_scopes(void);
static void check_loss(void);
static void check_session_loss(void);
static void check_scope_limit(void);
static void check_null(void);
static void check_memory(void);
static void run_scenario(void);

/*
 * Runs the checks of the device layer.
 */
void
test_device_cases(
	void)
{
	/* Each rule in turn. */
	check_text();
	check_objects();
	check_open();
	check_refusals();
	check_count();
	check_scopes();
	check_loss();
	check_session_loss();
	check_scope_limit();
	check_null();
	check_memory();
}

/* Opens a device with one feature set and at most one limit request; NULL without memory. */
static struct webgpu_device *
open_with(
	uint64_t token,
	uint32_t features,
	int compatibility,
	const char *name,
	uint64_t value)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_limit_request request;
	struct webgpu_object *object;
	struct webgpu_device *device;

	/* The page's handle. */
	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (object == NULL)
		return NULL;

	device = (struct webgpu_device *)object;

	/* The descriptor, with the request when there is one. */
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.features = features;
	descriptor.compatibility = compatibility;
	descriptor.label = "device";
	if (name != NULL) {
		request.name = 0;
		request.length = (uint32_t)strlen(name);
		request.value = value;
		descriptor.limits = &request;
		descriptor.limit_count = 1;
		descriptor.text = name;
	}

	/* The token is the device's and the promise's number. */
	webgpu_device_open(&fixture.session, device, token, token, &descriptor);
	return device;
}

/* Opens a device with nothing asked for. */
static struct webgpu_device *
open_plain(
	uint64_t token)
{
	struct webgpu_device *device;

	/* A core device with the defaults. */
	device = open_with(token, 0, 0, NULL, 0);
	return device;
}

/* Releases the page's hold of a device. */
static void
release_device(
	struct webgpu_device *device)
{
	/* The handle is the object at the start of the device. */
	webgpu_object_release(&device->object);
}

/* Makes a buffer object of a device that no call has created, to check the common parts of an object. */
static struct webgpu_object *
make_child(
	struct webgpu_device *device,
	const char *label)
{
	struct webgpu_object *object;

	/* A zeroed object with the one hold of the page. */
	object = webgpu_object_make(WEBGPU_KIND_BUFFER);
	if (object == NULL)
		return NULL;

	webgpu_object_begin(object, device, label);

	/* Succeeded. */
	return object;
}

/* Tells whether a reply is the one expected; a NULL text expects any. */
static int
reply_is(
	size_t index,
	enum webgpu_reply_kind kind,
	enum webgpu_error error,
	uint32_t state,
	uint64_t token,
	const char *text)
{
	const struct webgpu_reply *reply;
	int differs;

	/* There is a reply at the index. */
	if (index >= fixture.reply_count)
		return 0;

	reply = &fixture.replies[index];
	if (reply->kind != kind || reply->error != error)
		return 0;
	if (reply->state != state || reply->token != token)
		return 0;

	/* The text is compared only when one is expected. */
	if (text == NULL)
		return 1;
	if (reply->text == NULL)
		return 0;

	differs = strcmp(reply->text, text);
	if (differs != 0)
		return 0;

	/* The reply is the one expected. */
	return 1;
}

/* The capabilities a DEVICE reply carries; NULL when there are none. */
static const struct webgpu_capabilities *
capabilities_of(
	size_t index)
{
	/* There is a reply with the data. */
	if (index >= fixture.reply_count)
		return NULL;
	if (fixture.replies[index].size != sizeof(struct webgpu_capabilities))
		return NULL;

	/* The data is the capabilities. */
	return fixture.replies[index].data;
}

/* Checks the copying of labels and messages, which cuts between characters. */
static void
check_text(
	void)
{
	char source[400];
	char *copy;
	size_t length;

	/* 255 ASCII bytes and a two-byte character: the character does not fit in 256. */
	memset(source, 'a', 255);
	strcpy(source + 255, "\xc3\xa9");
	copy = webgpu_text_copy(source, WEBGPU_LABEL_MOST);
	test_check("a two-byte character at the edge is dropped", copy != NULL && strlen(copy) == 255);
	free(copy);

	/* 254 ASCII bytes and a two-byte character fit exactly. */
	memset(source, 'a', 254);
	strcpy(source + 254, "\xc3\xa9");
	copy = webgpu_text_copy(source, WEBGPU_LABEL_MOST);
	test_check("a two-byte character that fits stays", copy != NULL && strlen(copy) == 256);
	free(copy);

	/* 254 ASCII bytes and a three-byte character. */
	memset(source, 'a', 254);
	strcpy(source + 254, "\xe3\x81\x82");
	copy = webgpu_text_copy(source, WEBGPU_LABEL_MOST);
	test_check("a three-byte character across the edge is dropped", copy != NULL && strlen(copy) == 254);
	free(copy);

	/* A long ASCII string is cut at the limit. */
	memset(source, 'b', 300);
	source[300] = '\0';
	copy = webgpu_text_copy(source, WEBGPU_LABEL_MOST);
	length = 0;
	if (copy != NULL)
		length = strlen(copy);
	test_check("a long label is cut to 256", length == 256);
	free(copy);
}

/* Checks the making, the setting up, the holds and the usability of objects. */
static void
check_objects(
	void)
{
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_object *child;
	struct webgpu_object *nothing;
	char name[WEBGPU_NAME_ROOM];
	uint32_t releases;
	int differs;

	test_open(&fixture);

	/* Only the kinds with a struct can be made. */
	nothing = webgpu_object_make(WEBGPU_KIND_BUNDLE);
	test_check("a kind with no struct is not made", nothing == NULL);
	nothing = webgpu_object_make(WEBGPU_KIND_COUNT);
	test_check("a kind past the table is not made", nothing == NULL);

	/* A device takes the first number; an object of it the next. */
	device = open_plain(1);
	other = open_plain(2);
	child = make_child(device, "x");
	test_check("the devices and the object are made", device != NULL && other != NULL && child != NULL);
	if (device == NULL || other == NULL || child == NULL)
		return;

	test_check("the device's number is 1", device->object.id == 1);
	test_check("the object's number is 3", child->id == 3);
	test_check("the object holds its device", device->object.holds == 2);
	test_check("a device has no device of its own", device->object.device == NULL);

	/* The names in messages. */
	webgpu_object_name(child, name, sizeof(name));
	differs = strcmp(name, "[Buffer \"x\"]");
	test_check("a labelled object's name", differs == 0);
	webgpu_object_label(child, "");
	webgpu_object_name(child, name, sizeof(name));
	differs = strcmp(name, "[Buffer]");
	test_check("an object's name without a label", differs == 0);

	/* Usable with its own device only, destroyed or not. */
	test_check("usable with its device", webgpu_object_usable(child, device) == 1);
	test_check("not usable with another device", webgpu_object_usable(child, other) == 0);
	child->destroyed = 1;
	test_check("a destroyed object is still valid to use", webgpu_object_usable(child, device) == 1);
	child->invalid = 1;
	test_check("an invalid object is not usable", webgpu_object_usable(child, device) == 0);
	child->invalid = 0;
	webgpu_device_lose(device, 1, "gone");
	test_check("nothing of a destroyed device is usable", webgpu_object_usable(child, device) == 0);

	/* The device outlives the page's hold while an object holds it. */
	releases = fixture.null.releases;
	release_device(device);
	test_check("the held device is still there", fixture.null.releases == releases);
	webgpu_object_release(child);
	test_check("the object and then the device reach the backend", fixture.null.releases == releases + 2);
	release_device(other);
	test_check("nothing is left open", fixture.session.devices.count == 0);

	test_close(&fixture);
}

/* Checks what an opened device gets: its features and limits. */
static void
check_open(
	void)
{
	const struct webgpu_capabilities *capabilities;
	struct webgpu_device *device;

	test_open(&fixture);

	/* A core device with block compression: CORE comes without asking. */
	device = open_with(1, WEBGPU_FEATURE_COMPRESSION_BC, 0, "maxBindGroups", 5);
	test_check("the device is answered", reply_is(0, WEBGPU_REPLY_DEVICE, WEBGPU_ERROR_NONE, 0, 1, NULL));
	capabilities = capabilities_of(0);
	test_check("the reply has the capabilities", capabilities != NULL);
	if (device == NULL || capabilities == NULL)
		return;

	test_check("core features", capabilities->features == (WEBGPU_FEATURE_CORE | WEBGPU_FEATURE_COMPRESSION_BC));
	test_check("a better limit is taken", capabilities->limits.max_bind_groups == 5);
	test_check("an unasked limit is the default", capabilities->limits.max_texture_dimension_2d == 8192);
	test_check("the default storage stages agree", capabilities->limits.max_storage_buffers_in_vertex_stage == 8);
	test_check("the device is open", device->lost == 0 && device->object.invalid == 0);
	test_check("the device keeps its label", device->object.label != NULL && strcmp(device->object.label, "device") == 0);
	test_check("the device is listed", fixture.session.devices.count == 1);
	release_device(device);

	/* A worse limit leaves the default. */
	test_forget_replies(&fixture);
	device = open_with(2, 0, 0, "maxBindGroups", 2);
	capabilities = capabilities_of(0);
	test_check("a worse limit is left at the default", capabilities != NULL && capabilities->limits.max_bind_groups == 4);
	release_device(device);

	/* An alignment: the smaller the better. */
	test_forget_replies(&fixture);
	device = open_with(3, 0, 0, "minUniformBufferOffsetAlignment", 128);
	capabilities = capabilities_of(0);
	test_check("a smaller alignment is taken", capabilities != NULL && capabilities->limits.min_uniform_buffer_offset_alignment == 128);
	release_device(device);

	/* A core device's stages follow the largest of the three. */
	test_forget_replies(&fixture);
	device = open_with(4, 0, 0, "maxStorageBuffersInVertexStage", 10);
	capabilities = capabilities_of(0);
	test_check("the per stage limit is the largest", capabilities != NULL && capabilities->limits.max_storage_buffers_per_shader_stage == 10);
	test_check("the fragment stage is the same", capabilities != NULL && capabilities->limits.max_storage_buffers_in_fragment_stage == 10);
	release_device(device);

	/* A compatibility device keeps its stages apart. */
	test_forget_replies(&fixture);
	device = open_with(5, 0, 1, "maxStorageBuffersInVertexStage", 6);
	capabilities = capabilities_of(0);
	test_check("a compatibility device has no core feature", capabilities != NULL && capabilities->features == 0);
	test_check("compat per stage stays 8", capabilities != NULL && capabilities->limits.max_storage_buffers_per_shader_stage == 8);
	test_check("compat vertex stage is 6", capabilities != NULL && capabilities->limits.max_storage_buffers_in_vertex_stage == 6);
	test_check("compat fragment stage is 4", capabilities != NULL && capabilities->limits.max_storage_buffers_in_fragment_stage == 4);
	test_check("compat texture dimension", capabilities != NULL && capabilities->limits.max_texture_dimension_1d == 4096);
	release_device(device);

	/* A compatibility device that asks for the core features has them in every stage. */
	test_forget_replies(&fixture);
	device = open_with(6, WEBGPU_FEATURE_CORE, 1, NULL, 0);
	capabilities = capabilities_of(0);
	test_check("core on compat: vertex stage", capabilities != NULL && capabilities->limits.max_storage_buffers_in_vertex_stage == 8);
	test_check("core on compat: textures in vertex stage", capabilities != NULL && capabilities->limits.max_storage_textures_in_vertex_stage == 4);
	release_device(device);

	test_close(&fixture);
}

/* Checks the requests that are refused. */
static void
check_refusals(
	void)
{
	/* A feature the adapter lacks is a TypeError; a limit it cannot give an OperationError. */
	check_refusal("a feature not of the adapter", WEBGPU_FEATURE_FLOAT32_BLENDABLE, 0, NULL, 0, WEBGPU_ERROR_VALIDATION);
	check_refusal("a limit above the adapter's", 0, 0, "maxBindGroups", 9, WEBGPU_ERROR_INTERNAL);
	check_refusal("a name that is no limit", 0, 0, "maxFoo", 1, WEBGPU_ERROR_INTERNAL);
	check_refusal("an alignment below the adapter's", 0, 0, "minUniformBufferOffsetAlignment", 32, WEBGPU_ERROR_INTERNAL);
	check_refusal("an alignment not a power of two", 0, 0, "minUniformBufferOffsetAlignment", 96, WEBGPU_ERROR_INTERNAL);
	check_refusal("an alignment of 2^32", 0, 0, "minStorageBufferOffsetAlignment", 4294967296ULL, WEBGPU_ERROR_INTERNAL);
	check_refusal("a compat stage above the adapter's", 0, 1, "maxStorageBuffersInVertexStage", 11, WEBGPU_ERROR_INTERNAL);
}

/* Checks one refused request: the reply, and that its handle only needs releasing. */
static void
check_refusal(
	const char *label,
	uint32_t features,
	int compatibility,
	const char *name,
	uint64_t value,
	enum webgpu_error expected)
{
	struct webgpu_device *device;

	test_open(&fixture);

	/* The one reply names the error. */
	device = open_with(9, features, compatibility, name, value);
	test_check(label, reply_is(0, WEBGPU_REPLY_DEVICE, expected, 0, 9, NULL) && fixture.reply_count == 1);
	if (device == NULL)
		return;

	test_check("a refused handle keeps no number and is lost", device->object.id == 0 && device->lost == 1);
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "ignored");
	test_check("a refused handle raises nothing", fixture.reply_count == 1);
	release_device(device);
	test_check("nothing is listed", fixture.session.devices.count == 0);

	test_close(&fixture);
}

/* Checks the number of devices a session has at once. */
static void
check_count(
	void)
{
	struct webgpu_device *devices[18];
	uint32_t index;

	test_open(&fixture);

	/* Sixteen are given. */
	for (index = 0; index < 16; index++) {
		devices[index] = open_plain(index + 1U);
		test_check("one of sixteen devices", reply_is(index, WEBGPU_REPLY_DEVICE, WEBGPU_ERROR_NONE, 0, index + 1U, NULL));
	}

	/* The seventeenth is not. */
	devices[16] = open_plain(17);
	test_check("the seventeenth device", reply_is(16, WEBGPU_REPLY_DEVICE, WEBGPU_ERROR_MEMORY, 0, 17, NULL));

	/* Destroying one makes room for another. */
	webgpu_device_lose(devices[0], 1, "destroyed");
	test_forget_replies(&fixture);
	devices[17] = open_plain(18);
	test_check("a device after one went", reply_is(0, WEBGPU_REPLY_DEVICE, WEBGPU_ERROR_NONE, 0, 18, NULL));

	/* Releases every handle, the refused one too. */
	for (index = 0; index < 18; index++)
		release_device(devices[index]);

	test_check("no device is left", fixture.session.devices.count == 0);
	test_close(&fixture);
}

/* Checks the scopes: which one catches an error, what it keeps, and what goes uncaught. */
static void
check_scopes(
	void)
{
	struct webgpu_device *device;
	char wide[1201];
	uint32_t index;

	test_open(&fixture);
	device = open_plain(3);
	if (device == NULL)
		return;

	test_forget_replies(&fixture);

	/* Three scopes of three kinds: each error goes to the one of its kind, which keeps the first. */
	webgpu_errors_push(device, WEBGPU_ERROR_VALIDATION);
	webgpu_errors_push(device, WEBGPU_ERROR_MEMORY);
	webgpu_errors_push(device, WEBGPU_ERROR_INTERNAL);
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "v%d", 1);
	webgpu_report(device, WEBGPU_ERROR_MEMORY, "m%d", 1);
	webgpu_report(device, WEBGPU_ERROR_INTERNAL, "i%d", 1);
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "v%d", 2);
	test_check("caught errors send nothing", fixture.reply_count == 0);
	webgpu_errors_pop(device, 11);
	webgpu_errors_pop(device, 12);
	webgpu_errors_pop(device, 13);
	test_check("the innermost scope", reply_is(0, WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_INTERNAL, 0, 11, "i1"));
	test_check("the middle scope", reply_is(1, WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_MEMORY, 0, 12, "m1"));
	test_check("the outer scope keeps the first", reply_is(2, WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_VALIDATION, 0, 13, "v1"));
	test_forget_replies(&fixture);

	/* With no scope an error goes to the page under the device's token. */
	webgpu_report(device, WEBGPU_ERROR_MEMORY, "big");
	test_check("an uncaptured error", reply_is(0, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_MEMORY, 0, 3, "big"));
	test_forget_replies(&fixture);

	/* A scope of another kind lets an error through. */
	webgpu_errors_push(device, WEBGPU_ERROR_VALIDATION);
	webgpu_report(device, WEBGPU_ERROR_MEMORY, "through");
	webgpu_errors_pop(device, 14);
	test_check("an error past a scope of another kind", reply_is(0, WEBGPU_REPLY_ERROR, WEBGPU_ERROR_MEMORY, 0, 3, "through"));
	test_check("the scope caught nothing", reply_is(1, WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_NONE, 0, 14, NULL));
	test_forget_replies(&fixture);

	/* Of two scopes of one kind the inner one catches. */
	webgpu_errors_push(device, WEBGPU_ERROR_VALIDATION);
	webgpu_errors_push(device, WEBGPU_ERROR_VALIDATION);
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "inner");
	webgpu_errors_pop(device, 15);
	webgpu_errors_pop(device, 16);
	test_check("the inner scope caught it", reply_is(0, WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_VALIDATION, 0, 15, "inner"));
	test_check("the outer scope did not", reply_is(1, WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_NONE, 0, 16, NULL));
	test_forget_replies(&fixture);

	/* A pop with no scope is refused. */
	webgpu_errors_pop(device, 17);
	test_check("a pop of nothing", reply_is(0, WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_NONE, 1, 17, NULL));
	test_forget_replies(&fixture);

	/* A long message is cut to 511 bytes between characters: two-byte ones leave 510. */
	for (index = 0; index < 600; index++) {
		wide[index * 2U] = '\xc3';
		wide[index * 2U + 1U] = '\xa9';
	}

	wide[1200] = '\0';
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s", wide);
	test_check("a long message is cut between characters", fixture.reply_count == 1 && fixture.replies[0].text != NULL && strlen(fixture.replies[0].text) == 510);

	release_device(device);
	test_close(&fixture);
}

/* Checks the loss of a device by destroy. */
static void
check_loss(
	void)
{
	struct webgpu_device *device;

	test_open(&fixture);
	device = open_plain(4);
	if (device == NULL)
		return;

	/* A scope with an error goes with the device. */
	webgpu_errors_push(device, WEBGPU_ERROR_VALIDATION);
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "kept");
	test_forget_replies(&fixture);
	webgpu_device_lose(device, 1, "destroyed");
	test_check("destroy tells the page once", reply_is(0, WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, 1, 4, "destroyed") && fixture.reply_count == 1);
	test_forget_replies(&fixture);

	/* Nothing after it is an error; a pop says there was none, with a scope or not. */
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "ignored");
	webgpu_errors_push(device, WEBGPU_ERROR_VALIDATION);
	webgpu_errors_pop(device, 20);
	webgpu_errors_pop(device, 21);
	webgpu_device_lose(device, 1, "again");
	webgpu_device_lose(device, 0, "again");
	test_check("two answers only", fixture.reply_count == 2);
	test_check("a pop on a lost device", reply_is(0, WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_NONE, 0, 20, NULL));
	test_check("another one", reply_is(1, WEBGPU_REPLY_SCOPE, WEBGPU_ERROR_NONE, 0, 21, NULL));

	release_device(device);
	test_close(&fixture);
}

/* Checks the loss of the session. */
static void
check_session_loss(
	void)
{
	struct webgpu_device *devices[5];
	uint32_t index;

	test_open(&fixture);

	/* Four devices, one of which the page has let go of. */
	for (index = 0; index < 4; index++)
		devices[index] = open_plain(index + 1U);

	release_device(devices[1]);
	test_forget_replies(&fixture);

	webgpu_session_lose(&fixture.session, "gpu");
	test_check("each open device is lost once", fixture.reply_count == 3);
	test_check("the first", reply_is(0, WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, 0, 1, "gpu"));
	test_check("the third", reply_is(1, WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, 0, 3, "gpu"));
	test_check("the fourth", reply_is(2, WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, 0, 4, "gpu"));
	webgpu_session_lose(&fixture.session, "gpu");
	test_check("a lost session is lost once", fixture.reply_count == 3 && fixture.session.lost == 1);
	test_forget_replies(&fixture);

	/* A device opened now is answered and lost at once, even past the sixteen. */
	devices[4] = open_plain(9);
	test_check("the late device is answered", reply_is(0, WEBGPU_REPLY_DEVICE, WEBGPU_ERROR_NONE, 0, 9, NULL));
	test_check("and lost", reply_is(1, WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, 0, 9, NULL));

	release_device(devices[0]);
	for (index = 2; index < 5; index++)
		release_device(devices[index]);

	test_close(&fixture);
}

/* Checks the most scopes a device keeps. */
static void
check_scope_limit(
	void)
{
	struct webgpu_device *device;
	uint32_t index;

	test_open(&fixture);
	device = open_plain(5);
	if (device == NULL)
		return;

	test_forget_replies(&fixture);

	/* The 65,536 allowed scopes keep the device. */
	for (index = 0; index < 65536; index++)
		webgpu_errors_push(device, WEBGPU_ERROR_VALIDATION);

	test_check("65,536 scopes are kept", fixture.reply_count == 0 && device->scopes.count == 65536);

	/* One more loses it. */
	webgpu_errors_push(device, WEBGPU_ERROR_VALIDATION);
	test_check("one more loses the device", reply_is(0, WEBGPU_REPLY_LOST, WEBGPU_ERROR_NONE, 0, 5, NULL));

	release_device(device);
	test_close(&fixture);
}

/* Checks the null backend that later groups of checks use. */
static void
check_null(
	void)
{
	struct null_state null;
	struct webgpu_buffer object;
	struct webgpu_buffer *buffer;
	const char *why;
	unsigned char bytes[8];
	int error;

	null_init(&null);
	memset(&object, 0, sizeof(object));
	object.object.kind = WEBGPU_KIND_BUFFER;
	object.size = 8;
	buffer = &object;

	/* Writing then reading gives the bytes, and zero where nothing was written. */
	error = null_backend.make(&null, &object.object, &why);
	test_check("the null backend makes", error == 0 && null.alive == 1);
	error = null_backend.write(&null, buffer, 2, "abc", 3);
	test_check("the null backend writes", error == 0);
	memset(bytes, 0xff, sizeof(bytes));
	error = null_backend.read(&null, buffer, 0, 8, bytes);
	test_check("the null backend reads", error == 0 && memcmp(bytes, "\0\0abc\0\0\0", 8) == 0);
	error = null_backend.store(&null, buffer, 0, 2, "xy");
	test_check("the null backend stores", error == 0);
	error = null_backend.read(&null, buffer, 0, 3, bytes);
	test_check("the stored bytes are read", error == 0 && memcmp(bytes, "xya", 3) == 0);

	/* The serial moves with each submit; the second call of a failing operation fails. */
	null_fail(&null, NULL_SUBMIT, 2, EIO);
	error = null_backend.submit(&null, NULL, 0);
	test_check("the first submit", error == 0 && null_backend.serial(&null) == 1);
	error = null_backend.submit(&null, NULL, 0);
	test_check("the second submit fails", error == EIO && null_backend.serial(&null) == 1);
	null_complete(&null, 1);
	test_check("the completion is noted", null.completed == 1);

	/* Releasing twice frees once. */
	null_backend.release(&null, &object.object);
	null_backend.release(&null, &object.object);
	test_check("released once", null.alive == 0 && null.releases == 2);
}

/* Checks that the failure of any one allocation leaves nothing behind and no promise unanswered. */
static void
check_memory(
	void)
{
	long countdown;
	int pending;

	/* Fails each allocation of the scenario in turn, until it runs through with none to fail. */
	for (countdown = 1; countdown < SWEEP_MOST; countdown++) {
		test_open(&fixture);
		test_allocation_fail(countdown);
		run_scenario();
		pending = test_allocation_pending();
		test_allocation_fail(0);
		test_close(&fixture);
		if (pending != 0)
			break;
	}

	test_check("the scenario ran through", countdown < SWEEP_MOST && countdown > 5);
}

/* Runs one session with a device, scopes, errors, an object and a loss, and checks every promise got one answer or the session broke. */
static void
run_scenario(
	void)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_limit_request request;
	struct webgpu_object *handle;
	struct webgpu_device *device;
	struct webgpu_object *child;
	const char *why;
	size_t index;
	uint32_t devices;
	uint32_t scopes;
	uint32_t losses;
	int opened;

	/* The page's handle; without it nothing is asked for. */
	handle = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (handle == NULL)
		return;

	device = (struct webgpu_device *)handle;

	memset(&descriptor, 0, sizeof(descriptor));
	request.name = 0;
	request.length = (uint32_t)strlen("maxBindGroups");
	request.value = 5;
	descriptor.limits = &request;
	descriptor.limit_count = 1;
	descriptor.text = "maxBindGroups";
	descriptor.label = "device";
	webgpu_device_open(&fixture.session, device, SWEEP_TOKEN, SWEEP_DEVICE, &descriptor);
	opened = 0;
	if (device->lost == 0)
		opened = 1;

	/* A scope that catches and an error that goes uncaught. */
	webgpu_errors_push(device, WEBGPU_ERROR_VALIDATION);
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "caught");
	webgpu_report(device, WEBGPU_ERROR_MEMORY, "uncaught");
	webgpu_errors_pop(device, SWEEP_SCOPE);

	/* An object of an open device, with what the backend keeps for it. */
	child = NULL;
	if (opened != 0)
		child = make_child(device, "child");
	if (child != NULL) {
		null_backend.make(&fixture.null, child, &why);
		webgpu_object_label(child, "other");
	}

	/* The end of the session and of the handles. */
	webgpu_session_lose(&fixture.session, "gone");
	if (child != NULL)
		webgpu_object_release(child);
	release_device(device);

	/* Every promise has one answer unless a reply could not be made. */
	devices = 0;
	scopes = 0;
	losses = 0;
	for (index = 0; index < fixture.reply_count; index++) {
		if (fixture.replies[index].kind == WEBGPU_REPLY_DEVICE && fixture.replies[index].token == SWEEP_DEVICE)
			devices++;
		if (fixture.replies[index].kind == WEBGPU_REPLY_SCOPE && fixture.replies[index].token == SWEEP_SCOPE)
			scopes++;
		if (fixture.replies[index].kind == WEBGPU_REPLY_LOST)
			losses++;
	}

	test_check("the requestDevice promise is answered", devices == 1 || (devices == 0 && fixture.session.broken == 1));
	test_check("the popErrorScope promise is answered", scopes == 1 || (scopes == 0 && fixture.session.broken == 1));
	test_check("an opened device is lost once", losses == (uint32_t)opened || (losses == 0 && fixture.session.broken == 1));
	test_check("the backend keeps nothing", fixture.null.alive == 0);
}
