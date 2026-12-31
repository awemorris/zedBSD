/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of WebGPU's shader modules (libbrowser/webgpu: createShaderModule,
 * getCompilationInfo, the entry points and what they ask of a layout), run on
 * the backend that touches no GPU.
 *
 * The failure of each allocation is checked first, while the program has given
 * no threads, so that each source is read where it is made.  The rest runs
 * with the parse threads, and test_module_threads runs the part of it that
 * the thread sanitizer checks.  The expected answers are written by hand from the
 * rules of WebGPU and WGSL: the places are counted in the sources.
 */

#include "browser-webgpu-device-test.h"

#include "base/os-system.h"
#include "userland/tests/browser-threads/threads-posix.h"
#include "webgpu/client.h"
#include "webgpu/layout-object.h"
#include "webgpu/module.h"
#include "webgpu/texture.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	3000

/* How many modules are made in a row. */
#define MANY_MODULES	100U

/* The token of the device of the checks. */
#define MODULE_TOKEN	11U

/* The size of a source one byte longer than any module may be. */
#define TOO_LONG_SOURCE	((size_t)WEBGPU_MODULE_SOURCE_MOST + 1U)

/* One session and client, whose chunks run on the spot. */
struct module_fixture {
	struct test_fixture base;
	struct webgpu_client client;
};

/* What a resource of an entry point is expected to be. */
struct expected_need {
	uint32_t group, binding;
	uint8_t kind, comparison, multisampled, depth, scalar, dimension, access, sampled;
	uint32_t format;
	uint64_t least;
};

/* The fixtures of the checks; they are large, so they do not sit on the stack. */
static struct module_fixture fixture;
static struct test_fixture plain;

static char *copy_source(const char *source, size_t *length);
static struct webgpu_device *open_device(struct test_fixture *on, uint64_t token);
static struct webgpu_module *make_module(struct webgpu_device *device, const char *source, const char *label);
static struct webgpu_module *make_module_raw(struct webgpu_device *device, char *source, size_t length, const char *label);
static void release_module(struct webgpu_module *module);
static void release_device(struct webgpu_device *device);
static const struct webgpu_reply *reply_at(struct test_fixture *on, size_t index);
static int text_has(const struct webgpu_reply *reply, const char *part);
static const struct webgpu_message *message_at(const struct webgpu_reply *reply, uint32_t index);
static const char *message_text(const struct webgpu_reply *reply, uint32_t index);
static int message_is(const struct webgpu_reply *reply, uint32_t index, enum webgpu_message_type type, uint32_t line, uint32_t column, uint32_t offset, uint32_t length);
static void module_flush(void *context, struct webgpu_chunk *chunks, int failed);
static void client_open(void);
static void client_close(void);
static struct webgpu_device *client_device(void);
static void client_module(struct webgpu_device *device, const char *source, const char *label);
static void client_bad_buffer(struct webgpu_device *device);
static void client_scope(struct webgpu_device *device, int push);
static size_t client_drain(void);
static void check_good(void);
static void check_refused(void);
static void check_order(void);
static void check_scope_order(void);
static void check_places(void);
static void check_warnings(void);
static void check_extension(void);
static void check_too_long(void);
static void check_lost(void);
static void check_entries(void);
static void check_entry(struct webgpu_module *module, enum wgsl_shader stage, const char *name, const char *expected);
static void check_needs(void);
static void check_needs_of(const char *label, const char *source, enum wgsl_shader stage, const struct expected_need *expected, uint32_t count);
static void check_many(void);
static void check_memory(void);
static void memory_scenario(void);

/*
 * Runs the checks of the shader modules; the failure of allocations comes
 * first, then the parse threads are given to the engine.
 */
void
test_module_cases(
	void)
{
	/* Without threads, each job runs where it is made. */
	check_memory();

	test_module_threads();
	check_good();
	check_scope_order();
	check_places();
	check_warnings();
	check_extension();
	check_too_long();
	check_lost();
	check_entries();
}

/*
 * Gives the engine the parse threads of the program, two, and runs the checks
 * in which jobs run beside the device's thread.
 */
void
test_module_threads(
	void)
{
	int error;

	error = browser_threads_set(browser_threads_posix());
	test_check("module: the threads are given", error == 0);

	check_refused();
	check_order();
	check_needs();
	check_many();
}

/* The processors the parse threads are made for: the test asks for two. */
int
wb_os_processor_usable(
	unsigned *count)
{
	*count = 2;
	return 0;
}

/* A copy of a source from malloc, which the module takes over. */
static char *
copy_source(
	const char *source,
	size_t *length)
{
	char *copy;

	*length = strlen(source);
	copy = malloc(*length + 1U);
	if (copy != NULL)
		memcpy(copy, source, *length + 1U);

	return copy;
}

