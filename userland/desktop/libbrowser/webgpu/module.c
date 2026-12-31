/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * createShaderModule and getCompilationInfo: the job that reads, checks and
 * validates a source, the waiting for it, its errors and messages, and the
 * entry points of a module.
 */

#include "webgpu/module.h"

#include "base/job.h"
#include "webgpu/session.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of a message of the reader that names a directive. */
#define WEBGPU_MODULE_NAME_MOST		64U

/*
 * The reading of one module: the source, what the three stages make of it and
 * the messages a page is told.  The job owns it all.  It is made with the
 * module, filled in by the job alone, read by the device's thread after it has
 * waited, and freed by the job's free function.
 */
struct webgpu_reading {
	struct wb_job job;
	char *source;			/* owned; freed once the job has read it */
	size_t length;
	struct wgsl_module *tree;
	struct wgsl_checked *checked;
	struct wgsl_validated *validated;
	struct webgpu_message *messages;	/* the messages, with their texts after them */
	size_t size;			/* of the messages and their texts */
	uint32_t count;
	int status;			/* 0, EINVAL for a shader-creation error, or ENOMEM */
};

static void webgpu_module_read(struct wb_job *job);
static void webgpu_module_reading_free(struct wb_job *job);
static int webgpu_module_compile(struct webgpu_reading *reading, struct wgsl_error *error);
static int webgpu_module_extensions(const struct wgsl_module *tree, struct wgsl_error *error);
static int webgpu_module_messages(struct webgpu_reading *reading, const struct wgsl_error *error);
static void webgpu_module_message(struct webgpu_reading *reading, size_t *used, enum webgpu_message_type type, uint32_t offset, uint32_t length, const char *text);
static void webgpu_module_take(struct webgpu_module *module);
static void webgpu_module_refuse(struct webgpu_module *module);
static void webgpu_module_refuse_source(struct webgpu_module *module, int error, const char *why);

/*
 * createShaderModule: the module takes over the source, which is from malloc
 * (NULL when the length is 0), whether it can be made or not, and hands its
 * reading to the parse threads.  An error of the source is raised later, by
 * webgpu_session_settle.
 */
void
webgpu_module_create(
	struct webgpu_device *device,
	struct webgpu_module *module,
	char *source,
	size_t length,
	const char *label)
{
	struct webgpu_session *session;
	struct webgpu_reading *reading;
	int error;

	assert(module->object.kind == WEBGPU_KIND_MODULE);

	/* The module holds its device and has its number, even when it is refused. */
	webgpu_object_begin(&module->object, device, label);
	session = device->session;

	/* A lost device makes only invalid objects and reads nothing. */
	if (device->lost != 0) {
		module->object.invalid = 1;
		free(source);
		return;
	}

	/* A source too long to be read is refused at once, after what came before it. */
	if (length > WEBGPU_MODULE_SOURCE_MOST) {
		free(source);
		webgpu_module_refuse_source(module, ENOTSUP, "the shader source is longer than 16777216 bytes");
		return;
	}

	/* The reading, which takes the source. */
	reading = calloc(1U, sizeof(*reading));
	if (reading == NULL) {
		free(source);
		webgpu_module_refuse_source(module, ENOMEM, "out of memory");
		return;
	}

	reading->job.work = webgpu_module_read;
	reading->job.free = webgpu_module_reading_free;
	reading->source = source;
	reading->length = length;
	module->reading = reading;

	/* The parse threads read it; without them this thread does it now. */
	error = wb_job_queue(&reading->job);
	if (error == 0) {
		module->queued = 1;
	} else {
		webgpu_module_read(&reading->job);
	}

	/* The module waits its turn, and is held until it is looked at. */
	error = wb_vector_push(&session->modules, &module);
	if (error != 0) {
		/* Without room to remember it, it is looked at now, after those before it. */
		webgpu_session_settle(session);
		webgpu_module_ready(module);
		return;
	}

	webgpu_object_hold(&module->object);
}

/*
 * Waits for every module of the session that has not been looked at, in the
 * order they were made, and raises the error of each.  The device's thread
 * calls it before anything that would raise an error after theirs.
 */
void
webgpu_session_settle(
	struct webgpu_session *session)
{
	struct webgpu_module **place;
	size_t index;

