/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page's side of WebGPU: queuing commands and handing them on, the
 * promises and devices that wait, and the replies.
 */

#include "webgpu/client.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void webgpu_client_drop_block(const struct webgpu_command_info *info, const void *command);
static size_t webgpu_client_find(const struct webgpu_client *client, uint64_t number);
static size_t webgpu_client_device_by_token(const struct webgpu_client *client, uint64_t token);
static size_t webgpu_client_device_by_promise(const struct webgpu_client *client, uint64_t promise);
static void webgpu_client_device_remove(struct webgpu_client *client, size_t index);
static int webgpu_client_accept(struct webgpu_client *client, struct webgpu_reply *reply);
static int webgpu_client_synthesize(struct webgpu_client *client, struct webgpu_event *event);
static int webgpu_client_text_size(const struct webgpu_device_descriptor *descriptor, size_t *size);
static void webgpu_client_stage_tails(struct webgpu_tail *tails, const struct webgpu_stage_descriptor *stage, uint32_t place);

/*
 * Prepares a client that hands its chunks to flush.
 */
void
webgpu_client_init(
	struct webgpu_client *client,
	webgpu_client_flush_function *flush,
	void *context)
{
	/* Nothing is queued, waiting or received. */
	memset(client, 0, sizeof(*client));
	client->flush = flush;
	client->context = context;
	webgpu_stream_init(&client->stream);
	wb_vector_init(&client->promises, sizeof(struct webgpu_client_promise));
	wb_vector_init(&client->devices, sizeof(struct webgpu_client_device));
	wb_vector_init(&client->replies, sizeof(struct webgpu_reply));
}

/*
 * Frees what the client owns.  The caller has released its buffers and its
 * handles before; commands not handed on are dropped with their blocks.
 */
void
webgpu_client_finish(
	struct webgpu_client *client)
{
	struct webgpu_chunk *chunks;
	struct webgpu_chunk *next;
	struct webgpu_reply *reply;
	size_t index;

	/* The commands that were never handed on. */
	chunks = webgpu_stream_take(&client->stream);
	for (; chunks != NULL; chunks = next) {
		next = chunks->next;
		webgpu_chunk_discard(chunks);
	}

	/* The replies that were never taken. */
	for (index = client->taken; index < client->replies.count; index++) {
		reply = wb_vector_at(&client->replies, index);
		free(reply->text);
		free(reply->data);
	}

	wb_vector_release(&client->replies);
	wb_vector_release(&client->promises);
	wb_vector_release(&client->devices);
}

/*
 * Queues one command: the payload of size bytes and its tails.  0, or ENOMEM
 * when the client has failed, in which case the command is dropped and its
 * block freed.  Nothing about the values of the command can fail it.
 */
int
webgpu_client_put(
	struct webgpu_client *client,
	enum webgpu_op op,
	const void *command,
	size_t size,
	const struct webgpu_tail *tails,
	uint32_t count)
{
	const struct webgpu_command_info *info;
	struct webgpu_chunk *chunk;
	struct webgpu_block block;
	const struct webgpu_chunk *queued;
	uint64_t weight;
	int error;

	/* The payload of the operation is the one its row says. */
	info = webgpu_command_info(op);
	assert(size == info->size);

	/* A failed client sends nothing more. */
	if (client->failed != 0) {
		webgpu_client_drop_block(info, command);
		return ENOMEM;
	}

	/* Writes the record into the stream. */
	error = webgpu_stream_put(&client->stream, (uint32_t)op, command, size, tails, count, &chunk);
	if (error != 0) {
		webgpu_client_drop_block(info, command);
		webgpu_client_fail(client);
		return ENOMEM;
	}

	/* The block counts into what the chunk holds on to. */
	if (info->block >= 0) {
		memcpy(&block, (const unsigned char *)command + info->block, sizeof(block));
		chunk->weight += block.size;
	}

	/* The bytes waiting in the chunks, of which there are few. */
	weight = 0;
	for (queued = client->stream.first; queued != NULL; queued = queued->next)
		weight += queued->weight;

	/* A page that waits for an answer, or has queued a lot, has its commands run now. */
	if (info->flush != 0 || client->stream.count >= WEBGPU_CLIENT_CHUNKS || weight >= WEBGPU_CLIENT_WEIGHT)
		webgpu_client_flush(client);

	/* Succeeded: the command is queued or handed on. */
	return 0;
}