/* Opens a device on a plain fixture; NULL without memory. */
static struct webgpu_device *
open_device(
	struct test_fixture *on,
	uint64_t token)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_object *object;

	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (object == NULL)
		return NULL;

	memset(&descriptor, 0, sizeof(descriptor));
	webgpu_device_open(&on->session, (struct webgpu_device *)object, token, token, &descriptor);
	return (struct webgpu_device *)object;
}

/* Makes a module of a source, as the device's thread does for a command. */
static struct webgpu_module *
make_module(
	struct webgpu_device *device,
	const char *source,
	const char *label)
{
	struct webgpu_module *module;
	char *copy;
	size_t length;

	copy = copy_source(source, &length);
	if (copy == NULL)
		return NULL;

	module = make_module_raw(device, copy, length, label);
	return module;
}

/* Makes a module of a source from malloc, which is taken over; NULL without memory. */
static struct webgpu_module *
make_module_raw(
	struct webgpu_device *device,
	char *source,
	size_t length,
	const char *label)
{
	struct webgpu_object *object;

	object = webgpu_object_make(WEBGPU_KIND_MODULE);
	if (object == NULL) {
		free(source);
		return NULL;
	}

	webgpu_module_create(device, (struct webgpu_module *)object, source, length, label);
	return (struct webgpu_module *)object;
}

/* Releases the page's hold of a module. */
static void
release_module(
	struct webgpu_module *module)
{
	webgpu_object_release(&module->object);
}

/* Releases the page's hold of a device. */
static void
release_device(
	struct webgpu_device *device)
{
	webgpu_object_release(&device->object);
}

/* The reply of a place in the fixture, or an empty one. */
static const struct webgpu_reply *
reply_at(
	struct test_fixture *on,
	size_t index)
{
	static const struct webgpu_reply none;

	if (index >= on->reply_count)
		return &none;

	return &on->replies[index];
}

/* Whether the text of a reply holds a part. */
static int
text_has(
	const struct webgpu_reply *reply,
	const char *part)
{
	const char *found;

	if (reply->text == NULL)
		return 0;

	found = strstr(reply->text, part);
	if (found == NULL)
		return 0;

	return 1;
}

/* A message of an INFORMATION reply. */
static const struct webgpu_message *
message_at(
	const struct webgpu_reply *reply,
	uint32_t index)
{
	return (const struct webgpu_message *)reply->data + index;
}

/* The text of a message of an INFORMATION reply. */
static const char *
message_text(
	const struct webgpu_reply *reply,
	uint32_t index)
{
	return (const char *)reply->data + message_at(reply, index)->text;
}

/* Whether a message of an INFORMATION reply has a type and a place. */
static int
message_is(
	const struct webgpu_reply *reply,
	uint32_t index,
	enum webgpu_message_type type,
	uint32_t line,
	uint32_t column,
	uint32_t offset,
	uint32_t length)
{
	const struct webgpu_message *message;

	if (reply->data == NULL || index >= reply->state)
		return 0;

	message = message_at(reply, index);
	if (message->type != type)
		return 0;

	if (message->line != line || message->column != column)
		return 0;

	if (message->offset != offset || message->length != length)
		return 0;

	if (message_text(reply, index)[0] == '\0')
		return 0;

	return 1;
}

/* Runs the chunks the client hands on at once. */
static void
module_flush(
	void *context,
	struct webgpu_chunk *chunks,
	int failed)
{
	struct webgpu_chunk *next;

	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(failed);

	for (; chunks != NULL; chunks = next) {
		next = chunks->next;
		webgpu_dispatch(&fixture.base.session, chunks);
	}
}

/* A session and a client that run what they are asked at once; the replies go to the fixture. */
static void
client_open(
	void)
{
	test_open(&fixture.base);
	webgpu_client_init(&fixture.client, module_flush, NULL);
}

/* Ends the client and the session. */
static void
client_close(
	void)
{
	webgpu_client_finish(&fixture.client);
	test_close(&fixture.base);
}

/* Opens a device and runs what was queued for it. */
static struct webgpu_device *
client_device(
	void)
{
	struct webgpu_device *device;

	device = open_device(&fixture.base, MODULE_TOKEN);
	test_forget_replies(&fixture.base);
	return device;
}

/* Queues createShaderModule; the handle is released at once, as a page whose module is collected does. */
static void
client_module(
	struct webgpu_device *device,
	const char *source,
	const char *label)
{
	struct webgpu_object *object;
	char *copy;
	size_t length;
	int error;

	object = webgpu_object_make(WEBGPU_KIND_MODULE);
	copy = copy_source(source, &length);
	error = webgpu_client_module_create(&fixture.client, (struct webgpu_module *)object, device, copy, length, label);
	test_check("module: createShaderModule is queued", error == 0);
	webgpu_client_release_object(&fixture.client, object);
}