	/* Each in the order they were made. */
	for (index = 0; index < session->modules.count; index++) {
		place = wb_vector_at(&session->modules, index);
		webgpu_module_ready(*place);
		webgpu_object_release(&(*place)->object);
	}

	wb_vector_clear(&session->modules);
}

/*
 * Gives up the modules that have not been looked at, without waiting for them:
 * the session is ending.
 */
void
webgpu_session_unsettled_drop(
	struct webgpu_session *session)
{
	struct webgpu_module **place;
	size_t index;

	/* Each reading is dropped with the last hold of its module. */
	for (index = 0; index < session->modules.count; index++) {
		place = wb_vector_at(&session->modules, index);
		webgpu_object_release(&(*place)->object);
	}

	wb_vector_clear(&session->modules);
}

/*
 * Waits for the reading of a module if it has not been waited for yet, raising
 * its error then.  1 when the module is good.
 */
int
webgpu_module_ready(
	struct webgpu_module *module)
{
	/* The reading is waited for once. */
	if (module->waited == 0) {
		module->waited = 1;
		if (module->reading != NULL) {
			/* A job no thread has taken yet is run here. */
			if (module->queued != 0)
				wb_job_wait(&module->reading->job);

			webgpu_module_take(module);
		}
	}

	/* A module that was refused is never good. */
	if (module->object.invalid != 0)
		return 0;

	/* Succeeded: the module is good. */
	return 1;
}

/*
 * getCompilationInfo: answers the promise with an INFORMATION reply of the
 * messages of the module (see struct webgpu_message).  A lost device, or a
 * module that was never read, has none.
 */
void
webgpu_module_info(
	struct webgpu_module *module,
	uint64_t promise)
{
	struct webgpu_session *session;
	struct webgpu_reading *reading;
	struct webgpu_reply reply;

	/* The compilation is over before it is told. */
	webgpu_module_ready(module);
	session = module->object.device->session;
	reading = module->reading;

	/* The reply answers the promise. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = WEBGPU_REPLY_INFORMATION;
	reply.token = promise;

	/* A copy of the messages goes with it, which the page takes over. */
	if (module->object.device->lost == 0 && reading != NULL && reading->count > 0) {
		reply.data = malloc(reading->size);
		if (reply.data == NULL) {
			reply.error = WEBGPU_ERROR_MEMORY;
		} else {
			memcpy(reply.data, reading->messages, reading->size);
			reply.size = reading->size;
			reply.state = reading->count;
		}
	}

	webgpu_session_reply(session, &reply);
}

/*
 * The entry point of a stage: the one of the name (of length bytes), or when no
 * name is given the only one of the stage.  NULL with a sentence in text when
 * there is none, or the module is not good.
 */
const struct wgsl_entry *
webgpu_module_entry(
	struct webgpu_module *module,
	enum wgsl_shader stage,
	const char *name,
	size_t length,
	char *text,
	size_t room)
{
	const struct wgsl_validated *validated;
	const struct wgsl_module *tree;
	const struct wgsl_entry *entry;
	const struct wgsl_entry *found;
	const char *written;
	size_t written_length;
	size_t index;
	uint32_t matches;
	int good;
	int differs;

	/* Only a good module has entry points. */
	good = webgpu_module_ready(module);
	if (good == 0) {
		snprintf(text, room, "the shader module is invalid");
		return NULL;
	}

	validated = module->validated;
	tree = validated->checked->module;

	/* The entry points of the stage, and of those the one of the name. */
	found = NULL;
	matches = 0;
	for (index = 0; index < validated->entries.count; index++) {
		entry = wb_vector_at(&validated->entries, index);
		if (entry->shader != (uint32_t)stage)
			continue;

		/* Names are compared byte by byte, as WGSL does. */
		if (name != NULL) {
			written = wgsl_module_text(tree, tree->nodes[entry->function].token, &written_length);
			if (written_length != length)
				continue;

			differs = memcmp(written, name, length);
			if (differs != 0)
				continue;
		}

		found = entry;
		matches++;
	}

	/* A name picks its entry point; without one there must be just one. */
	if (matches != 1U) {
		if (name != NULL) {
			snprintf(text, room, "the shader module has no such entry point of the stage");
		} else if (matches == 0U) {
			snprintf(text, room, "the shader module has no entry point of the stage");
		} else {
			snprintf(text, room, "the shader module has several entry points of the stage, so one must be named");
		}

		return NULL;
	}

	/* Succeeded: the entry point. */
	return found;
}