/*
 * Hands every queued chunk to the flush function.  A failed client calls it
 * even with no chunk, so that it hears of the failure.
 */
void
webgpu_client_flush(
	struct webgpu_client *client)
{
	struct webgpu_chunk *chunks;

	/* Nothing to hand on and nothing to tell. */
	chunks = webgpu_stream_take(&client->stream);
	if (chunks == NULL && client->failed == 0)
		return;

	/* The chunks are the flush function's now. */
	client->flush(client->context, chunks, client->failed);
}

/*
 * Makes the tail of a label: a copy in copy (of WEBGPU_CLIENT_LABEL_ROOM
 * bytes) cut short enough, to which the pointer at place of the command is set.
 * A NULL label leaves the pointer NULL.
 */
void
webgpu_client_label_tail(
	struct webgpu_tail *tail,
	const char *label,
	char *copy,
	uint32_t place)
{
	size_t length;

	/* Nothing goes along until there is a label. */
	tail->place = place;
	tail->bytes = NULL;
	tail->size = 0;
	if (label == NULL)
		return;

	/* The device keeps fewer bytes and cuts between characters itself. */
	for (length = 0; length < WEBGPU_CLIENT_LABEL_ROOM - 1U; length++) {
		/* The label ends here. */
		if (label[length] == '\0')
			break;

		copy[length] = label[length];
	}

	copy[length] = '\0';
	tail->bytes = copy;
	tail->size = length + 1U;
}

/*
 * Queues a new label of an object.
 */
void
webgpu_client_label(
	struct webgpu_client *client,
	struct webgpu_object *object,
	const char *label)
{
	struct webgpu_command_label command;
	struct webgpu_tail tail;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];

	/* The label goes with the command. */
	memset(&command, 0, sizeof(command));
	command.object = object;
	webgpu_client_label_tail(&tail, label, copy, (uint32_t)offsetof(struct webgpu_command_label, label));
	webgpu_client_put(client, WEBGPU_OP_LABEL, &command, sizeof(command), &tail, 1);
}

/*
 * Gives up the page's hold of a handle.  A release that cannot be sent is kept
 * until webgpu_client_orphans hands it to the device's thread.
 */
void
webgpu_client_release_object(
	struct webgpu_client *client,
	struct webgpu_object *object)
{
	struct webgpu_command_release command;
	int error;

	/* The device's thread releases it after every command before. */
	memset(&command, 0, sizeof(command));
	command.object = object;
	error = webgpu_client_put(client, WEBGPU_OP_RELEASE, &command, sizeof(command), NULL, 0);
	if (error != 0) {
		object->orphan_next = client->orphans;
		client->orphans = object;
	}
}

/*
 * Takes away the handles whose release could not be sent, linked by
 * orphan_next.  The device's thread releases each after it has run every chunk
 * the client has handed on.
 */
struct webgpu_object *
webgpu_client_orphans(
	struct webgpu_client *client)
{
	struct webgpu_object *orphans;

	/* The list is the caller's now. */
	orphans = client->orphans;
	client->orphans = NULL;
	return orphans;
}

/*
 * Queues requestDevice for a handle the page made, whose replies carry token.
 * 0 with *promise the number of the promise; EINVAL when the request has more
 * limits or names than a command may carry; ENOMEM.
 */