/* Queues a createBuffer with no usage, which is refused. */
static void
client_bad_buffer(
	struct webgpu_device *device)
{
	struct webgpu_command_buffer command;
	struct webgpu_object *object;

	object = webgpu_object_make(WEBGPU_KIND_BUFFER);
	memset(&command, 0, sizeof(command));
	command.device = device;
	command.buffer = (struct webgpu_buffer *)object;
	command.descriptor.size = 16;
	webgpu_client_put(&fixture.client, WEBGPU_OP_BUFFER, &command, sizeof(command), NULL, 0);
	webgpu_client_release_object(&fixture.client, object);
}

/* Queues pushErrorScope("validation") or popErrorScope. */
static void
client_scope(
	struct webgpu_device *device,
	int push)
{
	struct webgpu_command_errors_push pushed;
	struct webgpu_command_promise popped;

	if (push != 0) {
		memset(&pushed, 0, sizeof(pushed));
		pushed.device = device;
		pushed.filter = WEBGPU_ERROR_VALIDATION;
		webgpu_client_put(&fixture.client, WEBGPU_OP_ERRORS_PUSH, &pushed, sizeof(pushed), NULL, 0);
		return;
	}

	memset(&popped, 0, sizeof(popped));
	popped.device = device;
	popped.promise = 99;
	webgpu_client_put(&fixture.client, WEBGPU_OP_ERRORS_POP, &popped, sizeof(popped), NULL, 0);
}

/* Hands on what was queued and gives how many replies came. */
static size_t
client_drain(
	void)
{
	webgpu_client_flush(&fixture.client);
	return fixture.base.reply_count;
}

/* A good module: no error, and no message. */
static void
check_good(
	void)
{
	struct webgpu_device *device;
	struct webgpu_module *module;
	const struct webgpu_reply *reply;
	int good;

	test_open(&plain);
	device = open_device(&plain, MODULE_TOKEN);
	test_forget_replies(&plain);

	module = make_module(device, "@compute @workgroup_size(1) fn main() { }", "good");
	webgpu_session_settle(&plain.session);
	test_check("module: a good one raises nothing", plain.reply_count == 0);
	good = webgpu_module_ready(module);
	test_check("module: a good one is good", good == 1);

	webgpu_module_info(module, 5);
	reply = reply_at(&plain, 0);
	test_check("module: the info of a good one", plain.reply_count == 1 && reply->kind == WEBGPU_REPLY_INFORMATION && reply->token == 5);
	test_check("module: no message for a good one", reply->state == 0 && reply->data == NULL && reply->error == WEBGPU_ERROR_NONE);

	release_module(module);
	release_device(device);
	test_close(&plain);
}

/* A refused module: an uncaptured validation error with the place, and the same in its info. */
static void
check_refused(
	void)
{
	struct webgpu_device *device;
	struct webgpu_module *module;
	const struct webgpu_reply *reply;
	int good;

	test_open(&plain);
	device = open_device(&plain, MODULE_TOKEN);
	test_forget_replies(&plain);

	/* "y" is declared nowhere; it is byte 17 of the line, column 18. */
	module = make_module(device, "fn f() { let x = y; }", "bad");
	test_check("module: the error waits for the next command", plain.reply_count == 0);
	webgpu_session_settle(&plain.session);
	reply = reply_at(&plain, 0);
	test_check("module: a refused one raises a validation error", plain.reply_count == 1 && reply->kind == WEBGPU_REPLY_ERROR && reply->error == WEBGPU_ERROR_VALIDATION);
	test_check("module: the error names the module", text_has(reply, "[ShaderModule \"bad\"]"));
	test_check("module: the error says where", text_has(reply, "(line 1, column 18)"));
	good = webgpu_module_ready(module);
	test_check("module: a refused one is not good", good == 0);
	test_check("module: it is not raised twice", plain.reply_count == 1);

	test_forget_replies(&plain);
	webgpu_module_info(module, 6);
	reply = reply_at(&plain, 0);
	test_check("module: one message for a refused one", reply->state == 1 && message_is(reply, 0, WEBGPU_MESSAGE_ERROR, 1, 18, 17, 1));

	release_module(module);
	release_device(device);
	test_close(&plain);
}

/* The error of a module comes before that of a command after it, also from a released handle. */
static void
check_order(
	void)
{
	struct webgpu_device *device;
	const struct webgpu_reply *reply;
	size_t count;

	client_open();
	device = client_device();

	client_module(device, "fn f() { let x = y; }", "first");
	client_bad_buffer(device);
	count = client_drain();
	reply = reply_at(&fixture.base, 0);
	test_check("module: two errors", count == 2);
	test_check("module: the module's first", reply->kind == WEBGPU_REPLY_ERROR && text_has(reply, "[ShaderModule \"first\"]"));
	reply = reply_at(&fixture.base, 1);
	test_check("module: then the buffer's", reply->kind == WEBGPU_REPLY_ERROR && text_has(reply, "[Buffer"));

	/* A chunk that only makes modules still tells their errors, in their order. */
	test_forget_replies(&fixture.base);
	client_module(device, "fn f() { let x = y; }", "a");
	client_module(device, "@compute fn", "b");
	count = client_drain();
	test_check("module: the errors come with no other command", count == 2 && text_has(reply_at(&fixture.base, 0), "\"a\"") && text_has(reply_at(&fixture.base, 1), "\"b\""));

	release_device(device);
	client_close();
}

