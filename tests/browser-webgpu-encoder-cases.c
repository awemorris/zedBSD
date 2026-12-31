/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of the command encoders of WebGPU's device layer: the state of an
 * encoder, finish, the copies between buffers and clearBuffer, the debug
 * groups, submit, and the same through the command stream.
 *
 * A submit that reaches the backend moves the serial of the null backend on, so
 * a serial that did not move means the backend was not called.
 */

#include "browser-webgpu-device-test.h"

#include "webgpu/client.h"
#include "webgpu/command.h"
#include "webgpu/encoder.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most scenarios the failure of allocations is run through before the test gives up. */
#define SWEEP_MOST	2000

/* The largest number a page's offset can be. */
#define HUGE_OFFSET	9007199254740992ULL

/* One copy or clear of the boundary checks, and the words of its refusal (NULL when it is allowed). */
struct copy_case {
	uint64_t source_offset;
	uint64_t target_offset;
	uint64_t size;
	int has_size;
	const char *refusal;
};

/* The fixture of the checks; it is large, so it does not sit on the stack. */
static struct test_fixture fixture;

static struct webgpu_device *open_device(uint64_t token);
static struct webgpu_buffer *make_buffer(struct webgpu_device *device, uint64_t size, uint32_t usage);
static struct webgpu_encoder *make_encoder(struct webgpu_device *device);
static struct webgpu_commands *finish(struct webgpu_encoder *encoder);
static void release(struct webgpu_object *object);
static int errors_are(size_t count, const char *text);
static int submitted(uint64_t serial);
static void check_copy_ranges(void);
static void check_copy_refusals(void);
static void check_clear_ranges(void);
static void check_states(void);
static void check_groups(void);
static void check_lost(void);
static void check_submit(void);
static void check_submit_resources(void);
static void check_submit_failures(void);
static void check_holds(void);
static void check_stream(void);
static void check_encoder_memory(void);
static void run_encoder_scenario(void);
static void stream_flush(void *context, struct webgpu_chunk *chunks, int failed);

/*
 * Runs the checks of the encoders.
 */
void
test_encoder_cases(
	void)
{
	/* Each rule in turn. */
	check_copy_ranges();
	check_copy_refusals();
	check_clear_ranges();
	check_states();
	check_groups();
	check_lost();
	check_submit();
	check_submit_resources();
	check_submit_failures();
	check_holds();
	check_stream();
	check_encoder_memory();
}

/* Prepares a session with one open device of a token and no replies kept. */
static struct webgpu_device *
open_device(
	uint64_t token)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_device *device;

	/* A second device of a session is opened without a new session. */
	object = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (object == NULL)
		return NULL;

	device = (struct webgpu_device *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	webgpu_device_open(&fixture.session, device, token, token, &descriptor);
	test_forget_replies(&fixture);
	return device;
}

/* Makes a buffer of a device. */
static struct webgpu_buffer *
make_buffer(
	struct webgpu_device *device,
	uint64_t size,
	uint32_t usage)
{
	struct webgpu_buffer_descriptor descriptor;
	struct webgpu_object *object;
	struct webgpu_buffer *buffer;

	object = webgpu_object_make(WEBGPU_KIND_BUFFER);
	if (object == NULL)
		return NULL;

	buffer = (struct webgpu_buffer *)object;
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = size;
	descriptor.usage = usage;
	webgpu_buffer_create(device, buffer, &descriptor);
	return buffer;
}

/* Makes a command encoder of a device. */
static struct webgpu_encoder *
make_encoder(
	struct webgpu_device *device)
{
	struct webgpu_object *object;
	struct webgpu_encoder *encoder;

	object = webgpu_object_make(WEBGPU_KIND_ENCODER);
	if (object == NULL)
		return NULL;

	encoder = (struct webgpu_encoder *)object;
	webgpu_encoder_create(device, encoder, NULL);
	return encoder;
}

/* Finishes an encoder into a new command buffer. */
static struct webgpu_commands *
finish(
	struct webgpu_encoder *encoder)
{
	struct webgpu_object *object;
	struct webgpu_commands *commands;