int
webgpu_client_request_device(
	struct webgpu_client *client,
	struct webgpu_device *device,
	uint64_t token,
	const struct webgpu_device_descriptor *descriptor,
	uint64_t *promise)
{
	struct webgpu_command_device command;
	struct webgpu_client_device entry;
	struct webgpu_tail tails[3];
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	size_t text_size;
	uint64_t number;
	int error;

	/* The arrays of a command have a bound. */
	error = webgpu_client_text_size(descriptor, &text_size);
	if (error != 0)
		return error;

	/* The promise of the DEVICE reply. */
	number = webgpu_client_promise(client, WEBGPU_REPLY_DEVICE);
	if (number == 0)
		return ENOMEM;

	/* The device the page will hear of losing. */
	memset(&entry, 0, sizeof(entry));
	entry.token = token;
	entry.promise = number;
	error = wb_vector_push(&client->devices, &entry);
	if (error != 0) {
		webgpu_client_settle(client, number);
		webgpu_client_fail(client);
		return ENOMEM;
	}

	/* The limits, the names they point into and the label go with the command. */
	memset(&command, 0, sizeof(command));
	command.device = device;
	command.token = token;
	command.promise = number;
	command.descriptor = *descriptor;
	tails[0].bytes = NULL;
	if (descriptor->limit_count != 0)
		tails[0].bytes = descriptor->limits;
	tails[0].size = descriptor->limit_count * sizeof(struct webgpu_limit_request);
	tails[0].place = (uint32_t)(offsetof(struct webgpu_command_device, descriptor) + offsetof(struct webgpu_device_descriptor, limits));
	tails[1].bytes = NULL;
	if (text_size != 0)
		tails[1].bytes = descriptor->text;
	tails[1].size = text_size;
	tails[1].place = (uint32_t)(offsetof(struct webgpu_command_device, descriptor) + offsetof(struct webgpu_device_descriptor, text));
	webgpu_client_label_tail(&tails[2], descriptor->label, copy, (uint32_t)(offsetof(struct webgpu_command_device, descriptor) + offsetof(struct webgpu_device_descriptor, label)));

	/* A command that is dropped leaves the promise for webgpu_client_take to settle. */
	webgpu_client_put(client, WEBGPU_OP_DEVICE, &command, sizeof(command), tails, 3);
	*promise = number;

	/* Succeeded: the promise waits. */
	return 0;
}

/*
 * GPUDevice.destroy: unmaps every buffer of the device, then queues the loss of
 * the device.
 */
void
webgpu_client_device_destroy(
	struct webgpu_client *client,
	struct webgpu_device *device,
	uint64_t token,
	const struct webgpu_client_unmapping *unmapping)
{
	struct webgpu_command_device_destroy command;
	struct webgpu_client_device *entry;
	struct webgpu_client_buffer *buffer;
	size_t index;

	/* The buffers of the device lose their mappings first. */
	for (buffer = client->buffers; buffer != NULL; buffer = buffer->next) {
		/* Only those of this device. */
		if (buffer->token == token)
			webgpu_client_buffer_unmap(client, buffer, unmapping);
	}

	/* The reason of the loss, even if the client has to tell it itself. */
	index = webgpu_client_device_by_token(client, token);
	if (index < client->devices.count) {
		entry = wb_vector_at(&client->devices, index);
		entry->destroyed = 1;
	}

	/* The device's thread loses it. */
	memset(&command, 0, sizeof(command));
	command.device = device;
	webgpu_client_put(client, WEBGPU_OP_DEVICE_DESTROY, &command, sizeof(command), NULL, 0);
}

/*
 * Queues createShaderModule for a handle the page made, taking over the source
 * (from malloc, in UTF-8; NULL when the length is 0).  0, or ENOMEM when the
 * client has failed, in which case the source is freed.
 */
int
webgpu_client_module_create(
	struct webgpu_client *client,
	struct webgpu_module *module,
	struct webgpu_device *device,
	char *source,
	size_t length,
	const char *label)
{
	struct webgpu_command_module command;
	struct webgpu_tail tail;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	int error;

	/* The source goes with the command as its block; the label as a tail. */
	memset(&command, 0, sizeof(command));
	command.device = device;
	command.module = module;
	command.source.bytes = source;
	command.source.size = length;
	webgpu_client_label_tail(&tail, label, copy, (uint32_t)offsetof(struct webgpu_command_module, label));
	error = webgpu_client_put(client, WEBGPU_OP_MODULE, &command, sizeof(command), &tail, 1);
	if (error != 0)
		return error;

	/* Succeeded: the module is made on the device's thread. */
	return 0;
}