/* A scope around a module catches its error; one pushed after it does not. */
static void
check_scope_order(
	void)
{
	struct webgpu_device *device;
	const struct webgpu_reply *reply;
	size_t count;

	client_open();
	device = client_device();

	client_scope(device, 1);
	client_module(device, "fn f() { let x = y; }", "caught");
	client_scope(device, 0);
	count = client_drain();
	reply = reply_at(&fixture.base, 0);
	test_check("module: the scope catches the module", count == 1 && reply->kind == WEBGPU_REPLY_SCOPE && reply->error == WEBGPU_ERROR_VALIDATION && text_has(reply, "\"caught\""));

	test_forget_replies(&fixture.base);
	client_module(device, "fn f() { let x = y; }", "before");
	client_scope(device, 1);
	client_bad_buffer(device);
	client_scope(device, 0);
	count = client_drain();
	test_check("module: two answers", count == 2);
	reply = reply_at(&fixture.base, 0);
	test_check("module: the module before the scope is uncaptured", reply->kind == WEBGPU_REPLY_ERROR && text_has(reply, "\"before\""));
	reply = reply_at(&fixture.base, 1);
	test_check("module: the scope has the buffer's", reply->kind == WEBGPU_REPLY_SCOPE && text_has(reply, "[Buffer"));

	release_device(device);
	client_close();
}

/* Lines, columns and offsets count UTF-16 units; an error of no place is all zero. */
static void
check_places(
	void)
{
	/*
	 * Line 1: "// " (3 units), a face outside the basic plane (2), " " and
	 * three kana (4), and the newline: 10 units.  Line 2: "/" "* " (3), one
	 * kana (1), the face (2), " *" "/" (3) and " " (1), then "fn f() { let
	 * x = " (17) before y: column 28, offset 37.
	 */
	static const char *const source = "// \xf0\x9f\x98\x80 \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\n/* \xe3\x81\x82\xf0\x9f\x98\x80 */ fn f() { let x = y; }";
	struct webgpu_device *device;
	struct webgpu_module *module;
	const struct webgpu_reply *reply;
	char *blank;

	test_open(&plain);
	device = open_device(&plain, MODULE_TOKEN);
	test_forget_replies(&plain);

	module = make_module(device, source, "places");
	webgpu_session_settle(&plain.session);
	test_check("module: the error counts UTF-16", text_has(reply_at(&plain, 0), "(line 2, column 28)"));
	test_forget_replies(&plain);
	webgpu_module_info(module, 1);
	reply = reply_at(&plain, 0);
	test_check("module: the place in UTF-16", message_is(reply, 0, WEBGPU_MESSAGE_ERROR, 2, 28, 37, 1));
	release_module(module);
	test_forget_replies(&plain);

	/* The reader's bound on a source is not about any place in it. */
	blank = malloc(1048577U);
	test_check("module: the long source", blank != NULL);
	if (blank != NULL) {
		memset(blank, ' ', 1048577U);
		module = make_module_raw(device, blank, 1048577U, NULL);
		webgpu_session_settle(&plain.session);
		reply = reply_at(&plain, 0);
		test_check("module: a source too long for the reader", reply->error == WEBGPU_ERROR_VALIDATION && !text_has(reply, "(line"));
		test_forget_replies(&plain);
		webgpu_module_info(module, 2);
		test_check("module: a message of no place", message_is(reply_at(&plain, 0), 0, WEBGPU_MESSAGE_ERROR, 0, 0, 0, 0));
		release_module(module);
		test_forget_replies(&plain);
	}

	/* An empty source is a module with nothing in it. */
	module = make_module_raw(device, NULL, 0, NULL);
	webgpu_session_settle(&plain.session);
	test_check("module: an empty source is good", webgpu_module_ready(module) == 1 && plain.reply_count == 0);
	release_module(module);

	release_device(device);
	test_close(&plain);
}

