/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Command encoders and what every recorder shares: the state of a recorder,
 * the first mistake it keeps, its debug groups, the list of commands with its
 * holds, and finish.
 *
 * A recorder is invalid once a command broke a rule.  Commands on it are still
 * checked for its state, so that one after its end raises an error at once,
 * but their contents are not looked at.
 */

#include "webgpu/encoder.h"

#include "webgpu/render-pass.h"

#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room past the kept length of a mistake, so that the cut of an over-long one falls inside what was formatted. */
#define WEBGPU_MISTAKE_SPARE	8U

static const char *webgpu_encoder_refusal(const struct webgpu_encoder *encoder);

/*
 * Tells whether a command on a recorder goes on: 1 for an open one that no
 * command has broken.  A locked recorder is broken by the command, and an
 * ended one raises a validation error at once.
 */
int
webgpu_recorder_open(
	struct webgpu_recorder *recorder)
{
	char name[WEBGPU_NAME_ROOM];

	/* A recorder that is not open refuses every command. */
	switch (recorder->state) {
	case WEBGPU_RECORDER_LOCKED:
		webgpu_recorder_fail(recorder, "a command is given while a pass is open");
		return 0;
	case WEBGPU_RECORDER_ENDED:
		webgpu_object_name(&recorder->object, name, sizeof(name));
		webgpu_report(recorder->object.device, WEBGPU_ERROR_VALIDATION, "%s: a command is given after the end", name);
		return 0;
	default:
		break;
	}

	/* A broken recorder records nothing more. */
	if (recorder->object.invalid != 0)
		return 0;

	/* Succeeded: the command goes on. */
	return 1;
}

/*
 * Breaks a recorder with a mistake.  Only the first one is kept, for finish to
 * report.
 */
void
webgpu_recorder_fail(
	struct webgpu_recorder *recorder,
	const char *format,
	...)
{
	char message[WEBGPU_ERROR_ROOM + WEBGPU_MISTAKE_SPARE];
	va_list arguments;

	/* A broken recorder has its mistake already. */
	if (recorder->object.invalid != 0)
		return;

	recorder->object.invalid = 1;

	/* Makes the message and keeps it; without memory finish says less. */
	va_start(arguments, format);
	vsnprintf(message, sizeof(message), format, arguments);
	va_end(arguments);
	recorder->mistake = webgpu_text_copy(message, WEBGPU_ERROR_ROOM - 1U);
}

/*
 * Opens a debug group of a recorder.
 */
void
webgpu_recorder_push_group(
	struct webgpu_recorder *recorder)
{
	int open;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(recorder);
	if (open == 0)
		return;

	/* The count cannot go past what it holds. */
	if (recorder->groups == UINT32_MAX) {
		webgpu_recorder_fail(recorder, "pushDebugGroup: too many debug groups");
		return;
	}

	/* Only the count is kept; the label has no effect. */
	recorder->groups++;
}

/*
 * Closes the debug group opened last.
 */
void
webgpu_recorder_pop_group(
	struct webgpu_recorder *recorder)
{
	int open;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(recorder);
	if (open == 0)
		return;

	/* There must be a group to close. */
	if (recorder->groups == 0) {
		webgpu_recorder_fail(recorder, "popDebugGroup: there is no debug group to close");
		return;
	}

	recorder->groups--;
}

/*
 * Takes a debug marker, which changes nothing but can be refused by the state
 * of the recorder.
 */
void
webgpu_recorder_marker(
	struct webgpu_recorder *recorder)
{
	/* The check raises what a marker on a recorder that is not open raises. */
	webgpu_recorder_open(recorder);
}

/*
 * Prepares an empty list of commands of the object with a number.
 */
void
webgpu_steps_init(
	struct webgpu_steps *steps,
	uint64_t id)
{
	/* Nothing is recorded and nothing is held. */
	steps->id = id;
	wb_vector_init(&steps->steps, sizeof(struct webgpu_step));
	wb_vector_init(&steps->used, sizeof(struct webgpu_object *));
	wb_vector_init(&steps->words, sizeof(uint32_t));
}

/*
 * Frees a list of commands and gives up its holds.  A zeroed list is empty.
 */
void
webgpu_steps_release(
	struct webgpu_steps *steps)
{
	struct webgpu_object **held;
	struct webgpu_step *step;
	size_t index;

	/* A render pass's record is its step's. */
	for (index = 0; index < steps->steps.count; index++) {
		step = wb_vector_at(&steps->steps, index);
		if (step->kind == WEBGPU_STEP_BEGIN_RENDER)
			webgpu_pass_record_free(step->u.begin_render.record);
	}

	/* Gives up the hold of each object the list named. */
	for (index = 0; index < steps->used.count; index++) {
		held = wb_vector_at(&steps->used, index);
		webgpu_object_release(*held);
	}

	/* Frees the storage of the list. */
	wb_vector_release(&steps->used);
	wb_vector_release(&steps->steps);
	wb_vector_release(&steps->words);
}

/*
 * Frees what a render pass draws into, with the scope its end gave it; NULL is
 * nothing.
 */