/*
 * Queues getCompilationInfo: 0 with *promise the number of the promise, or
 * ENOMEM.  The answer is an INFORMATION event (see struct webgpu_message).
 */
int
webgpu_client_module_info(
	struct webgpu_client *client,
	struct webgpu_module *module,
	uint64_t *promise)
{
	struct webgpu_command_module_info command;
	uint64_t number;

	/* The promise of the INFORMATION reply. */
	number = webgpu_client_promise(client, WEBGPU_REPLY_INFORMATION);
	if (number == 0)
		return ENOMEM;

	/* A command that is dropped leaves the promise for webgpu_client_take to settle. */
	memset(&command, 0, sizeof(command));
	command.module = module;
	command.promise = number;
	webgpu_client_put(client, WEBGPU_OP_MODULE_INFO, &command, sizeof(command), NULL, 0);
	*promise = number;

	/* Succeeded: the promise waits. */
	return 0;
}

/*
 * Queues createComputePipeline, or createComputePipelineAsync when promise is
 * not NULL (*promise is then the number of the PIPELINE reply): 0, or ENOMEM
 * when the client has failed.  The pipeline is the page's new handle, layout
 * NULL for "auto".
 */
int
webgpu_client_compute_pipeline_create(
	struct webgpu_client *client,
	struct webgpu_compute_pipeline *pipeline,
	struct webgpu_device *device,
	struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage_descriptor *stage,
	const char *label,
	uint64_t *promise)
{
	struct webgpu_command_compute_pipeline command;
	struct webgpu_tail tails[3];
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	enum webgpu_op op;
	uint64_t number;
	int error;

	/* The Async call answers a promise. */
	op = WEBGPU_OP_COMPUTE_PIPELINE;
	number = 0;
	if (promise != NULL) {
		op = WEBGPU_OP_COMPUTE_PIPELINE_ASYNC;
		number = webgpu_client_promise(client, WEBGPU_REPLY_PIPELINE);
		if (number == 0)
			return ENOMEM;

		*promise = number;
	}

	/* The text, the constants and the label go with the command. */
	memset(&command, 0, sizeof(command));
	command.device = device;
	command.pipeline = pipeline;
	command.layout = layout;
	command.stage = *stage;
	command.promise = number;
	webgpu_client_stage_tails(tails, stage, (uint32_t)offsetof(struct webgpu_command_compute_pipeline, stage));
	webgpu_client_label_tail(&tails[2], label, copy, (uint32_t)offsetof(struct webgpu_command_compute_pipeline, label));
	error = webgpu_client_put(client, op, &command, sizeof(command), tails, 3);
	if (error != 0)
		return error;

	/* Succeeded: the pipeline is made on the device's thread. */
	return 0;
}

/*
 * Queues createRenderPipeline, or createRenderPipelineAsync when promise is
 * not NULL (*promise is then the number of the PIPELINE reply): 0, or ENOMEM
 * when the client has failed.  The pipeline is the page's new handle, layout
 * NULL for "auto", fragment NULL without a fragment stage.  The descriptor's
 * buffers and attributes are copied, its fragment_given set here.
 */