/* Warnings and notes are told by getCompilationInfo only. */
static void
check_warnings(
	void)
{
	/* dpdx in a branch on an input is not uniform; the filter lowers the refusal to a warning or a note. */
	static const char *const warned = "diagnostic(warning, derivative_uniformity);\n@fragment fn f(@location(0) x: f32) -> @location(0) vec4f { if x > 0.0 { return vec4f(dpdx(x)); } return vec4f(); }";
	static const char *const noted = "diagnostic(info, derivative_uniformity);\n@fragment fn f(@location(0) x: f32) -> @location(0) vec4f { if x > 0.0 { return vec4f(dpdx(x)); } return vec4f(); }";
	struct webgpu_device *device;
	struct webgpu_module *module;
	const struct webgpu_reply *reply;
	const struct webgpu_message *message;

	test_open(&plain);
	device = open_device(&plain, MODULE_TOKEN);
	test_forget_replies(&plain);

	module = make_module(device, warned, NULL);
	webgpu_session_settle(&plain.session);
	test_check("module: a warning raises nothing", plain.reply_count == 0 && webgpu_module_ready(module) == 1);
	webgpu_module_info(module, 1);
	reply = reply_at(&plain, 0);
	test_check("module: one message", reply->state == 1);
	if (reply->state == 1) {
		message = message_at(reply, 0);
		test_check("module: a warning on the second line", message->type == WEBGPU_MESSAGE_WARNING && message->line == 2 && message->length > 0);
	}
	release_module(module);
	test_forget_replies(&plain);

	module = make_module(device, noted, NULL);
	webgpu_module_info(module, 2);
	reply = reply_at(&plain, 0);
	test_check("module: a note is info", reply->state == 1 && message_at(reply, 0)->type == WEBGPU_MESSAGE_INFO);
	release_module(module);

	release_device(device);
	test_close(&plain);
}

/* No extension of WGSL has its feature here, so an enable refuses the module. */
static void
check_extension(
	void)
{
	struct webgpu_device *device;
	struct webgpu_module *module;
	const struct webgpu_reply *reply;

	test_open(&plain);
	device = open_device(&plain, MODULE_TOKEN);
	test_forget_replies(&plain);

	module = make_module(device, "enable f16;", "half");
	webgpu_session_settle(&plain.session);
	reply = reply_at(&plain, 0);
	test_check("module: enable is refused", reply->error == WEBGPU_ERROR_VALIDATION && text_has(reply, "f16") && text_has(reply, "(line 1, column 8)"));
	release_module(module);

	release_device(device);
	test_close(&plain);
}

/* A source past the limit of a module is an internal error, after the errors before it. */
static void
check_too_long(
	void)
{
	struct webgpu_device *device;
	struct webgpu_module *first;
	struct webgpu_module *module;
	char *source;

	test_open(&plain);
	device = open_device(&plain, MODULE_TOKEN);
	test_forget_replies(&plain);

	source = malloc(TOO_LONG_SOURCE);
	test_check("module: the longest source", source != NULL);
	if (source != NULL) {
		memset(source, ' ', TOO_LONG_SOURCE);
		first = make_module(device, "fn f() { let x = y; }", "first");
		module = make_module_raw(device, source, TOO_LONG_SOURCE, "long");
		test_check("module: the earlier error comes first", plain.reply_count == 2 && text_has(reply_at(&plain, 0), "\"first\""));
		test_check("module: then an internal error", reply_at(&plain, 1)->error == WEBGPU_ERROR_INTERNAL);
		test_check("module: the long one is not good", webgpu_module_ready(module) == 0);
		release_module(first);
		release_module(module);
	}

	release_device(device);
	test_close(&plain);
}

/* A module of a lost device reads nothing and raises nothing; one read before the loss raises nothing after it. */
static void
check_lost(
	void)
{
	struct webgpu_device *device;
	struct webgpu_module *before;
	struct webgpu_module *after;
	const struct webgpu_reply *reply;

	test_open(&plain);
	device = open_device(&plain, MODULE_TOKEN);
	test_forget_replies(&plain);

	before = make_module(device, "fn f() { let x = y; }", NULL);
	webgpu_device_lose(device, 1, "destroyed");
	test_forget_replies(&plain);
	after = make_module(device, "fn f() { let x = y; }", NULL);
	webgpu_session_settle(&plain.session);
	test_check("module: a lost device raises nothing", plain.reply_count == 0);
	test_check("module: a module of a lost device is not good", webgpu_module_ready(after) == 0);
	webgpu_module_info(before, 1);
	reply = reply_at(&plain, 0);
	test_check("module: no message after a loss", plain.reply_count == 1 && reply->state == 0 && reply->data == NULL);

	release_module(before);
	release_module(after);
	release_device(device);
	test_close(&plain);
}

/* One entry point of a module, by stage and name. */
static void
check_entry(
	struct webgpu_module *module,
	enum wgsl_shader stage,
	const char *name,
	const char *expected)
{
	const struct wgsl_entry *entry;
	const struct wgsl_module *tree;
	const char *written;
	char text[128];
	size_t length;
	size_t name_length;

	name_length = 0;
	if (name != NULL)
		name_length = strlen(name);

	text[0] = '\0';
	entry = webgpu_module_entry(module, stage, name, name_length, text, sizeof(text));
	if (expected == NULL) {
		test_check("module: no such entry point, with a reason", entry == NULL && text[0] != '\0');
		return;
	}

	test_check("module: an entry point", entry != NULL);
	if (entry == NULL)
		return;

	tree = module->validated->checked->module;
	written = wgsl_module_text(tree, tree->nodes[entry->function].token, &length);
	test_check("module: its name", length == strlen(expected) && memcmp(written, expected, length) == 0);
}