	object = webgpu_object_make(WEBGPU_KIND_COMMANDS);
	if (object == NULL)
		return NULL;

	commands = (struct webgpu_commands *)object;
	webgpu_encoder_finish(encoder, commands, NULL);
	return commands;
}

/* Releases the page's hold of an object. */
static void
release(
	struct webgpu_object *object)
{
	webgpu_object_release(object);
}

/* Tells whether there are exactly count validation errors, each with text in its message; forgets them. */
static int
errors_are(
	size_t count,
	const char *text)
{
	const struct webgpu_reply *reply;
	size_t index;
	int is;

	is = 1;
	if (fixture.reply_count != count)
		is = 0;

	for (index = 0; is != 0 && index < count; index++) {
		reply = &fixture.replies[index];
		if (reply->kind != WEBGPU_REPLY_ERROR || reply->error != WEBGPU_ERROR_VALIDATION)
			is = 0;
		else if (text != NULL && (reply->text == NULL || strstr(reply->text, text) == NULL))
			is = 0;
	}

	test_forget_replies(&fixture);
	return is;
}

/* Tells whether the backend has run exactly serial submits. */
static int
submitted(
	uint64_t serial)
{
	/* The null backend moves its serial on by one at each submit. */
	if (fixture.null.serial != serial)
		return 0;

	return 1;
}

/* The boundaries of the offsets and the size of copyBufferToBuffer, between two buffers of 64 bytes. */
static void
check_copy_ranges(
	void)
{
	static const struct copy_case cases[] = {
		{0, 0, 64, 1, NULL},
		{4, 0, 60, 1, NULL},
		{0, 4, 60, 1, NULL},
		{64, 64, 0, 1, NULL},
		{0, 0, 6, 1, "size is not a multiple of 4"},
		{2, 0, 8, 1, "sourceOffset is not a multiple of 4"},
		{0, 2, 8, 1, "destinationOffset is not a multiple of 4"},
		{4, 0, 64, 1, "outside the source"},
		{0, 4, 64, 1, "outside the destination"},
		{68, 0, 0, 1, "outside the source"},
		{0, 68, 0, 1, "outside the destination"},
		{HUGE_OFFSET, 0, 4, 1, "outside the source"},
		{0, HUGE_OFFSET, 4, 1, "outside the destination"},
		{4, 0, HUGE_OFFSET, 1, "outside the source"},
		{0, 0, HUGE_OFFSET, 1, "outside the source"},
		{16, 0, 0, 0, NULL},
		{64, 0, 0, 0, NULL},
		{68, 0, 0, 0, "outside the source"},
		{0, 16, 0, 0, "outside the destination"}
	};
	struct webgpu_device *device;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;
	const struct copy_case *item;
	const struct webgpu_step *step;
	size_t index;
	size_t expected;
	int is;

	test_open(&fixture);
	device = open_device(1);
	source = make_buffer(device, 64, WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(device, 64, WEBGPU_BUFFER_COPY_DST);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		item = &cases[index];
		encoder = make_encoder(device);
		webgpu_encoder_copy_buffer(encoder, source, item->source_offset, target, item->target_offset, item->size, item->has_size);
		test_check("a refused copy raises nothing before finish", fixture.reply_count == 0);
		commands = finish(encoder);
		if (item->refusal == NULL) {
			test_check("an allowed copy raises nothing", errors_are(0, NULL) != 0);
			test_check("an allowed copy finishes", commands->object.invalid == 0);

			/* A copy of nothing is not recorded; a size left out is the rest of the source. */
			expected = 1;
			if (item->has_size != 0 && item->size == 0)
				expected = 0;
			if (item->has_size == 0 && item->source_offset == 64)
				expected = 0;
			test_check("the steps of a copy", commands->steps.steps.count == expected);
			if (commands->steps.steps.count == 1) {
				step = wb_vector_at(&commands->steps.steps, 0);
				is = 1;
				if (step->kind != WEBGPU_STEP_COPY_BUFFER || step->u.copy.source_offset != item->source_offset)
					is = 0;
				if (item->has_size == 0 && step->u.copy.size != 64U - item->source_offset)
					is = 0;
				test_check("the step holds the copy", is != 0);
			}
		} else {
			test_check(item->refusal, errors_are(1, item->refusal) != 0);
			test_check("a refused copy gives an invalid command buffer", commands->object.invalid != 0);
		}

		release(&commands->object);
		release(&encoder->recorder.object);
	}

	release(&source->object);
	release(&target->object);
	release(&device->object);
	test_close(&fixture);
}