/*
 * Releases what a module owns at its last hold.
 */
void
webgpu_module_free(
	struct webgpu_object *object)
{
	struct webgpu_module *module;

	/* The object is the first member of its module. */
	module = (struct webgpu_module *)object;

	/* A handle that was never read has nothing. */
	if (module->reading == NULL)
		return;

	/* A job in the queue's care is dropped there; a running one is freed when it ends. */
	if (module->queued != 0) {
		wb_job_drop(&module->reading->job);
		return;
	}

	webgpu_module_reading_free(&module->reading->job);
}

/* The work of the job: reads the source and keeps the result and the messages. */
static void
webgpu_module_read(
	struct wb_job *job)
{
	struct webgpu_reading *reading;
	struct wgsl_error error;
	int status;

	/* The job is the first member of its reading. */
	reading = (struct webgpu_reading *)job;

	/* The three stages of the source. */
	memset(&error, 0, sizeof(error));
	reading->status = webgpu_module_compile(reading, &error);

	/* The messages a page is told; without room for them the reading fails. */
	if (reading->status == 0 || reading->status == EINVAL) {
		status = webgpu_module_messages(reading, &error);
		if (status != 0)
			reading->status = status;
	}

	/* The tree keeps its own copy of the source. */
	free(reading->source);
	reading->source = NULL;
}

/* Frees a reading and all it holds. */
static void
webgpu_module_reading_free(
	struct wb_job *job)
{
	struct webgpu_reading *reading;

	/* The job is the first member of its reading. */
	reading = (struct webgpu_reading *)job;

	/* The validation refers to the checking, and that to the tree. */
	wgsl_validated_free(reading->validated);
	wgsl_checked_free(reading->checked);
	wgsl_module_free(reading->tree);
	free(reading->messages);
	free(reading->source);
	free(reading);
}

/* Reads, checks and validates the source; 0, EINVAL with the place and the text in *error, or ENOMEM. */
static int
webgpu_module_compile(
	struct webgpu_reading *reading,
	struct wgsl_error *error)
{
	const char *source;
	int status;

	/* An empty source has no memory of its own. */
	source = reading->source;
	if (source == NULL)
		source = "";

	/* The tree. */
	status = wgsl_module_read(source, reading->length, &reading->tree, error);
	if (status != 0)
		return status;

	/* No extension a shader may name is enabled. */
	status = webgpu_module_extensions(reading->tree, error);
	if (status != 0)
		return status;

	/* The types, then the rules that are not about them. */
	status = wgsl_module_check(reading->tree, &reading->checked, error);
	if (status != 0)
		return status;

	status = wgsl_module_validate(reading->checked, &reading->validated, error);
	if (status != 0)
		return status;

	/* Succeeded: the module is good. */
	return 0;
}

/* Refuses the first enable directive: the device has no feature that a WGSL extension needs.  0, or EINVAL. */
static int
webgpu_module_extensions(
	const struct wgsl_module *tree,
	struct wgsl_error *error)
{
	const struct wgsl_node *directive;
	const char *name;
	char text[WGSL_ERROR_TEXT];
	size_t length;
	uint32_t node;
	uint32_t word;

	/* The directives stand at the start of the module. */
	for (node = tree->nodes[tree->root].a; node != 0U; node = directive->next) {
		directive = &tree->nodes[node];
		if (directive->kind != WGSL_NODE_ENABLE)
			continue;

		/* The first name of the directive is told. */
		word = directive->a;
		name = wgsl_module_text(tree, tree->nodes[word].token, &length);
		if (length > WEBGPU_MODULE_NAME_MOST)
			length = WEBGPU_MODULE_NAME_MOST;

		snprintf(text, sizeof(text), "the extension %.*s needs a feature that the device does not have", (int)length, name);
		wgsl_module_error(tree, word, text, error);
		return EINVAL;
	}

	/* Succeeded: nothing is enabled. */
	return 0;
}