/* The entry point a stage and a name pick. */
static void
check_entries(
	void)
{
	static const char *const source = "@compute @workgroup_size(1) fn a() { }\n@compute @workgroup_size(1) fn b() { }\n@vertex fn v() -> @builtin(position) vec4f { return vec4f(); }";
	struct webgpu_device *device;
	struct webgpu_module *module;
	struct webgpu_module *bad;

	test_open(&plain);
	device = open_device(&plain, MODULE_TOKEN);
	test_forget_replies(&plain);

	module = make_module(device, source, NULL);
	check_entry(module, WGSL_SHADER_COMPUTE, "a", "a");
	check_entry(module, WGSL_SHADER_COMPUTE, "b", "b");
	check_entry(module, WGSL_SHADER_COMPUTE, NULL, NULL);
	check_entry(module, WGSL_SHADER_VERTEX, NULL, "v");
	check_entry(module, WGSL_SHADER_VERTEX, "v", "v");
	check_entry(module, WGSL_SHADER_VERTEX, "a", NULL);
	check_entry(module, WGSL_SHADER_FRAGMENT, NULL, NULL);
	check_entry(module, WGSL_SHADER_COMPUTE, "c", NULL);
	release_module(module);

	bad = make_module(device, "fn f() { let x = y; }", NULL);
	check_entry(bad, WGSL_SHADER_COMPUTE, NULL, NULL);
	release_module(bad);

	release_device(device);
	test_close(&plain);
}