int
webgpu_client_render_pipeline_create(
	struct webgpu_client *client,
	struct webgpu_render_pipeline *pipeline,
	struct webgpu_device *device,
	struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage_descriptor *vertex,
	const struct webgpu_stage_descriptor *fragment,
	const struct webgpu_render_descriptor *descriptor,
	const char *label,
	uint64_t *promise)
{
	struct webgpu_command_render_pipeline command;
	struct webgpu_tail tails[7];
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	enum webgpu_op op;
	uint64_t number;
	uint32_t base;
	int error;

	/* The Async call answers a promise. */
	op = WEBGPU_OP_RENDER_PIPELINE;
	number = 0;
	if (promise != NULL) {
		op = WEBGPU_OP_RENDER_PIPELINE_ASYNC;
		number = webgpu_client_promise(client, WEBGPU_REPLY_PIPELINE);
		if (number == 0)
			return ENOMEM;

		*promise = number;
	}

	/* The stages' texts and constants, the buffers, the attributes and the label go with the command. */
	memset(&command, 0, sizeof(command));
	command.device = device;
	command.pipeline = pipeline;
	command.layout = layout;
	command.vertex = *vertex;
	command.descriptor = *descriptor;
	command.descriptor.fragment_given = 0;
	command.promise = number;
	webgpu_client_stage_tails(&tails[0], vertex, (uint32_t)offsetof(struct webgpu_command_render_pipeline, vertex));
	base = (uint32_t)offsetof(struct webgpu_command_render_pipeline, fragment);
	if (fragment != NULL) {
		command.fragment = *fragment;
		command.descriptor.fragment_given = 1;
		webgpu_client_stage_tails(&tails[2], fragment, base);
	} else {
		webgpu_client_stage_tails(&tails[2], &command.fragment, base);
	}

	base = (uint32_t)offsetof(struct webgpu_command_render_pipeline, descriptor);
	tails[4].bytes = NULL;
	if (descriptor->buffer_count != 0U)
		tails[4].bytes = descriptor->buffers;
	tails[4].size = descriptor->buffer_count * sizeof(struct webgpu_vertex_buffer);
	tails[4].place = base + (uint32_t)offsetof(struct webgpu_render_descriptor, buffers);
	tails[5].bytes = NULL;
	if (descriptor->attribute_count != 0U)
		tails[5].bytes = descriptor->attributes;
	tails[5].size = descriptor->attribute_count * sizeof(struct webgpu_vertex_attribute);
	tails[5].place = base + (uint32_t)offsetof(struct webgpu_render_descriptor, attributes);
	webgpu_client_label_tail(&tails[6], label, copy, (uint32_t)offsetof(struct webgpu_command_render_pipeline, label));
	error = webgpu_client_put(client, op, &command, sizeof(command), tails, 7);
	if (error != 0)
		return error;

	/* Succeeded: the pipeline is made on the device's thread. */
	return 0;
}

/*
 * Queues getBindGroupLayout into the page's new handle: 0, or ENOMEM when the
 * client has failed.
 */
int
webgpu_client_pipeline_group_layout(
	struct webgpu_client *client,
	struct webgpu_object *pipeline,
	uint32_t index,
	struct webgpu_group_layout *layout)
{
	struct webgpu_command_pipeline_group_layout command;
	int error;

	/* The pipeline, the index and the handle to fill. */
	memset(&command, 0, sizeof(command));
	command.pipeline = pipeline;
	command.index = index;
	command.layout = layout;
	error = webgpu_client_put(client, WEBGPU_OP_PIPELINE_GROUP_LAYOUT, &command, sizeof(command), NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded: the handle is filled on the device's thread. */
	return 0;
}

/*
 * Makes the number of a new promise that waits for a reply of a kind; 0 without
 * memory, when the client fails too.
 */
uint64_t
webgpu_client_promise(
	struct webgpu_client *client,
	enum webgpu_reply_kind kind)
{
	struct webgpu_client_promise entry;
	int error;

	/* The numbers only go up, so the list stays in their order. */
	memset(&entry, 0, sizeof(entry));
	entry.number = client->next_promise + 1U;
	entry.kind = kind;
	error = wb_vector_push(&client->promises, &entry);
	if (error != 0) {
		webgpu_client_fail(client);
		return 0;
	}