/* Makes the messages of a reading: its error, or the warnings and notes of a good one.  0 or ENOMEM. */
static int
webgpu_module_messages(
	struct webgpu_reading *reading,
	const struct wgsl_error *error)
{
	const struct wgsl_notice *notice;
	enum webgpu_message_type type;
	size_t size;
	size_t used;
	size_t index;
	uint32_t count;

	/* How many, and how much their texts take. */
	count = 0;
	size = 0;
	if (reading->status == EINVAL) {
		count = 1;
		size = strlen(error->text) + 1U;
	} else {
		for (index = 0; index < reading->validated->notices.count; index++) {
			notice = wb_vector_at(&reading->validated->notices, index);
			size += strlen(notice->text) + 1U;
			count++;
		}
	}

	/* A good module may have nothing to say. */
	if (count == 0)
		return 0;

	/* The messages and their texts, in one block. */
	size += (size_t)count * sizeof(struct webgpu_message);
	reading->messages = calloc(1U, size);
	if (reading->messages == NULL)
		return ENOMEM;

	reading->size = size;
	used = (size_t)count * sizeof(struct webgpu_message);

	/* The error of a refused module. */
	if (reading->status == EINVAL) {
		webgpu_module_message(reading, &used, WEBGPU_MESSAGE_ERROR, error->offset, error->length, error->text);
		return 0;
	}

	/* The warnings and the notes of a good one. */
	for (index = 0; index < reading->validated->notices.count; index++) {
		notice = wb_vector_at(&reading->validated->notices, index);
		type = WEBGPU_MESSAGE_INFO;
		if (notice->severity >= WGSL_SEVERITY_WARNING)
			type = WEBGPU_MESSAGE_WARNING;

		webgpu_module_message(reading, &used, type, notice->offset, notice->length, notice->text);
	}

	/* Succeeded: the messages are made. */
	return 0;
}

/* Adds one message, whose place is worked out from the source, with its text at *used. */
static void
webgpu_module_message(
	struct webgpu_reading *reading,
	size_t *used,
	enum webgpu_message_type type,
	uint32_t offset,
	uint32_t length,
	const char *text)
{
	struct webgpu_message *message;
	struct wgsl_place place;
	const char *source;
	size_t text_size;

	/* The text goes where the ones before it end. */
	message = &reading->messages[reading->count];
	message->type = type;
	message->text = (uint32_t)*used;
	text_size = strlen(text) + 1U;
	memcpy((char *)reading->messages + *used, text, text_size);
	*used += text_size;
	reading->count++;

	/* An error of no bytes at the start is about the module as a whole. */
	if (offset == 0 && length == 0)
		return;

	/* A source of nothing has no memory of its own. */
	source = reading->source;
	if (source == NULL)
		source = "";

	wgsl_place_of(source, reading->length, offset, length, &place);
	message->line = place.line;
	message->column = place.column;
	message->offset = place.offset;
	message->length = place.length;
}

/* Takes the result of a reading that is over into its module. */
static void
webgpu_module_take(
	struct webgpu_module *module)
{
	/* A good module has its validation. */
	if (module->reading->status == 0) {
		module->validated = module->reading->validated;
		return;
	}

	module->object.invalid = 1;
	webgpu_module_refuse(module);
}

/* Raises the error of a module that could not be read. */
static void
webgpu_module_refuse(
	struct webgpu_module *module)
{
	const struct webgpu_message *message;
	const char *text;
	char name[WEBGPU_NAME_ROOM];

	/* No memory to read it, the only failure that is not of the source. */
	if (module->reading->status != EINVAL) {
		webgpu_report_failure(module->object.device, ENOMEM, "out of memory");
		return;
	}

	/* The first thing that is wrong, with where it is; the page can ask for more. */
	webgpu_object_name(&module->object, name, sizeof(name));
	message = module->reading->messages;
	text = (const char *)module->reading->messages + message->text;
	if (message->line == 0) {
		webgpu_report(module->object.device, WEBGPU_ERROR_VALIDATION, "%s: %s", name, text);
		return;
	}

	webgpu_report(module->object.device, WEBGPU_ERROR_VALIDATION, "%s: %s (line %u, column %u); see getCompilationInfo()", name, text, (unsigned)message->line, (unsigned)message->column);
}

/* Makes a module that is refused before it is read invalid, raising the error after those of the modules before it. */
static void
webgpu_module_refuse_source(
	struct webgpu_module *module,
	int error,
	const char *why)
{
	/* The earlier modules come first. */
	webgpu_session_settle(module->object.device->session);

	module->object.invalid = 1;
	module->waited = 1;
	webgpu_report_failure(module->object.device, error, why);
}