/* The resources an entry point uses are told as the source writes them. */
static void
check_needs(
	void)
{
	/*
	 * U is a vec4f and a mat4x4f at 16: 80 bytes.  S is a u32 and, at 16,
	 * an array of vec3f with a stride of 16, one element counted: 32 bytes.
	 * Eight atomics of u32: 32 bytes.
	 */
	static const char *const compute =
		"struct U { a: vec4f, b: mat4x4f }\n"
		"struct S { n: u32, data: array<vec3f> }\n"
		"@group(0) @binding(0) var<uniform> u: U;\n"
		"@group(0) @binding(1) var<storage, read> r: S;\n"
		"@group(0) @binding(2) var<storage, read_write> w: array<atomic<u32>, 8>;\n"
		"@group(1) @binding(3) var out_tex: texture_storage_2d<rgba8unorm, write>;\n"
		"@group(1) @binding(4) var rw_tex: texture_storage_3d<r32float, read_write>;\n"
		"@group(1) @binding(5) var ro_tex: texture_storage_2d_array<r32uint, read>;\n"
		"@group(0) @binding(7) var<storage, read_write> unused: array<u32>;\n"
		"@group(2) @binding(0) var ms: texture_multisampled_2d<i32>;\n"
		"fn helper() -> f32 { return u.a.x; }\n"
		"@compute @workgroup_size(1) fn main() {\n"
		"  let v = helper();\n"
		"  atomicStore(&w[0], r.n);\n"
		"  textureStore(out_tex, vec2u(), vec4f(v));\n"
		"  textureStore(rw_tex, vec3u(), textureLoad(rw_tex, vec3u()));\n"
		"  let k = textureLoad(ro_tex, vec2u(), 0u);\n"
		"  let m = textureLoad(ms, vec2u(), 0);\n"
		"}\n";
	static const struct expected_need compute_needs[] = {
		{0, 0, WEBGPU_BINDING_UNIFORM, 0, 0, 0, 0, 0, 0, 0, 0, 80},
		{0, 1, WEBGPU_BINDING_STORAGE_READ, 0, 0, 0, 0, 0, 0, 0, 0, 32},
		{0, 2, WEBGPU_BINDING_STORAGE, 0, 0, 0, 0, 0, 0, 0, 0, 32},
		{1, 3, WEBGPU_BINDING_STORAGE_TEXTURE, 0, 0, 0, 0, WEBGPU_VIEW_2D, WEBGPU_ACCESS_WRITE_ONLY, 0, WEBGPU_FORMAT_RGBA8UNORM, 0},
		{1, 4, WEBGPU_BINDING_STORAGE_TEXTURE, 0, 0, 0, 0, WEBGPU_VIEW_3D, WEBGPU_ACCESS_READ_WRITE, 0, WEBGPU_FORMAT_R32FLOAT, 0},
		{1, 5, WEBGPU_BINDING_STORAGE_TEXTURE, 0, 0, 0, 0, WEBGPU_VIEW_2D_ARRAY, WEBGPU_ACCESS_READ_ONLY, 0, WEBGPU_FORMAT_R32UINT, 0},
		{2, 0, WEBGPU_BINDING_TEXTURE, 0, 1, 0, WEBGPU_SAMPLE_SINT, WEBGPU_VIEW_2D, 0, 0, 0, 0}
	};
	static const char *const vertex =
		"@group(0) @binding(0) var<uniform> m: mat4x4f;\n"
		"@group(0) @binding(1) var t: texture_2d<u32>;\n"
		"@group(0) @binding(2) var s: sampler;\n"
		"@group(0) @binding(3) var f: texture_2d<f32>;\n"
		"@group(0) @binding(4) var d: texture_depth_cube_array;\n"
		"@group(0) @binding(5) var c: sampler_comparison;\n"
		"@group(0) @binding(6) var e: texture_external;\n"
		"fn sample_it() -> vec4f { return textureSampleLevel(f, s, vec2f(), 0.0); }\n"
		"@vertex fn v() -> @builtin(position) vec4f {\n"
		"  let a = textureLoad(t, vec2u(), 0);\n"
		"  let b = sample_it();\n"
		"  let z = textureSampleCompareLevel(d, c, vec3f(), 0, 0.5);\n"
		"  let q = textureSampleBaseClampToEdge(e, s, vec2f());\n"
		"  return m * b + vec4f(f32(a.x) + z) + q;\n"
		"}\n";
	static const struct expected_need vertex_needs[] = {
		{0, 0, WEBGPU_BINDING_UNIFORM, 0, 0, 0, 0, 0, 0, 0, 0, 64},
		{0, 1, WEBGPU_BINDING_TEXTURE, 0, 0, 0, WEBGPU_SAMPLE_UINT, WEBGPU_VIEW_2D, 0, 0, 0, 0},
		{0, 2, WEBGPU_BINDING_SAMPLER, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{0, 3, WEBGPU_BINDING_TEXTURE, 0, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D, 0, 1, 0, 0},
		{0, 4, WEBGPU_BINDING_TEXTURE, 0, 0, 1, 0, WEBGPU_VIEW_CUBE_ARRAY, 0, 1, 0, 0},
		{0, 5, WEBGPU_BINDING_SAMPLER, 1, 0, 0, 0, 0, 0, 0, 0, 0},
		{0, 6, WEBGPU_BINDING_EXTERNAL, 0, 0, 0, 0, 0, 0, 1, 0, 0}
	};
	static const char *const fragment =
		"@group(3) @binding(9) var big: texture_2d_array<f32>;\n"
		"@group(0) @binding(1) var depth_ms: texture_depth_multisampled_2d;\n"
		"@group(0) @binding(0) var one: texture_1d<f32>;\n"
		"@group(3) @binding(1) var cube: texture_cube<f32>;\n"
		"@group(3) @binding(0) var s: sampler;\n"
		"@fragment fn f() -> @location(0) vec4f {\n"
		"  let a = textureLoad(big, vec2u(), 0, 0);\n"
		"  let b = textureLoad(depth_ms, vec2u(), 0);\n"
		"  let c = textureLoad(one, 0u, 0);\n"
		"  let d = textureSample(cube, s, vec3f());\n"
		"  return a + vec4f(b) + c + d;\n"
		"}\n";
	static const struct expected_need fragment_needs[] = {
		{0, 0, WEBGPU_BINDING_TEXTURE, 0, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_1D, 0, 0, 0, 0},
		{0, 1, WEBGPU_BINDING_TEXTURE, 0, 1, 1, 0, WEBGPU_VIEW_2D, 0, 0, 0, 0},
		{3, 0, WEBGPU_BINDING_SAMPLER, 0, 0, 0, 0, 0, 0, 0, 0, 0},
		{3, 1, WEBGPU_BINDING_TEXTURE, 0, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_CUBE, 0, 1, 0, 0},
		{3, 9, WEBGPU_BINDING_TEXTURE, 0, 0, 0, WEBGPU_SAMPLE_FLOAT, WEBGPU_VIEW_2D_ARRAY, 0, 0, 0, 0}
	};

	check_needs_of("compute", compute, WGSL_SHADER_COMPUTE, compute_needs, sizeof(compute_needs) / sizeof(compute_needs[0]));
	check_needs_of("vertex", vertex, WGSL_SHADER_VERTEX, vertex_needs, sizeof(vertex_needs) / sizeof(vertex_needs[0]));
	check_needs_of("fragment", fragment, WGSL_SHADER_FRAGMENT, fragment_needs, sizeof(fragment_needs) / sizeof(fragment_needs[0]));
}

/* The needs of the one entry point of a stage of a source. */
static void
check_needs_of(
	const char *label,
	const char *source,
	enum wgsl_shader stage,
	const struct expected_need *expected,
	uint32_t count)
{
	struct webgpu_device *device;
	struct webgpu_module *module;
	const struct wgsl_entry *entry;
	const struct webgpu_need *need;
	const struct expected_need *wanted;
	struct wb_vector needs;
	char text[128];
	char what[64];
	uint32_t index;
	int matches;
	int error;

	test_open(&plain);
	device = open_device(&plain, MODULE_TOKEN);
	test_forget_replies(&plain);
	module = make_module(device, source, label);
	entry = webgpu_module_entry(module, stage, NULL, 0, text, sizeof(text));
	snprintf(what, sizeof(what), "module: the %s shader is good", label);
	test_check(what, entry != NULL && plain.reply_count == 0);
	if (plain.reply_count > 0)
		printf("  %s\n", plain.replies[0].text);

	if (entry != NULL) {
		wb_vector_init(&needs, sizeof(struct webgpu_need));
		error = webgpu_module_needs(module, entry, &needs);
		snprintf(what, sizeof(what), "module: the %s needs are counted", label);
		test_check(what, error == 0 && needs.count == count);
		for (index = 0; index < needs.count && index < count; index++) {
			need = wb_vector_at(&needs, index);
			wanted = &expected[index];
			matches = need->group == wanted->group && need->binding == wanted->binding && need->kind == wanted->kind;
			matches = matches && need->comparison == wanted->comparison && need->multisampled == wanted->multisampled && need->depth == wanted->depth;
			matches = matches && need->scalar == wanted->scalar && need->dimension == wanted->dimension && need->access == wanted->access;
			matches = matches && need->sampled == wanted->sampled && need->format == wanted->format && need->least == wanted->least;
			snprintf(what, sizeof(what), "module: %s need %u", label, (unsigned)index);
			test_check(what, matches);
		}

		wb_vector_release(&needs);
	}

	release_module(module);
	release_device(device);
	test_close(&plain);
}

/* Modules made in a row and released at once, both looked at later and dropped with the session. */
static void
check_many(
	void)
{
	static const char *const good = "@compute @workgroup_size(1) fn main() { var x = 0; for (var i = 0; i < 4; i++) { x += i; } }";
	struct webgpu_device *device;
	struct webgpu_module *module;
	const char *source;
	uint32_t index;
	uint32_t round;

	for (round = 0; round < 2U; round++) {
		test_open(&plain);
		device = open_device(&plain, MODULE_TOKEN);
		test_forget_replies(&plain);
		for (index = 0; index < MANY_MODULES; index++) {
			source = good;
			if (index % 10U == 9U)
				source = "fn f() { let x = y; }";

			module = make_module(device, source, NULL);
			release_module(module);
		}

		/* The first round looks at them; the second drops them as the session ends, some still being read. */
		if (round == 0) {
			webgpu_session_settle(&plain.session);
			test_check("module: ten of a hundred are refused", plain.reply_count == 10);
		}

		release_device(device);
		test_close(&plain);
	}
}

/* One run of the calls of the sweep of allocations. */
static void
memory_scenario(
	void)
{
	struct webgpu_device *device;
	struct webgpu_module *first;
	struct webgpu_module *second;
	const struct wgsl_entry *entry;
	struct wb_vector needs;
	char text[128];

	device = open_device(&plain, MODULE_TOKEN);
	if (device == NULL)
		return;

	first = make_module(device, "diagnostic(info, derivative_uniformity);\n@group(0) @binding(0) var<uniform> u: f32;\n@fragment fn f(@location(0) x: f32) -> @location(0) vec4f { if x > 0.0 { return vec4f(dpdx(x) + u); } return vec4f(); }", "one");
	second = make_module(device, "fn f() { let x = y; }", "two");
	webgpu_session_settle(&plain.session);
	if (first != NULL) {
		entry = webgpu_module_entry(first, WGSL_SHADER_FRAGMENT, "f", 1, text, sizeof(text));
		if (entry != NULL) {
			wb_vector_init(&needs, sizeof(struct webgpu_need));
			webgpu_module_needs(first, entry, &needs);
			wb_vector_release(&needs);
		}

		webgpu_module_info(first, 1);
		release_module(first);
	}

	if (second != NULL) {
		webgpu_module_info(second, 2);
		release_module(second);
	}

	release_device(device);
}

/* Fails each allocation of the scenario in turn: nothing may be lost or written past. */
static void
check_memory(
	void)
{
	long countdown;
	int pending;

	/* Each allocation of the scenario fails once, until none is left to fail. */
	for (countdown = 1; countdown < SWEEP_MOST; countdown++) {
		test_open(&plain);
		test_allocation_fail(countdown);
		memory_scenario();
		pending = test_allocation_pending();
		test_allocation_fail(0);
		test_close(&plain);
		if (pending != 0)
			break;
	}

	test_check("module: the sweep of allocations ends", countdown < SWEEP_MOST);
}