void
webgpu_pass_record_free(
	struct webgpu_pass_record *record)
{
	if (record == NULL)
		return;

	/* The views of the record are held by the list, not by the record. */
	webgpu_scope_free(record->scope);
	free(record);
}

/*
 * Notes that the commands of a list use an object, and takes a hold of it.  An
 * object the list named last is not noted again.  0, or ENOMEM.
 */
int
webgpu_steps_use(
	struct webgpu_steps *steps,
	struct webgpu_object *object)
{
	int error;

	/*
	 * The mark tells the list that named the object last, so two lists used in turn may
	 * note it twice; that only holds it twice.
	 */
	if (object->used_by == steps->id)
		return 0;

	/* Notes it, and keeps it for as long as the list. */
	error = wb_vector_push(&steps->used, &object);
	if (error != 0)
		return error;

	webgpu_object_hold(object);
	object->used_by = steps->id;

	/* Succeeded: the list holds the object. */
	return 0;
}

/*
 * Appends one command to a list.  0, or ENOMEM.
 */
int
webgpu_steps_add(
	struct webgpu_steps *steps,
	const struct webgpu_step *step)
{
	int error;

	/* The list keeps the commands in the order they are given. */
	error = wb_vector_push(&steps->steps, step);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Makes the command encoder of a handle the page made, as createCommandEncoder
 * does.  One of a lost device is invalid and raises nothing.
 */
void
webgpu_encoder_create(
	struct webgpu_device *device,
	struct webgpu_encoder *encoder,
	const char *label)
{
	assert(encoder->recorder.object.kind == WEBGPU_KIND_ENCODER);

	/* The encoder holds its device and has its number. */
	webgpu_object_begin(&encoder->recorder.object, device, label);

	/* It starts open, with an empty list. */
	encoder->recorder.state = WEBGPU_RECORDER_OPEN;
	webgpu_steps_init(&encoder->steps, encoder->recorder.object.id);

	/* A lost device makes only invalid objects. */
	if (device->lost != 0)
		encoder->recorder.object.invalid = 1;
}

/*
 * Ends an encoder and makes the command buffer of a handle the page made.
 *
 * An encoder that is broken, not open, or has a debug group open raises one
 * validation error and gives an invalid command buffer.  Either way the encoder
 * is ended afterwards.
 */
void
webgpu_encoder_finish(
	struct webgpu_encoder *encoder,
	struct webgpu_commands *commands,
	const char *label)
{
	struct webgpu_device *device;
	const char *refusal;
	char name[WEBGPU_NAME_ROOM];

	assert(commands->object.kind == WEBGPU_KIND_COMMANDS);

	/* The command buffer is an object of the encoder's device, even when it is refused. */
	device = encoder->recorder.object.device;
	webgpu_object_begin(&commands->object, device, label);

	/* What the rules of finish see is the encoder as it was before it ends. */
	refusal = webgpu_encoder_refusal(encoder);
	encoder->recorder.state = WEBGPU_RECORDER_ENDED;
	if (refusal != NULL) {
		commands->object.invalid = 1;
		webgpu_object_name(&encoder->recorder.object, name, sizeof(name));
		webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s: %s", name, refusal);
		return;
	}

	/* The list and its holds are the command buffer's now; the encoder keeps an empty one. */
	commands->steps = encoder->steps;
	webgpu_steps_init(&encoder->steps, encoder->recorder.object.id);
}

/*
 * Releases what an encoder owns at its last hold.
 */
void
webgpu_encoder_free(
	struct webgpu_object *object)
{
	struct webgpu_encoder *encoder;

	/* The object is the first member of the recorder, which is the first of the encoder. */
	encoder = (struct webgpu_encoder *)object;

	/* The mistake it kept and the commands finish did not take. */
	free(encoder->recorder.mistake);
	webgpu_steps_release(&encoder->steps);
}

/*
 * Releases what a command buffer owns at its last hold.
 */
void
webgpu_commands_free(
	struct webgpu_object *object)
{
	struct webgpu_commands *commands;

	/* The object is the first member of its command buffer. */
	commands = (struct webgpu_commands *)object;

	/* The commands and what they use. */
	webgpu_steps_release(&commands->steps);
}

/* Tells why finish is refused; NULL when it is not. */
static const char *
webgpu_encoder_refusal(
	const struct webgpu_encoder *encoder)
{
	/* A broken encoder says what broke it. */
	if (encoder->recorder.object.invalid != 0) {
		if (encoder->recorder.mistake != NULL)
			return encoder->recorder.mistake;

		return "the encoder is invalid";
	}

	/* Only an open encoder can end. */
	if (encoder->recorder.state == WEBGPU_RECORDER_ENDED)
		return "finish: the encoder has ended already";
	if (encoder->recorder.state == WEBGPU_RECORDER_LOCKED)
		return "finish: a pass is still open";

	/* Every debug group is closed. */
	if (encoder->recorder.groups != 0)
		return "finish: a debug group is still open";

	/* The encoder can be finished. */
	return NULL;
}