	/* Succeeded: the number is the caller's. */
	client->next_promise = entry.number;
	return entry.number;
}

/*
 * Marks a promise settled; a later reply for it is dropped.
 */
void
webgpu_client_settle(
	struct webgpu_client *client,
	uint64_t number)
{
	struct webgpu_client_promise *items;
	size_t index;
	size_t done;

	/* A promise no longer in the list is settled already. */
	index = webgpu_client_find(client, number);
	if (index == client->promises.count)
		return;

	items = client->promises.items;
	items[index].settled = 1;

	/* The settled ones at the front leave the list. */
	for (done = 0; done < client->promises.count; done++) {
		/* The first that still waits stays, with all after it. */
		if (items[done].settled == 0)
			break;
	}

	/* The oldest one still waits. */
	if (done == 0)
		return;

	/* The rest move to the front. */
	memmove(items, items + done, (client->promises.count - done) * sizeof(items[0]));
	client->promises.count -= done;
}

/*
 * Finds a promise that still waits; NULL for one that is settled or unknown.
 * The pointer is good until the list changes.
 */
struct webgpu_client_promise *
webgpu_client_waiting(
	const struct webgpu_client *client,
	uint64_t number)
{
	struct webgpu_client_promise *entry;
	size_t index;

	/* The entry of the number, if it is still there. */
	index = webgpu_client_find(client, number);
	if (index == client->promises.count)
		return NULL;

	entry = wb_vector_at(&client->promises, index);
	if (entry->settled != 0)
		return NULL;

	/* It waits. */
	return entry;
}

/*
 * Takes a reply in, with the text and data it owns, for webgpu_client_take.  0,
 * or ENOMEM with the reply still the sender's, after which the client is
 * broken.  It has the shape of a session's reply function.
 */
int
webgpu_client_receive(
	void *context,
	const struct webgpu_reply *reply)
{
	struct webgpu_client *client;
	int error;

	/* The replies wait in the order they were made. */
	client = context;
	error = wb_vector_push(&client->replies, reply);
	if (error != 0) {
		webgpu_client_break(client);
		return ENOMEM;
	}

	/* Succeeded: the reply is the client's. */
	return 0;
}

/*
 * Gives the next answer for the page: 1 with *event filled in, whose text and
 * data are the caller's, or 0 when there is none.  The client's state is
 * changed before an event is given; answers for what is already settled are
 * dropped.
 */
int
webgpu_client_take(
	struct webgpu_client *client,
	struct webgpu_event *event)
{
	struct webgpu_reply reply;
	struct webgpu_reply *place;
	int accepted;
	int given;

	/* The received replies come first, in order. */
	while (client->taken < client->replies.count) {
		/* Takes the next one off the queue, which is emptied when all are gone. */
		place = wb_vector_at(&client->replies, client->taken);
		reply = *place;
		client->taken++;
		if (client->taken == client->replies.count) {
			wb_vector_clear(&client->replies);
			client->taken = 0;
		}

		/* A reply the page is not to hear of is freed. */
		accepted = webgpu_client_accept(client, &reply);
		if (accepted == 0) {
			free(reply.text);
			free(reply.data);
			continue;
		}

		/* The event carries what the reply did. */
		memset(event, 0, sizeof(*event));
		event->kind = reply.kind;
		event->error = reply.error;
		event->state = reply.state;
		event->token = reply.token;
		event->text = reply.text;
		event->data = reply.data;
		event->size = reply.size;
		return 1;
	}

	/* A broken client answers what still waits by itself. */
	if (client->broken == 0)
		return 0;

	/* Reports whether it had something to answer. */
	given = webgpu_client_synthesize(client, event);
	return given;
}

/*
 * Fails the client: memory ran out, so nothing more is sent and the flush
 * function is told.
 */
void
webgpu_client_fail(
	struct webgpu_client *client)
{
	/* A client fails once. */
	if (client->failed != 0)
		return;