/* The usages, the two buffers being one, and buffers of another device. */
static void
check_copy_refusals(
	void)
{
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	struct webgpu_buffer *both;
	struct webgpu_buffer *foreign;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;

	test_open(&fixture);
	device = open_device(1);
	other = open_device(2);
	source = make_buffer(device, 16, WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(device, 16, WEBGPU_BUFFER_COPY_DST);
	both = make_buffer(device, 16, WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST);
	foreign = make_buffer(other, 16, WEBGPU_BUFFER_COPY_SRC | WEBGPU_BUFFER_COPY_DST);
	test_forget_replies(&fixture);

	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, target, 0, both, 0, 4, 1);
	commands = finish(encoder);
	test_check("a source without COPY_SRC", errors_are(1, "no COPY_SRC") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, both, 0, source, 0, 4, 1);
	commands = finish(encoder);
	test_check("a destination without COPY_DST", errors_are(1, "no COPY_DST") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, both, 0, both, 8, 4, 1);
	commands = finish(encoder);
	test_check("a copy into itself", errors_are(1, "same buffer") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, foreign, 0, target, 0, 4, 1);
	commands = finish(encoder);
	test_check("a source of another device", errors_are(1, "source cannot be used") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, source, 0, foreign, 0, 4, 1);
	commands = finish(encoder);
	test_check("a destination of another device", errors_are(1, "destination cannot be used") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	release(&source->object);
	release(&target->object);
	release(&both->object);
	release(&foreign->object);
	release(&device->object);
	release(&other->object);
	test_close(&fixture);
}

/* The boundaries of clearBuffer, on a buffer of 64 bytes; the source offset of a case is not used. */
static void
check_clear_ranges(
	void)
{
	static const struct copy_case cases[] = {
		{0, 0, 64, 1, NULL},
		{0, 60, 4, 1, NULL},
		{0, 64, 0, 1, NULL},
		{0, 16, 0, 0, NULL},
		{0, 64, 0, 0, NULL},
		{0, 2, 4, 1, "offset is not a multiple of 4"},
		{0, 0, 6, 1, "size is not a multiple of 4"},
		{0, 4, 64, 1, "outside the buffer"},
		{0, 68, 0, 0, "outside the buffer"},
		{0, HUGE_OFFSET, 4, 1, "outside the buffer"},
		{0, 4, HUGE_OFFSET, 1, "outside the buffer"}
	};
	struct webgpu_device *device;
	struct webgpu_buffer *target;
	struct webgpu_buffer *unwritten;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;
	const struct copy_case *item;
	const struct webgpu_step *step;
	size_t index;
	size_t expected;

	test_open(&fixture);
	device = open_device(1);
	target = make_buffer(device, 64, WEBGPU_BUFFER_COPY_DST);
	unwritten = make_buffer(device, 64, WEBGPU_BUFFER_COPY_SRC);
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		item = &cases[index];
		encoder = make_encoder(device);
		webgpu_encoder_clear_buffer(encoder, target, item->target_offset, item->size, item->has_size);
		commands = finish(encoder);
		if (item->refusal == NULL) {
			test_check("an allowed clear raises nothing", errors_are(0, NULL) != 0);
			expected = 1;
			if (item->has_size != 0 && item->size == 0)
				expected = 0;
			if (item->has_size == 0 && item->target_offset == 64)
				expected = 0;
			test_check("the steps of a clear", commands->steps.steps.count == expected);
			if (commands->steps.steps.count == 1 && item->has_size == 0) {
				step = wb_vector_at(&commands->steps.steps, 0);
				test_check("a clear without a size goes to the end", step->u.clear.size == 64U - item->target_offset);
			}
		} else {
			test_check(item->refusal, errors_are(1, item->refusal) != 0);
		}

		release(&commands->object);
		release(&encoder->recorder.object);
	}

	encoder = make_encoder(device);
	webgpu_encoder_clear_buffer(encoder, unwritten, 0, 4, 1);
	commands = finish(encoder);
	test_check("a clear without COPY_DST", errors_are(1, "no COPY_DST") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	release(&target->object);
	release(&unwritten->object);
	release(&device->object);
	test_close(&fixture);
}

/* The first mistake, commands after the end, a second finish and a locked encoder. */
static void
check_states(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;
	struct webgpu_commands *second;

	test_open(&fixture);
	device = open_device(1);
	source = make_buffer(device, 16, WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(device, 16, WEBGPU_BUFFER_COPY_DST);

	/* Two mistakes give one error, which says the first. */
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 6, 1);
	webgpu_encoder_copy_buffer(encoder, source, 2, target, 0, 4, 1);
	webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 4, 1);
	test_check("a broken encoder records nothing more", encoder->steps.steps.count == 0);
	commands = finish(encoder);
	test_check("two mistakes, one error with the first", errors_are(1, "size is not a multiple of 4") != 0);
	test_check("the command buffer is invalid", commands->object.invalid != 0);

	/* A command after the end raises at once, even on a broken encoder. */
	webgpu_recorder_push_group(&encoder->recorder);
	test_check("a command after the end raises", errors_are(1, "after the end") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	/* A second finish of an encoder that was good raises too. */
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 4, 1);
	commands = finish(encoder);
	test_check("a good encoder finishes", errors_are(0, NULL) != 0 && commands->object.invalid == 0);
	webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 4, 1);
	test_check("a copy after the end raises", errors_are(1, "after the end") != 0);
	webgpu_encoder_clear_buffer(encoder, target, 0, 4, 1);
	test_check("a clear after the end raises", errors_are(1, "after the end") != 0);
	second = finish(encoder);
	test_check("a second finish raises", errors_are(1, "ended already") != 0);
	test_check("and gives an invalid command buffer", second->object.invalid != 0);
	release(&second->object);
	release(&commands->object);
	release(&encoder->recorder.object);

	/* A command while a pass is open breaks the encoder; finish reports it. */
	encoder = make_encoder(device);
	encoder->recorder.state = WEBGPU_RECORDER_LOCKED;
	webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 4, 1);
	test_check("a command on a locked encoder raises nothing at once", fixture.reply_count == 0);
	commands = finish(encoder);
	test_check("finish reports the command while a pass was open", errors_are(1, "while a pass is open") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	/* finish with a pass open and nothing else. */
	encoder = make_encoder(device);
	encoder->recorder.state = WEBGPU_RECORDER_LOCKED;
	commands = finish(encoder);
	test_check("finish of a locked encoder raises", errors_are(1, "a pass is still open") != 0);
	webgpu_recorder_marker(&encoder->recorder);
	test_check("finish ends even a locked encoder", errors_are(1, "after the end") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	release(&source->object);
	release(&target->object);
	release(&device->object);
	test_close(&fixture);
}

/* Debug groups that do not balance. */
static void
check_groups(
	void)
{
	struct webgpu_device *device;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;

	test_open(&fixture);
	device = open_device(1);

	encoder = make_encoder(device);
	webgpu_recorder_push_group(&encoder->recorder);
	webgpu_recorder_marker(&encoder->recorder);
	webgpu_recorder_push_group(&encoder->recorder);
	webgpu_recorder_pop_group(&encoder->recorder);
	webgpu_recorder_pop_group(&encoder->recorder);
	commands = finish(encoder);
	test_check("balanced groups finish", errors_are(0, NULL) != 0 && commands->object.invalid == 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	encoder = make_encoder(device);
	webgpu_recorder_push_group(&encoder->recorder);
	commands = finish(encoder);
	test_check("an open group stops finish", errors_are(1, "debug group is still open") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	encoder = make_encoder(device);
	webgpu_recorder_pop_group(&encoder->recorder);
	webgpu_recorder_push_group(&encoder->recorder);
	test_check("a pop of nothing raises nothing at once", fixture.reply_count == 0);
	commands = finish(encoder);
	test_check("a pop of nothing is the mistake", errors_are(1, "no debug group to close") != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	release(&device->object);
	test_close(&fixture);
}

/* A lost device raises nothing and runs nothing. */
static void
check_lost(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;
	struct webgpu_encoder *later;
	struct webgpu_commands *late;

	test_open(&fixture);
	device = open_device(1);
	source = make_buffer(device, 16, WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(device, 16, WEBGPU_BUFFER_COPY_DST);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 4, 1);
	commands = finish(encoder);
	webgpu_device_lose(device, 0, "gone");
	test_forget_replies(&fixture);

	webgpu_queue_submit(device, &commands, 1);
	test_check("a lost device submits nothing", submitted(0) != 0 && fixture.reply_count == 0);
	test_check("and uses the command buffer up", commands->object.invalid != 0);

	later = make_encoder(device);
	test_check("an encoder of a lost device is invalid", later->recorder.object.invalid != 0);
	webgpu_encoder_copy_buffer(later, source, 0, target, 0, 6, 1);
	late = finish(later);
	test_check("a lost device raises nothing", fixture.reply_count == 0 && late->object.invalid != 0);

	release(&late->object);
	release(&later->recorder.object);
	release(&commands->object);
	release(&encoder->recorder.object);
	release(&source->object);
	release(&target->object);
	release(&device->object);
	test_close(&fixture);
}

/* The rules of submit that are about the command buffers. */
static void
check_submit(
	void)
{
	struct webgpu_device *device;
	struct webgpu_device *other;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	struct webgpu_encoder *encoders[4];
	struct webgpu_commands *commands[4];
	struct webgpu_commands *pair[2];
	size_t index;

	test_open(&fixture);
	device = open_device(1);
	other = open_device(2);
	source = make_buffer(device, 16, WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(device, 16, WEBGPU_BUFFER_COPY_DST);

	/* An empty submit calls nothing. */
	webgpu_queue_submit(device, NULL, 0);
	test_check("an empty submit is allowed", errors_are(0, NULL) != 0 && submitted(0) != 0);

	for (index = 0; index < 4; index++) {
		encoders[index] = make_encoder(device);
		webgpu_encoder_copy_buffer(encoders[index], source, 0, target, 0, 16, 1);
		commands[index] = finish(encoders[index]);
	}

	/* The same one twice. */
	pair[0] = commands[0];
	pair[1] = commands[0];
	webgpu_queue_submit(device, pair, 2);
	test_check("a command buffer listed twice", errors_are(1, "listed twice") != 0 && submitted(0) != 0);
	test_check("is used up", commands[0]->object.invalid != 0);

	/* Two good ones run, and are used up. */
	pair[0] = commands[1];
	pair[1] = commands[2];
	webgpu_queue_submit(device, pair, 2);
	test_check("two command buffers run", errors_are(0, NULL) != 0 && submitted(1) != 0);
	test_check("and are used up", commands[1]->object.invalid != 0 && commands[2]->object.invalid != 0);

	webgpu_queue_submit(device, &commands[1], 1);
	test_check("one submitted before is refused", errors_are(1, "submitted already") != 0 && submitted(1) != 0);

	/* A good one with one that was used up: nothing runs and the good one goes too. */
	pair[0] = commands[3];
	pair[1] = commands[2];
	webgpu_queue_submit(device, pair, 2);
	test_check("one invalid one refuses them all", errors_are(1, "invalid") != 0 && submitted(1) != 0);
	test_check("and uses the good one up", commands[3]->object.invalid != 0);
	webgpu_queue_submit(device, &commands[3], 1);
	test_check("which cannot be submitted after", errors_are(1, "submitted already") != 0 && submitted(1) != 0);

	for (index = 0; index < 4; index++) {
		release(&commands[index]->object);
		release(&encoders[index]->recorder.object);
	}

	/* One of another device. */
	encoders[0] = make_encoder(device);
	commands[0] = finish(encoders[0]);
	webgpu_queue_submit(other, &commands[0], 1);
	test_check("a command buffer of another device", fixture.reply_count == 1 && fixture.replies[0].token == 2 && submitted(1) != 0);
	test_forget_replies(&fixture);
	release(&commands[0]->object);
	release(&encoders[0]->recorder.object);

	release(&source->object);
	release(&target->object);
	release(&device->object);
	release(&other->object);
	test_close(&fixture);
}

/* The rules of submit that are about what the commands use: a mapped, a pending and a destroyed buffer. */
static void
check_submit_resources(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;

	test_open(&fixture);
	device = open_device(1);
	source = make_buffer(device, 16, WEBGPU_BUFFER_MAP_WRITE | WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(device, 16, WEBGPU_BUFFER_COPY_DST);

	/* A mapping refuses the submit, and an unmapped buffer lets the next one through. */
	webgpu_buffer_map(source, WEBGPU_MAP_WRITE, 0, 16, 10);
	test_forget_replies(&fixture);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 16, 1);
	commands = finish(encoder);
	test_check("a mapped buffer can be recorded", errors_are(0, NULL) != 0);
	webgpu_queue_submit(device, &commands, 1);
	test_check("a mapped source refuses the submit", errors_are(1, "mapped") != 0 && submitted(0) != 0);
	test_check("and uses the command buffer up", commands->object.invalid != 0);
	release(&commands->object);
	release(&encoder->recorder.object);
	webgpu_buffer_unmap(source, 0, NULL, 16);

	/* A map that waits refuses it too. */
	null_backend.submit(&fixture.null, NULL, 0);
	webgpu_buffer_map(source, WEBGPU_MAP_WRITE, 0, 16, 11);
	test_forget_replies(&fixture);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 16, 1);
	commands = finish(encoder);
	webgpu_queue_submit(device, &commands, 1);
	test_check("a pending map refuses the submit", errors_are(1, "waiting for a map") != 0 && submitted(1) != 0);
	release(&commands->object);
	release(&encoder->recorder.object);
	webgpu_buffer_unmap(source, 0, NULL, 16);

	/* A destroyed destination refuses it, and so does one destroyed after recording. */
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 16, 1);
	commands = finish(encoder);
	webgpu_buffer_destroy(target);
	webgpu_queue_submit(device, &commands, 1);
	test_check("a destroyed destination refuses the submit", errors_are(1, "destroyed") != 0 && submitted(1) != 0);
	release(&commands->object);
	release(&encoder->recorder.object);

	release(&source->object);
	release(&target->object);
	release(&device->object);
	test_close(&fixture);
}

/* What the backend reports: out of memory, an internal error and a lost GPU. */
static void
check_submit_failures(
	void)
{
	static const int errors[] = {ENOMEM, ENOTSUP, EIO};
	struct webgpu_device *device;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;
	const struct webgpu_reply *reply;
	size_t index;

	for (index = 0; index < 3; index++) {
		test_open(&fixture);
		device = open_device(1);
		encoder = make_encoder(device);
		commands = finish(encoder);
		test_forget_replies(&fixture);
		null_fail(&fixture.null, NULL_SUBMIT, 1, errors[index]);
		webgpu_queue_submit(device, &commands, 1);
		reply = &fixture.replies[0];
		if (errors[index] == ENOMEM)
			test_check("submit: out of memory", fixture.reply_count == 1 && reply->error == WEBGPU_ERROR_MEMORY);
		if (errors[index] == ENOTSUP)
			test_check("submit: an internal error", fixture.reply_count == 1 && reply->error == WEBGPU_ERROR_INTERNAL);
		if (errors[index] == EIO)
			test_check("submit: the session is lost", fixture.reply_count == 1 && reply->kind == WEBGPU_REPLY_LOST && fixture.session.lost == 1);
		release(&commands->object);
		release(&encoder->recorder.object);
		release(&device->object);
		test_close(&fixture);
	}
}

/* The list holds what it uses after the page let go, each object once. */
static void
check_holds(
	void)
{
	struct webgpu_device *device;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;

	test_open(&fixture);
	device = open_device(1);
	source = make_buffer(device, 16, WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(device, 16, WEBGPU_BUFFER_COPY_DST);
	encoder = make_encoder(device);
	webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 8, 1);
	webgpu_encoder_copy_buffer(encoder, source, 8, target, 8, 8, 1);
	webgpu_encoder_clear_buffer(encoder, target, 0, 16, 1);
	commands = finish(encoder);
	test_check("each buffer is held once by a list", commands->steps.used.count == 2 && source->object.holds == 2 && target->object.holds == 2);
	test_check("finish leaves the encoder an empty list", encoder->steps.used.count == 0 && encoder->steps.steps.count == 0);

	release(&encoder->recorder.object);
	release(&source->object);
	release(&target->object);
	webgpu_queue_submit(device, &commands, 1);
	test_check("the submit still has the buffers", errors_are(0, NULL) != 0 && submitted(1) != 0);

	release(&commands->object);
	release(&device->object);
	test_close(&fixture);
}

/* The same commands through the stream and the dispatch. */
static void
check_stream(
	void)
{
	struct webgpu_client client;
	struct webgpu_device *device;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;
	struct webgpu_command_encoder make;
	struct webgpu_command_debug debug;
	struct webgpu_command_copy_buffer copy;
	struct webgpu_command_clear_buffer clear;
	struct webgpu_command_finish end;
	struct webgpu_command_submit submit;
	struct webgpu_tail tail;
	struct webgpu_commands *handles[1];
	char label[WEBGPU_CLIENT_LABEL_ROOM];
	int error;

	test_open(&fixture);
	device = open_device(1);
	source = make_buffer(device, 16, WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(device, 16, WEBGPU_BUFFER_COPY_DST);
	encoder = (struct webgpu_encoder *)webgpu_object_make(WEBGPU_KIND_ENCODER);
	commands = (struct webgpu_commands *)webgpu_object_make(WEBGPU_KIND_COMMANDS);
	webgpu_client_init(&client, stream_flush, &fixture);

	memset(&make, 0, sizeof(make));
	make.device = device;
	make.encoder = encoder;
	webgpu_client_label_tail(&tail, "stream", label, (uint32_t)offsetof(struct webgpu_command_encoder, label));
	error = webgpu_client_put(&client, WEBGPU_OP_ENCODER, &make, sizeof(make), &tail, 1);
	test_check("createCommandEncoder is queued", error == 0);

	memset(&debug, 0, sizeof(debug));
	debug.recorder = &encoder->recorder;
	webgpu_client_put(&client, WEBGPU_OP_DEBUG_PUSH, &debug, sizeof(debug), NULL, 0);
	webgpu_client_put(&client, WEBGPU_OP_DEBUG_MARKER, &debug, sizeof(debug), NULL, 0);
	webgpu_client_put(&client, WEBGPU_OP_DEBUG_POP, &debug, sizeof(debug), NULL, 0);

	memset(&copy, 0, sizeof(copy));
	copy.encoder = encoder;
	copy.source = source;
	copy.target = target;
	copy.size = 16;
	copy.has_size = 1;
	webgpu_client_put(&client, WEBGPU_OP_COPY_BUFFER, &copy, sizeof(copy), NULL, 0);

	memset(&clear, 0, sizeof(clear));
	clear.encoder = encoder;
	clear.target = target;
	clear.offset = 4;
	webgpu_client_put(&client, WEBGPU_OP_CLEAR_BUFFER, &clear, sizeof(clear), NULL, 0);

	memset(&end, 0, sizeof(end));
	end.encoder = encoder;
	end.commands = commands;
	webgpu_client_put(&client, WEBGPU_OP_ENCODER_FINISH, &end, sizeof(end), NULL, 0);

	/* The handles of a submit are a tail; a submit is handed on at once. */
	handles[0] = commands;
	memset(&submit, 0, sizeof(submit));
	submit.device = device;
	submit.count = 1;
	tail.bytes = handles;
	tail.size = sizeof(handles);
	tail.place = (uint32_t)offsetof(struct webgpu_command_submit, commands);
	webgpu_client_put(&client, WEBGPU_OP_SUBMIT, &submit, sizeof(submit), &tail, 1);
	test_check("the stream ran the commands and the submit", errors_are(0, NULL) != 0 && submitted(1) != 0);
	test_check("the steps of the stream", commands->steps.steps.count == 2 && commands->object.invalid != 0);
	test_check("the label came along", encoder->recorder.object.label != NULL && strcmp(encoder->recorder.object.label, "stream") == 0);

	webgpu_client_release_object(&client, &commands->object);
	webgpu_client_release_object(&client, &encoder->recorder.object);
	webgpu_client_flush(&client);
	webgpu_client_finish(&client);
	release(&source->object);
	release(&target->object);
	release(&device->object);
	test_close(&fixture);
}

/* Runs the chunks of the stream on the spot. */
static void
stream_flush(
	void *context,
	struct webgpu_chunk *chunks,
	int failed)
{
	struct test_fixture *run;
	struct webgpu_chunk *next;

	run = context;
	for (; chunks != NULL; chunks = next) {
		next = chunks->next;
		webgpu_dispatch(&run->session, chunks);
	}

	if (failed != 0)
		webgpu_session_lose(&run->session, "the client failed");
}

/* Fails each allocation in turn through a whole recording and submit; nothing may leak or crash. */
static void
check_encoder_memory(
	void)
{
	long countdown;
	int pending;

	for (countdown = 1; countdown < SWEEP_MOST; countdown++) {
		test_open(&fixture);
		test_allocation_fail(countdown);
		run_encoder_scenario();
		pending = test_allocation_pending();
		test_allocation_fail(0);
		test_close(&fixture);
		if (pending != 0)
			return;
	}

	test_check("the encoder sweep reaches its end", 0);
}

/* Records, finishes and submits; every step may fail for want of memory. */
static void
run_encoder_scenario(
	void)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_device *device;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;

	device = (struct webgpu_device *)webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (device == NULL)
		return;

	memset(&descriptor, 0, sizeof(descriptor));
	webgpu_device_open(&fixture.session, device, 1, 100, &descriptor);
	source = make_buffer(device, 16, WEBGPU_BUFFER_COPY_SRC);
	target = make_buffer(device, 16, WEBGPU_BUFFER_COPY_DST);
	encoder = make_encoder(device);
	commands = NULL;
	if (encoder != NULL) {
		if (source != NULL && target != NULL) {
			webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 16, 1);
			webgpu_encoder_clear_buffer(encoder, target, 0, 4, 1);
		}

		/* A mistake's message is another allocation. */
		if (source != NULL)
			webgpu_encoder_clear_buffer(encoder, source, 0, 4, 1);
		commands = finish(encoder);
	}

	if (commands != NULL) {
		webgpu_queue_submit(device, &commands, 1);
		release(&commands->object);
	}

	/* A good encoder submits after it. */
	if (encoder != NULL)
		release(&encoder->recorder.object);
	encoder = make_encoder(device);
	if (encoder != NULL) {
		if (source != NULL && target != NULL)
			webgpu_encoder_copy_buffer(encoder, source, 0, target, 0, 16, 1);
		commands = finish(encoder);
		if (commands != NULL) {
			webgpu_queue_submit(device, &commands, 1);
			release(&commands->object);
		}

		release(&encoder->recorder.object);
	}

	if (source != NULL)
		release(&source->object);
	if (target != NULL)
		release(&target->object);
	release(&device->object);
}