	/* The flush function hears of it at once. */
	client->failed = 1;
	client->broken = 1;
	webgpu_client_flush(client);
}

/*
 * Marks the client broken: the session could not answer, so the client settles
 * every promise and loses every device itself.
 */
void
webgpu_client_break(
	struct webgpu_client *client)
{
	/* webgpu_client_take does the rest, needing no memory. */
	client->broken = 1;
}

/* The two tails of a stage, its text and its constants, to the pointers of the stage at place of the command. */
static void
webgpu_client_stage_tails(
	struct webgpu_tail *tails,
	const struct webgpu_stage_descriptor *stage,
	uint32_t place)
{
	size_t text_size;
	size_t end;
	uint32_t index;

	/* The text goes as far as the last name in it. */
	text_size = 0;
	if (stage->entry_given != 0)
		text_size = (size_t)stage->entry + stage->entry_length;

	for (index = 0; index < stage->constant_count; index++) {
		end = (size_t)stage->constants[index].name + stage->constants[index].length;
		if (end > text_size)
			text_size = end;
	}

	tails[0].bytes = NULL;
	if (text_size != 0)
		tails[0].bytes = stage->text;

	tails[0].size = text_size;
	tails[0].place = place + (uint32_t)offsetof(struct webgpu_stage_descriptor, text);
	tails[1].bytes = NULL;
	if (stage->constant_count != 0)
		tails[1].bytes = stage->constants;

	tails[1].size = stage->constant_count * sizeof(struct webgpu_constant);
	tails[1].place = place + (uint32_t)offsetof(struct webgpu_stage_descriptor, constants);
}

/* Frees the block of a command that is not sent. */
static void
webgpu_client_drop_block(
	const struct webgpu_command_info *info,
	const void *command)
{
	struct webgpu_block block;

	/* Most operations own no memory. */
	if (info->block < 0)
		return;

	memcpy(&block, (const unsigned char *)command + info->block, sizeof(block));
	free(block.bytes);
}

/* Finds the place of a number in the list of promises; the count when it is not there. */
static size_t
webgpu_client_find(
	const struct webgpu_client *client,
	uint64_t number)
{
	const struct webgpu_client_promise *items;
	size_t low, high, middle;

	/* The list is in the order of the numbers. */
	items = client->promises.items;
	low = 0;
	high = client->promises.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (items[middle].number < number) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* The number is not there. */
	if (low == client->promises.count || items[low].number != number)
		return client->promises.count;

	/* It is. */
	return low;
}

/* Finds the device of a token; the count when there is none. */
static size_t
webgpu_client_device_by_token(
	const struct webgpu_client *client,
	uint64_t token)
{
	const struct webgpu_client_device *items;
	size_t index;

	/* A page has few devices. */
	items = client->devices.items;
	for (index = 0; index < client->devices.count; index++) {
		/* This is the one. */
		if (items[index].token == token)
			break;
	}

	/* Reports its place, or the count. */
	return index;
}

/* Finds the device a DEVICE promise asked for; the count when there is none. */
static size_t
webgpu_client_device_by_promise(
	const struct webgpu_client *client,
	uint64_t promise)
{
	const struct webgpu_client_device *items;
	size_t index;

	/* A page has few devices. */
	items = client->devices.items;
	for (index = 0; index < client->devices.count; index++) {
		/* This is the one. */
		if (items[index].promise == promise)
			break;
	}

	/* Reports its place, or the count. */
	return index;
}

/* Takes a device off the list. */
static void
webgpu_client_device_remove(
	struct webgpu_client *client,
	size_t index)
{
	struct webgpu_client_device *items;

	/* The ones after it move down. */
	items = client->devices.items;
	memmove(&items[index], &items[index + 1U], (client->devices.count - index - 1U) * sizeof(items[0]));
	client->devices.count--;
}

/* Brings the client's state up to date with a reply; 0 when the page is not to hear of it. */
static int
webgpu_client_accept(
	struct webgpu_client *client,
	struct webgpu_reply *reply)
{
	struct webgpu_client_promise *entry;
	struct webgpu_client_device *device;
	struct webgpu_client_buffer *buffer;
	size_t index;

	/* A loss or an error is of a device the page has. */
	if (reply->kind == WEBGPU_REPLY_LOST || reply->kind == WEBGPU_REPLY_ERROR) {
		index = webgpu_client_device_by_token(client, reply->token);
		if (index == client->devices.count)
			return 0;

		/* One the page does not have yet. */
		device = wb_vector_at(&client->devices, index);
		if (device->open == 0)
			return 0;

		/* A device is lost only once. */
		if (reply->kind == WEBGPU_REPLY_LOST)
			webgpu_client_device_remove(client, index);

		/* The page hears of it. */
		return 1;
	}

	/* The rest answer a promise, which may have been settled by the page's side. */
	entry = webgpu_client_waiting(client, reply->token);
	if (entry == NULL)
		return 0;

	assert(entry->kind == reply->kind);

	/* A device that opened can be lost later; one that did not is forgotten. */
	if (reply->kind == WEBGPU_REPLY_DEVICE) {
		index = webgpu_client_device_by_promise(client, reply->token);
		if (index < client->devices.count) {
			device = wb_vector_at(&client->devices, index);
			if (reply->error == WEBGPU_ERROR_NONE) {
				device->open = 1;
			} else {
				webgpu_client_device_remove(client, index);
			}
		}
	}

	/* A map gives the buffer its mapping; one whose buffer is gone is aborted. */
	if (reply->kind == WEBGPU_REPLY_MAPPED) {
		buffer = entry->buffer;
		if (buffer != NULL) {
			webgpu_client_buffer_mapped(buffer, reply);
		} else {
			reply->error = WEBGPU_ERROR_INTERNAL;
			free(reply->data);
			reply->data = NULL;
			reply->size = 0;
		}
	}

	/* No later reply answers this promise. */
	webgpu_client_settle(client, reply->token);

	/* The page hears of it. */
	return 1;
}

/* Gives the next answer of a broken client: the loss of each open device, then each waiting promise. */
static int
webgpu_client_synthesize(
	struct webgpu_client *client,
	struct webgpu_event *event)
{
	struct webgpu_client_promise *items;
	struct webgpu_client_device *devices;
	size_t index;
	size_t device;

	/* An event with nothing but what is set below. */
	memset(event, 0, sizeof(*event));

	/* The open devices are lost first, as the device layer does. */
	devices = client->devices.items;
	for (index = 0; index < client->devices.count; index++) {
		/* One that never opened is told of by its promise. */
		if (devices[index].open == 0)
			continue;

		/* The device is lost, and is off the list. */
		event->kind = WEBGPU_REPLY_LOST;
		event->token = devices[index].token;
		event->state = devices[index].destroyed;
		webgpu_client_device_remove(client, index);
		return 1;
	}

	/* Then the promises, in the order they were made. */
	items = client->promises.items;
	for (index = 0; index < client->promises.count; index++) {
		/* The oldest that waits. */
		if (items[index].settled == 0)
			break;
	}

	/* Nothing waits. */
	if (index == client->promises.count)
		return 0;

	/* It is answered. */
	event->kind = items[index].kind;
	event->token = items[index].number;

	/* What a lost device answers: a map and a request fail, the rest resolve with nothing. */
	if (event->kind == WEBGPU_REPLY_MAPPED || event->kind == WEBGPU_REPLY_DEVICE || event->kind == WEBGPU_REPLY_ADAPTER)
		event->error = WEBGPU_ERROR_INTERNAL;

	/* A map that is over leaves its buffer unmapped. */
	if (items[index].buffer != NULL)
		items[index].buffer->promise = 0;

	/* A device that was never open is forgotten. */
	if (event->kind == WEBGPU_REPLY_DEVICE) {
		device = webgpu_client_device_by_promise(client, event->token);
		if (device < client->devices.count)
			webgpu_client_device_remove(client, device);
	}

	/* The promise is done with. */
	webgpu_client_settle(client, event->token);

	/* The page hears of it. */
	return 1;
}

/* Finds how many bytes of the text the limits of a request name; EINVAL when a command cannot carry them. */
static int
webgpu_client_text_size(
	const struct webgpu_device_descriptor *descriptor,
	size_t *size)
{
	const struct webgpu_limit_request *request;
	uint32_t index;
	size_t end;

	/* The number of limits has a bound. */
	if (descriptor->limit_count > WEBGPU_CLIENT_ITEMS_MOST)
		return EINVAL;

	/* Each name lies within the bound of a text. */
	*size = 0;
	for (index = 0; index < descriptor->limit_count; index++) {
		request = &descriptor->limits[index];
		if (request->name > WEBGPU_CLIENT_ITEMS_MOST || request->length > WEBGPU_CLIENT_ITEMS_MOST - request->name)
			return EINVAL;

		/* The text is carried as far as the last name ends. */
		end = (size_t)request->name + request->length;
		if (end > *size)
			*size = end;
	}

	/* Succeeded. */
	return 0;
}
